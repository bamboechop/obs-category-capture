#pragma once
#include <QMap>
#include <QString>
#include <QList>
#include <optional>

namespace capture {
struct Category {
	QString id, name;
};
struct Mapping {
	Category category;
	QString exe;
};
using Rules = QMap<QString, Mapping>;
struct Window {
	QString selector, title, exe;
};
struct Source {
	QString id, name, selector;
	bool specific = false, capturing = false;
};
struct Host {
	virtual ~Host() = default;
	virtual QList<Source> sources() = 0;
	virtual QList<Window> windows() = 0;
	virtual bool select(const QString &id, const QString &selector) = 0;
};

Window decodeWindow(const QString &selector);
bool valid(const Mapping &rule);
QByteArray serialize(const Rules &rules);
bool parseRules(const QByteArray &bytes, Rules &result);
bool saveFile(const QString &path, const QByteArray &bytes);

// Each refresh uses one consistent OBS window list for all checked sources.
// Skip enumeration entirely when every selected source is already capturing.
struct WindowScan {
	Host &host;
	std::optional<QList<Window>> cached;
	const QList<Window> &windows()
	{
		if (!cached)
			cached = host.windows();
		return *cached;
	}
};

class Switcher {
public:
	void reset();
	QString update(WindowScan &scan, const Source &source, const Mapping &rule);

private:
	QString sourceId, categoryId, executable, previous;
	bool overridden = false;
};
} // namespace capture
