#include "mapping.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>

namespace capture {
Window decodeWindow(const QString &selector)
{
	auto parts = selector.split(':');
	if (parts.size() != 3 || parts.last().isEmpty())
		return {};
	for (auto &s : parts)
		s.replace("#3A", ":").replace("#22", "#");
	return {selector, parts.first(), parts.last()};
}

bool valid(const Mapping &rule)
{
	static const QRegularExpression id(R"(^[1-9][0-9]{0,19}$)");
	static const QRegularExpression file(R"rx(^[^<>:"/\\|?*\x00-\x1f]+\.exe$)rx",
					     QRegularExpression::CaseInsensitiveOption);
	return id.match(rule.category.id).hasMatch() && !rule.category.name.trimmed().isEmpty() &&
	       rule.category.name.size() <= 256 && rule.exe.size() <= 255 && rule.exe == rule.exe.trimmed() &&
	       file.match(rule.exe).hasMatch();
}

QByteArray serialize(const Rules &rules)
{
	QJsonArray rows;
	for (const auto &rule : rules)
		rows.append(QJsonObject{{"id", rule.category.id},
					{"category", rule.category.name},
					{"executable", rule.exe}});
	return QJsonDocument(QJsonObject{{"version", 1}, {"mappings", rows}}).toJson();
}

bool parseRules(const QByteArray &bytes, Rules &result)
{
	auto obj = QJsonDocument::fromJson(bytes).object();
	if (obj["version"].toInt() != 1 || !obj["mappings"].isArray())
		return false;
	Rules next;
	for (auto value : obj["mappings"].toArray()) {
		auto row = value.toObject();
		Mapping rule{{row["id"].toString(), row["category"].toString()}, row["executable"].toString()};
		if (!valid(rule) || next.contains(rule.category.id))
			return false;
		next.insert(rule.category.id, rule);
	}
	result = next;
	return true;
}

bool saveFile(const QString &path, const QByteArray &bytes)
{
	QSaveFile file(path);
	return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

void Switcher::reset()
{
	*this = Switcher{};
}

QString Switcher::update(WindowScan &scan, const Source &source, const Mapping &rule)
{
	if (source.id != sourceId || rule.category.id != categoryId || executable != rule.exe) {
		reset();
		sourceId = source.id;
		categoryId = rule.category.id;
		executable = rule.exe;
		previous = source.selector;
	}
	if (!source.specific || source.id.isEmpty()) {
		reset();
		return "Wrong mode";
	}
	if (categoryId.isEmpty())
		return "No mapping for this category.";
	// Respect a manual Properties edit, including while waiting for a launch.
	if (previous != source.selector)
		overridden = true;
	if (overridden)
		return "Manual";
	previous = source.selector;
	if (source.capturing && decodeWindow(source.selector).exe.compare(executable, Qt::CaseInsensitive) == 0)
		return "Capturing";

	QList<Window> matches;
	for (const auto &w : scan.windows()) {
		if (!w.selector.isEmpty() && w.exe.compare(rule.exe, Qt::CaseInsensitive) == 0)
			matches.append(w);
	}
	if (matches.isEmpty())
		return "Waiting";
	if (matches.size() != 1)
		return "Multiple";
	const auto &match = matches.first();
	if (source.selector != match.selector) {
		if (!scan.host.select(source.id, match.selector))
			return "Failed";
		previous = match.selector;
	}

	return "Selected";
}
} // namespace capture
