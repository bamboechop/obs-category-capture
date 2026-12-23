#include "settings-window.hpp"
#include <QCheckBox>
#include <QTreeWidget>
#include <QJsonArray>
#include <QComboBox>
#include <QDialog>
#include <QFile>
#include <QFileDialog>

#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QAbstractItemView>
#include <QTableWidget>
#include <QVBoxLayout>

namespace capture {
namespace {
QLabel *label(QString value = {})
{
	auto *l = new QLabel(value);
	l->setTextFormat(Qt::PlainText);
	l->setWordWrap(true);
	l->setMinimumWidth(60);
	return l;
}
QPushButton *button(QString title, QBoxLayout *row)
{
	auto b = new QPushButton(title);
	b->setAutoDefault(false);
	row->addWidget(b);
	return b;
}
QDialog *dialog(QWidget *parent, QString title)
{
	auto d = new QDialog(parent);
	d->setAttribute(Qt::WA_DeleteOnClose);
	d->setWindowTitle(title);
	d->setWindowModality(Qt::WindowModal);
	return d;
}
} // namespace

SettingsWindow::SettingsWindow(Host &backend, QString path, Transport *transport, QWidget *parent)
	: QDialog(parent),
	  twitch(path, transport),
	  host(backend),
	  directory(path)
{
	// This modeless window also owns the Twitch session and switching timer.
	// Closing it hides it until the next Tools action, even while OBS is live.
	setObjectName("categoryCaptureSettings");
	setWindowTitle("Category Capture");
	setAttribute(Qt::WA_DeleteOnClose, false);
	setAttribute(Qt::WA_QuitOnClose, false);
	resize(540, 370);
	auto layout = new QVBoxLayout(this);
	layout->setContentsMargins(16, 16, 16, 16);
	layout->setSpacing(10);
	auto header = new QHBoxLayout;
	connection = label();
	header->addWidget(connection, 1);
	connectButton = button("Connect Twitch", header);
	layout->addLayout(header);
	connect(connectButton, &QPushButton::clicked, this, &SettingsWindow::account);
	category = label();
	auto font = category->font();
	font.setBold(true);
	font.setPointSizeF(qMax(11., font.pointSizeF() + 2));
	category->setFont(font);
	layout->addWidget(category);
	sources = new QTreeWidget;
	sources->setObjectName("sources");
	sources->setHeaderLabels({"Game Capture sources", "Status"});
	sources->setRootIsDecorated(false);
	sources->setSelectionMode(QAbstractItemView::NoSelection);
	sources->setUniformRowHeights(true);
	sources->setMinimumHeight(98);
	sources->setAlternatingRowColors(true);
	sources->header()->setStretchLastSection(false);
	sources->header()->setSectionResizeMode(0, QHeaderView::Stretch);
	sources->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
	layout->addWidget(sources, 1);
	enabled = new QCheckBox("Automatic switching");
	enabled->setToolTip("Switching continues when you close this window.");
	enabled->setObjectName("enabled");
	layout->addWidget(enabled);
	status = label();
	status->setObjectName("status");
	layout->addWidget(status);

	auto actions = new QHBoxLayout;
	layout->addLayout(actions);
	quick = button("Map current game…", actions);
	connect(quick, &QPushButton::clicked, this, [this] {
		if (twitch.category.id.isEmpty())
			return;
		edit({twitch.category, currentExecutable()},
		     rules.contains(twitch.category.id) ? twitch.category.id : QString());
	});
	connect(button("Manage mappings…", actions), &QPushButton::clicked, this, &SettingsWindow::manage);
	actions->addStretch();
	connect(button("Close", actions), &QPushButton::clicked, this, &QDialog::close);
	connect(sources, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem *item, int column) {
		if (column != 0)
			return;
		const auto id = item->data(0, Qt::UserRole).toString();
		if (item->checkState(0) == Qt::Checked)
			selected.insert(id);
		else
			selected.remove(id);
		switchers.remove(id);
		saveSettings();
		tick();
	});
	connect(enabled, &QCheckBox::toggled, this, [this] {
		switchers.clear();
		saveSettings();
		tick();
	});
	QFile config(directory + "/settings.json");
	if (config.open(QIODevice::ReadOnly))
		settings = QJsonDocument::fromJson(config.readAll()).object();
	QFile input(directory + "/mappings.json");
	if (input.exists())
		broken = !input.open(QIODevice::ReadOnly) || !parseRules(input.readAll(), rules);
	twitch.changed = [this] {
		tick();
	};
	connect(&timer, &QTimer::timeout, this, &SettingsWindow::tick);
	timer.start(2000);
	tick();
	twitch.restore();
}

void SettingsWindow::present()
{
	tick();
	if (isMinimized())
		showNormal();
	else
		show();
	raise();
	activateWindow();
}

void SettingsWindow::account()
{
	auto d = dialog(this, "Twitch account");
	auto layout = new QVBoxLayout(d);
	d->resize(430, 170);
	layout->addWidget(label("Public Twitch Client ID"));
	auto field = new QLineEdit(twitch.clientId);
	layout->addWidget(field);
	layout->addWidget(label(
		QString("Sign in with the channel you stream to. The browser will return to %1.").arg(redirectUri)));
	auto row = new QHBoxLayout;
	layout->addLayout(row);
	connect(button("Disconnect", row), &QPushButton::clicked, d, [this, d] {
		twitch.signOut();
		d->accept();
	});
	row->addStretch();
	connect(button("Cancel", row), &QPushButton::clicked, d, &QDialog::reject);
	connect(button("Sign in", row), &QPushButton::clicked, d, [this, field, d] {
		twitch.authorize(field->text().trimmed());
		d->accept();
	});
	d->open();
}

void SettingsWindow::collection(QString name)
{
	currentCollection = name;
	switchers.clear();
	selected.clear();
	sources->clear();
	auto saved = settings.value(name).toObject();
	for (auto value : saved["sources"].toArray()) {
		if (!value.toString().isEmpty())
			selected.insert(value.toString());
	}
	if (auto prior = saved["source"].toString(); !prior.isEmpty())
		selected.insert(prior);
	QSignalBlocker block(enabled);
	enabled->setChecked(!name.isEmpty() && saved["enabled"].toBool());
	tick();
}

QString SettingsWindow::currentExecutable()
{
	// A mixed selection needs a deliberate choice from the user.
	QString chosen;
	for (const auto &source : host.sources()) {
		if (!selected.contains(source.id) || !source.specific)
			continue;
		auto exe = decodeWindow(source.selector).exe;
		if (exe.isEmpty())
			continue;
		if (!chosen.isEmpty() && chosen.compare(exe, Qt::CaseInsensitive) != 0)
			return {};
		chosen = exe;
	}
	return chosen;
}

void SettingsWindow::saveSettings()
{
	if (currentCollection.isEmpty())
		return;
	QStringList ids = selected.values();
	ids.sort();
	settings.insert(currentCollection,
			QJsonObject{{"sources", QJsonArray::fromStringList(ids)}, {"enabled", enabled->isChecked()}});
	if (!saveFile(directory + "/settings.json", QJsonDocument(settings).toJson()))
		QMessageBox::warning(this, "Category Capture", "Could not save source settings.");
}
void SettingsWindow::toggle()
{
	if (enabled->isEnabled())
		enabled->toggle();
}
void SettingsWindow::tick()
{
	connection->setText(twitch.login.isEmpty() ? twitch.status : twitch.login + " · " + twitch.status);
	connectButton->setText(twitch.login.isEmpty() ? "Connect Twitch" : "Account…");
	category->setText(twitch.online ? (twitch.category.name.isEmpty() ? "No category" : twitch.category.name)
					: "Waiting for Twitch");
	auto entries = currentCollection.isEmpty() ? QList<Source>{} : host.sources();
	QSignalBlocker block(sources);
	sources->setEnabled(!currentCollection.isEmpty());
	enabled->setEnabled(!currentCollection.isEmpty() && !broken);
	auto rule = rules.value(twitch.category.id);
	bool active = enabled->isChecked() && !broken && twitch.online;
	int checked = 0;
	bool ambiguous = false, wrongMode = false;
	QSet<QString> existing;
	WindowScan scan{host, {}};
	while (sources->topLevelItemCount() > entries.size())
		delete sources->takeTopLevelItem(sources->topLevelItemCount() - 1);
	for (int i = 0; i < entries.size(); i++) {
		const auto &s = entries[i];
		existing.insert(s.id);
		auto item = sources->topLevelItem(i);
		if (!item)
			item = new QTreeWidgetItem(sources);
		item->setData(0, Qt::UserRole, s.id);
		item->setText(0, s.name);
		item->setToolTip(0, s.name);
		const bool picked = selected.contains(s.id);
		item->setCheckState(0, picked ? Qt::Checked : Qt::Unchecked);
		QString state = "—";
		QString tip;
		if (picked) {
			++checked;
			if (!s.specific) {
				wrongMode = true;
				switchers.remove(s.id);
				state = "Wrong mode";
				tip = "Set this source to Capture specific window in OBS Properties.";
			} else if (active && !rule.exe.isEmpty()) {
				state = switchers[s.id].update(scan, s, rule);
				if (state == "Manual")
					tip = "A manual change took precedence. Uncheck and recheck this source to resume.";
				if (state == "Selected")
					tip = "Window selected. OBS has not reported capture yet. A hidden source may wait until visible.";
				if (state == "Multiple")
					ambiguous = true;
			} else {
				if (twitch.online)
					switchers.remove(s.id);
				state = active ? "Unmapped" : (enabled->isChecked() ? "Offline" : "Paused");
			}
		}
		item->setText(1, state);
		item->setToolTip(1, tip);
	}
	for (auto it = switchers.begin(); it != switchers.end();) {
		if (!existing.contains(it.key()))
			it = switchers.erase(it);
		else
			++it;
	}
	quick->setEnabled(twitch.online && !twitch.category.id.isEmpty() && !broken);
	if (broken)
		status->setText("Invalid mappings.json. Import a valid backup to recover.");
	else if (entries.isEmpty())
		status->setText("Add a Game Capture source in OBS.");
	else if (!checked)
		status->setText("Check the sources that should follow Twitch.");
	else if (wrongMode)
		status->setText("Use Capture specific window for each checked source. Other modes are skipped.");
	else if (!enabled->isChecked())
		status->setText("Automatic switching is off.");
	else if (!twitch.online)
		status->setText("Waiting for a Twitch connection.");
	else if (rule.exe.isEmpty())
		status->setText("No mapping for this category.");
	else if (ambiguous)
		status->setText("Multiple windows match " + rule.exe + ". Choose one in OBS Properties.");
	else
		status->setText("Target · " + rule.exe);
}

bool SettingsWindow::store(const Rules &next)
{
	if (!saveFile(directory + "/mappings.json", serialize(next))) {
		QMessageBox::warning(this, "Category Capture", "Could not save mappings. Check folder permissions.");
		return false;
	}
	broken = false;
	rules = next;
	fill();
	tick();
	return true;
}
void SettingsWindow::fill()
{
	if (!manager)
		return;
	table->setRowCount(0);
	for (const auto &rule : rules) {
		int row = table->rowCount();
		table->insertRow(row);
		auto item = new QTableWidgetItem(rule.category.name);
		item->setData(Qt::UserRole, rule.category.id);
		item->setToolTip("Category ID " + rule.category.id);
		table->setItem(row, 0, item);
		table->setItem(row, 1, new QTableWidgetItem(rule.exe));
	}
	table->sortItems(0);
}
void SettingsWindow::manage()
{
	if (manager) {
		manager->raise();
		return;
	}
	manager = dialog(this, "Game mappings");
	manager->resize(640, 420);
	auto layout = new QVBoxLayout(manager);
	layout->addWidget(label("Select a Twitch category and assign the game executable. Changes are saved locally."));
	table = new QTableWidget(0, 2);
	table->setHorizontalHeaderLabels({"Twitch category", "Executable"});
	table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
	table->verticalHeader()->hide();
	table->setSelectionBehavior(QAbstractItemView::SelectRows);
	table->setSelectionMode(QAbstractItemView::SingleSelection);
	table->setEditTriggers(QAbstractItemView::NoEditTriggers);
	layout->addWidget(table);
	fill();
	auto row = new QHBoxLayout;
	layout->addLayout(row);
	auto selected = [this] {
		auto item = table->item(table->currentRow(), 0);
		return item ? item->data(Qt::UserRole).toString() : QString();
	};
	auto modify = [this, selected] {
		auto id = selected();
		if (!id.isEmpty())
			edit(rules.value(id), id);
	};
	connect(button("Add", row), &QPushButton::clicked, manager, [this] {
		if (broken) {
			QMessageBox::warning(manager, "Mappings", "Import a valid backup first.");
			return;
		}
		edit({twitch.category, {}});
	});
	connect(button("Edit", row), &QPushButton::clicked, manager, modify);
	connect(table, &QTableWidget::cellDoubleClicked, manager, modify);
	connect(button("Remove", row), &QPushButton::clicked, manager, [this, selected] {
		QString id = selected();
		if (id.isEmpty() ||
		    QMessageBox::question(manager, "Remove mapping", "Remove the selected mapping?",
					  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
			return;
		auto next = rules;
		next.remove(id);
		store(next);
	});
	row->addStretch();
	connect(button("Import…", row), &QPushButton::clicked, manager, [this] { transfer(true); });
	connect(button("Export…", row), &QPushButton::clicked, manager, [this] { transfer(false); });
	connect(button("Done", row), &QPushButton::clicked, manager, &QDialog::accept);
	manager->open();
}
void SettingsWindow::transfer(bool importing)
{
	if (!importing) {
		auto dest = QFileDialog::getSaveFileName(manager, "Export mappings", "category-capture.json",
							 "JSON (*.json)");
		if (!dest.isEmpty() && !saveFile(dest, serialize(rules)))
			QMessageBox::warning(manager, "Export", "Cannot write the selected file.");
		return;
	}
	auto path = QFileDialog::getOpenFileName(manager, "Import mappings", {}, "JSON (*.json)");
	if (path.isEmpty())
		return;
	QFile file(path);
	Rules next;
	if (!file.open(QIODevice::ReadOnly) || file.size() > 4 * 1024 * 1024 || !parseRules(file.readAll(), next)) {
		QMessageBox::warning(manager, "Import", "Invalid mappings file. No changes were made.");
		return;
	}
	file.close();
	if (QMessageBox::question(manager, "Import mappings",
				  QString("Replace all mappings with %1 imported entries?").arg(next.size()),
				  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes)
		store(next);
}

void SettingsWindow::edit(Mapping initial, QString oldId)
{
	auto d = dialog(manager ? manager.data() : static_cast<QWidget *>(this),
			oldId.isEmpty() ? "Add mapping" : "Edit mapping");
	d->resize(480, 260);
	auto layout = new QVBoxLayout(d);
	layout->addWidget(label("Twitch category"));
	auto names = new QComboBox;
	names->setEditable(true);
	names->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
	names->setCompleter(nullptr);
	names->setInsertPolicy(QComboBox::NoInsert);
	names->lineEdit()->setPlaceholderText("Type to search Twitch…");
	if (!initial.category.id.isEmpty())
		names->addItem(initial.category.name, initial.category.id);
	layout->addWidget(names);
	auto hint = label();
	layout->addWidget(hint);
	auto debounce = new QTimer(d);
	debounce->setSingleShot(true);
	connect(names->lineEdit(), &QLineEdit::textEdited, d, [names, debounce, hint] {
		debounce->start(350);
		hint->setText(names->currentText().trimmed().isEmpty() ? "" : "Searching…");
	});
	connect(debounce, &QTimer::timeout, d, [this, names, hint, d] {
		auto query = names->currentText().trimmed();
		if (query.isEmpty())
			return;
		twitch.search(query,
			      [guard = QPointer<QDialog>(d), names, query, hint](QList<Category> items, QString error) {
				      if (!guard || names->currentText().trimmed() != query)
					      return;
				      names->clear();
				      for (auto item : items)
					      names->addItem(item.name, item.id);
				      names->setCurrentIndex(-1);
				      names->setEditText(query);
				      hint->setText(error.isEmpty() ? "Pick a result from the list." : error);
				      if (!items.isEmpty() && names->hasFocus())
					      names->showPopup();
			      });
	});
	layout->addWidget(label("Executable filename"));
	auto exe = new QComboBox;
	exe->setEditable(true);
	exe->setCompleter(nullptr);
	exe->setInsertPolicy(QComboBox::NoInsert);
	exe->lineEdit()->setPlaceholderText("Choose a window or type Game.exe");
	exe->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
	layout->addWidget(exe);
	auto load = [this, exe] {
		auto text = exe->currentText();
		exe->clear();
		for (auto w : host.windows())
			exe->addItem(w.exe + "  ·  " + w.title, w.exe);
		exe->setCurrentIndex(-1);
		exe->setEditText(text);
	};
	load();
	exe->setEditText(initial.exe);
	connect(exe, &QComboBox::activated, d, [exe](int i) { exe->setEditText(exe->itemData(i).toString()); });
	auto row = new QHBoxLayout;
	layout->addLayout(row);
	connect(button("Refresh windows", row), &QPushButton::clicked, d, load);
	row->addStretch();
	connect(button("Cancel", row), &QPushButton::clicked, d, &QDialog::reject);
	connect(button("Save", row), &QPushButton::clicked, d, [this, d, names, exe, oldId, hint] {
		int index = names->findText(names->currentText(), Qt::MatchFixedString | Qt::MatchCaseSensitive);
		Mapping rule{{names->itemData(index).toString(), names->currentText()}, exe->currentText().trimmed()};
		if (!valid(rule)) {
			hint->setText("Choose a Twitch result and enter an .exe filename without a path.");
			return;
		}
		if (rules.contains(rule.category.id) &&
		    (oldId != rule.category.id || rules.value(rule.category.id).exe != rule.exe) &&
		    QMessageBox::question(d, "Replace mapping", "Replace the saved mapping for this category?") !=
			    QMessageBox::Yes)
			return;
		auto next = rules;
		next.remove(oldId);
		next.insert(rule.category.id, rule);
		if (store(next))
			d->accept();
	});
	d->open();
}
} // namespace capture
