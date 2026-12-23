#pragma once
#include <QObject>
#include <QThreadPool>
#include <QJsonObject>
#include <QUrl>
#include <atomic>
#include <memory>
#include <functional>

namespace capture {
struct Request {
	QUrl url;
	QByteArray method = "GET", token, client, body, type;
};
struct Response {
	int status = 0;
	QJsonObject data;
};
using Reply = std::function<void(Response)>;
using Message = std::function<void(QJsonObject)>;
using Cancel = std::shared_ptr<std::atomic_bool>;
class Transport : public QObject {
public:
	explicit Transport(QObject *parent = nullptr);
	~Transport() override;
	virtual void request(Request req, Reply reply);
	virtual Cancel listen(QUrl url, Message receive);

private:
	QThreadPool pool;
	std::atomic_bool stopping{false};
};
} // namespace capture
