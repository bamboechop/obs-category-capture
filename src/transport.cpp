#include "transport.hpp"
#include <QJsonDocument>
#include <QElapsedTimer>
#include <windows.h>
#include <winhttp.h>

namespace capture {
namespace {
struct Handle {
	HINTERNET value = nullptr;
	~Handle()
	{
		if (value)
			WinHttpCloseHandle(value);
	}
	operator HINTERNET() const { return value; }
};

// Only wait on worker threads. Keep both the receive buffer and callback
// context alive until WinHTTP sends the last HANDLE_CLOSING notification.
struct Exchange {
	HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	HANDLE closed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	DWORD status = 0;
	WINHTTP_WEB_SOCKET_STATUS read{};
	char buffer[16384]{};
	Handle session, connection;
	HINTERNET request = nullptr, socket = nullptr;
	std::atomic_bool &stopping;
	Cancel cancel;
	Exchange(std::atomic_bool &stop, Cancel flag) : stopping(stop), cancel(flag) {}
	~Exchange()
	{
		close(request);
		close(socket);
		CloseHandle(ready);
		CloseHandle(closed);
	}
	void close(HINTERNET &h)
	{
		if (!h)
			return;
		if (WinHttpCloseHandle(h))
			WaitForSingleObject(closed, INFINITE);
		h = nullptr;
		ResetEvent(closed);
	}
	static void CALLBACK callback(HINTERNET, DWORD_PTR context, DWORD code, void *info, DWORD size)
	{
		auto self = reinterpret_cast<Exchange *>(context);
		if (!self)
			return;
		if (code == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) {
			SetEvent(self->closed);
			return;
		}
		if (code != WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE &&
		    code != WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE &&
		    code != WINHTTP_CALLBACK_STATUS_READ_COMPLETE && code != WINHTTP_CALLBACK_STATUS_REQUEST_ERROR)
			return;
		self->status = code;
		if (code == WINHTTP_CALLBACK_STATUS_READ_COMPLETE) {
			if (self->socket && size >= sizeof(WINHTTP_WEB_SOCKET_STATUS))
				self->read = *static_cast<WINHTTP_WEB_SOCKET_STATUS *>(info);
			else
				self->read.dwBytesTransferred = size;
		}
		SetEvent(self->ready);
	}
	bool wait(DWORD expected, int timeout = 15000)
	{
		QElapsedTimer time;
		time.start();
		while (!stopping && !*cancel && time.elapsed() < timeout) {
			if (WaitForSingleObject(ready, 100) == WAIT_OBJECT_0)
				return status == expected;
		}
		return false;
	}
	int open(const Request &r, bool websocket)
	{
		if (!ready || !closed || stopping || *cancel)
			return 0;
		session.value = WinHttpOpen(L"OBS-Category-Capture/0.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr,
					    nullptr, WINHTTP_FLAG_ASYNC);
		if (!session)
			return 0;
		WinHttpSetTimeouts(session, 5000, 5000, 5000, 10000);
		connection.value =
			WinHttpConnect(session, r.url.host().toStdWString().c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
		if (!connection)
			return 0;
		auto path = r.url.path(QUrl::FullyEncoded);
		if (path.isEmpty())
			path = "/";
		if (r.url.hasQuery())
			path += "?" + r.url.query(QUrl::FullyEncoded);
		auto h = WinHttpOpenRequest(connection, QString::fromLatin1(r.method).toStdWString().c_str(),
					    path.toStdWString().c_str(), nullptr, nullptr, nullptr,
					    WINHTTP_FLAG_SECURE | WINHTTP_FLAG_ESCAPE_DISABLE);
		if (!h)
			return 0;
		DWORD_PTR ctx = reinterpret_cast<DWORD_PTR>(this);
		if (!WinHttpSetOption(h, WINHTTP_OPTION_CONTEXT_VALUE, &ctx, sizeof(ctx)) ||
		    WinHttpSetStatusCallback(h, callback,
					     WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES,
					     0) == WINHTTP_INVALID_STATUS_CALLBACK) {
			WinHttpCloseHandle(h);
			return 0;
		}
		request = h;
		DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
		if (!WinHttpSetOption(h, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects)))
			return 0;
		if (websocket && !WinHttpSetOption(h, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0))
			return 0;
		QByteArray headers;
		if (!r.token.isEmpty())
			headers += "Authorization: Bearer " + r.token + "\r\n";
		if (!r.client.isEmpty())
			headers += "Client-Id: " + r.client + "\r\n";
		if (!r.type.isEmpty())
			headers += "Content-Type: " + r.type + "\r\n";
		auto wide = QString::fromLatin1(headers).toStdWString();
		auto n = static_cast<DWORD>(r.body.size());
		if (!WinHttpSendRequest(h, wide.c_str(), static_cast<DWORD>(wide.size()),
					n ? const_cast<char *>(r.body.constData()) : nullptr, n, n, ctx) ||
		    !wait(WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE) || !WinHttpReceiveResponse(h, nullptr) ||
		    !wait(WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE))
			return 0;
		DWORD result = 0, len = sizeof(result);
		if (!WinHttpQueryHeaders(h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &result,
					 &len, nullptr))
			return 0;
		return static_cast<int>(result);
	}
	Response run(const Request &r)
	{
		int http = open(r, false);
		if (!http)
			return {};
		QByteArray bytes;
		while (bytes.size() < 1024 * 1024) {
			if (!WinHttpReadData(request, buffer, sizeof(buffer), nullptr) ||
			    !wait(WINHTTP_CALLBACK_STATUS_READ_COMPLETE))
				return {};
			if (!read.dwBytesTransferred)
				return {http, QJsonDocument::fromJson(bytes).object()};
			bytes.append(buffer, read.dwBytesTransferred);
		}
		return {};
	}
	void stream(const QUrl &url, const Message &publish)
	{
		Request r;
		r.url = url;
		if (open(r, true) != 101)
			return;
		socket = WinHttpWebSocketCompleteUpgrade(request, reinterpret_cast<DWORD_PTR>(this));
		if (!socket)
			return;
		close(request);
		ResetEvent(ready);
		QByteArray bytes;
		while (!stopping && !*cancel) {
			if (WinHttpWebSocketReceive(socket, buffer, sizeof(buffer), nullptr, nullptr) != NO_ERROR ||
			    !wait(WINHTTP_CALLBACK_STATUS_READ_COMPLETE, 35000))
				return;
			if (read.eBufferType != WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE &&
			    read.eBufferType != WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE)
				return;
			bytes.append(buffer, read.dwBytesTransferred);
			if (bytes.size() > 1024 * 1024)
				return;
			if (read.eBufferType == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) {
				auto obj = QJsonDocument::fromJson(bytes).object();
				if (obj.isEmpty())
					return;
				publish(obj);
				bytes.clear();
			}
		}
	}
};
} // namespace

Transport::Transport(QObject *parent) : QObject(parent)
{
	pool.setMaxThreadCount(6);
}
Transport::~Transport()
{
	stopping = true;
	pool.clear();
	pool.waitForDone();
}
void Transport::request(Request req, Reply reply)
{
	pool.start([this, req, reply] {
		Response response = Exchange(stopping, std::make_shared<std::atomic_bool>(false)).run(req);
		QMetaObject::invokeMethod(this, [reply, response] { reply(response); }, Qt::QueuedConnection);
	});
}
Cancel Transport::listen(QUrl url, Message receive)
{
	auto cancel = std::make_shared<std::atomic_bool>(false);
	pool.start([this, url, receive, cancel] {
		auto publish = [this, receive, cancel](QJsonObject data) {
			QMetaObject::invokeMethod(
				this,
				[receive, cancel, data] {
					if (!*cancel)
						receive(data);
				},
				Qt::QueuedConnection);
		};
		Exchange(stopping, cancel).stream(url, publish);
		publish({});
	});
	return cancel;
}
} // namespace capture
