#pragma once
#include "twitch.hpp"
#include <QDialog>
#include <QPointer>

#include <QSet>
class QTreeWidget;
class QCheckBox;
class QLabel;
class QPushButton;
class QTableWidget;

namespace capture {
class SettingsWindow : public QDialog {
public:
	SettingsWindow(Host &host, QString path, Transport *transport = nullptr, QWidget *parent = nullptr);
	void present();
	void collection(QString name);
	void tick();
	void toggle();
	Twitch twitch;

private:
	Host &host;
	QString directory, currentCollection;
	QJsonObject settings;
	Rules rules;
	QMap<QString, Switcher> switchers;
	QSet<QString> selected;
	QTimer timer;
	QCheckBox *enabled;
	QLabel *connection, *category, *status;
	QPushButton *connectButton, *quick;
	QTreeWidget *sources;
	QPointer<QDialog> manager;
	QTableWidget *table = nullptr;
	bool broken = false;

	void account();
	void manage();
	void fill();
	void edit(Mapping initial, QString oldId = {});
	bool store(const Rules &next);
	void saveSettings();
	QString currentExecutable();
	void transfer(bool importing);
};
} // namespace capture
