#pragma once
#include "mapping.hpp"
#include "transport.hpp"
#include <QTcpServer>
#include <QTimer>

namespace capture {
inline constexpr char defaultClient[] = "h78e2hbvy1o748u75mnlmklqk8r10u";
inline constexpr char redirectUri[] = "http://localhost:17653/callback";

class Twitch : public QObject {
public:
	explicit Twitch(QString directory, Transport *transport = nullptr);
	~Twitch() override;
	std::function<void()> changed;
	QString status = "Disconnected", login, clientId = defaultClient;
	Category category;
	bool online = false;
	void restore();
	void authorize(QString id, std::function<bool(const QUrl &)> open = {});
	void signOut();
	using Results = std::function<void(QList<Category>, QString)>;
	void search(QString query, Results results);
	void start(QByteArray token, QByteArray refresh);

private:
	QString file;
	Transport *network;
	QByteArray access, refreshToken, verifier, state;
	QString broadcaster, latestEvent;
	QTcpServer server;
	QTimer authDeadline, hourly, retry, watchdog;
	Cancel active, pending;
	int epoch = 0, stream = 0, revision = 0, backoff = 2;
	bool refreshing = false, unsaved = false;
	void report(QString text);
	void reset();
	void stopStream();
	void save();
	void exchange(QByteArray form, bool refresh);
	void validate();
	void refreshAccess();
	void subscribe(QString session);
	void listen(QUrl url, bool migrating = false);
	void snapshot();
	void offline(QString reason);
	void acceptBrowser();
	void send(Request request, Reply reply);
	Request helix(QString path) const;
};
} // namespace capture
