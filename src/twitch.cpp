#include "twitch.hpp"
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QTcpSocket>
#include <QUrlQuery>
#include <windows.h>
#include <dpapi.h>

namespace capture {
namespace {
QByteArray protect(QByteArray data, bool encrypt)
{
	DATA_BLOB input{static_cast<DWORD>(data.size()), reinterpret_cast<BYTE *>(data.data())}, output{};
	BOOL ok = encrypt ? CryptProtectData(&input, L"Category Capture", nullptr, nullptr, nullptr,
					     CRYPTPROTECT_UI_FORBIDDEN, &output)
			  : CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN,
					       &output);
	if (!ok)
		return {};
	QByteArray result(reinterpret_cast<char *>(output.pbData), output.cbData);
	SecureZeroMemory(output.pbData, output.cbData);
	LocalFree(output.pbData);
	return result;
}
QByteArray base64url(const QByteArray &v)
{
	return v.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
}
QByteArray randomText()
{
	quint32 words[8];
	QRandomGenerator::system()->fillRange(words);
	return base64url(QByteArray(reinterpret_cast<char *>(words), sizeof(words)));
}
QByteArray form(const QList<QPair<QString, QString>> &values)
{
	QByteArray result;
	for (auto pair : values) {
		if (!result.isEmpty())
			result += '&';
		result += QUrl::toPercentEncoding(pair.first) + '=' + QUrl::toPercentEncoding(pair.second);
	}
	return result;
}
bool validClient(QString id)
{
	return QRegularExpression("^[a-zA-Z0-9]{1,80}$").match(id).hasMatch();
}
} // namespace

Twitch::Twitch(QString directory, Transport *transport)
	: file(directory + "/twitch.dat"),
	  network(transport ? transport : new Transport)
{
	network->setParent(this);
	for (auto t : {&authDeadline, &retry, &watchdog})
		t->setSingleShot(true);
	connect(&authDeadline, &QTimer::timeout, this, [this] {
		server.close();
		state.clear();
		verifier.clear();
		report("Sign-in timed out. Connect again.");
	});
	connect(&server, &QTcpServer::newConnection, this, &Twitch::acceptBrowser);
	connect(&hourly, &QTimer::timeout, this, &Twitch::validate);
	connect(&retry, &QTimer::timeout, this, &Twitch::validate);
	connect(&watchdog, &QTimer::timeout, this, [this] { offline("EventSub timed out"); });
}
Twitch::~Twitch()
{
	reset();
}

void Twitch::report(QString text)
{
	status = unsaved ? text + " · sign-in not saved" : text;
	if (changed)
		changed();
}
void Twitch::stopStream()
{
	++epoch;
	++stream;
	if (active)
		*active = true;
	if (pending)
		*pending = true;
	active.reset();
	pending.reset();
	online = false;
	category = {};
	hourly.stop();
	retry.stop();
	watchdog.stop();
}
void Twitch::reset()
{
	stopStream();
	++revision;
	latestEvent.clear();
	server.close();
	authDeadline.stop();
	refreshing = unsaved = false;
	login.clear();
	broadcaster.clear();
	access.clear();
	refreshToken.clear();
	state.clear();
	verifier.clear();
	backoff = 2;
}
void Twitch::signOut()
{
	reset();
	report(!QFile::exists(file) || QFile::remove(file)
		       ? "Disconnected"
		       : "Could not delete saved sign-in. Check folder permissions.");
}
void Twitch::restore()
{
	QFile f(file);
	if (!f.exists())
		return;
	if (f.open(QIODevice::ReadOnly)) {
		auto obj = QJsonDocument::fromJson(protect(f.readAll(), false)).object();
		auto id = obj["client"].toString();
		if (validClient(id) && !obj["access"].toString().isEmpty()) {
			clientId = id;
			start(obj["access"].toString().toUtf8(), obj["refresh"].toString().toUtf8());
			return;
		}
	}
	report("Could not read saved sign-in. Connect again.");
}
void Twitch::save()
{
	auto json = QJsonDocument(QJsonObject{{"client", clientId},
					      {"access", QString::fromUtf8(access)},
					      {"refresh", QString::fromUtf8(refreshToken)}})
			    .toJson();
	auto bytes = protect(json, true);
	unsaved = bytes.isEmpty() || !saveFile(file, bytes);
}

void Twitch::authorize(QString id, std::function<bool(const QUrl &)> open)
{
	if (!validClient(id)) {
		report("Enter a public Twitch Client ID.");
		return;
	}
	signOut();
	if (QFile::exists(file))
		return;
	clientId = id;
	if (!server.listen(QHostAddress::LocalHost, 17653)) {
		report("Local port 17653 is busy. Close the other sign-in and retry.");
		return;
	}
	verifier = randomText();
	state = randomText();
	auto challenge = base64url(QCryptographicHash::hash(verifier, QCryptographicHash::Sha256));
	auto query = form({{"response_type", "code"},
			   {"redirect_uri", redirectUri},
			   {"client_id", id},
			   {"state", state},
			   {"scope", ""},
			   {"code_challenge", challenge},
			   {"code_challenge_method", "S256"},
			   {"force_verify", "true"}});
	if (!open)
		open = QDesktopServices::openUrl;
	if (!open(QUrl::fromEncoded("https://id.twitch.tv/oauth2/authorize?" + query))) {
		reset();
		report("Could not open browser.");
		return;
	}
	authDeadline.start(180000);
	report("Complete sign-in in your browser.");
}

void Twitch::acceptBrowser()
{
	while (server.hasPendingConnections()) {
		auto socket = server.nextPendingConnection();
		socket->setReadBufferSize(8192);
		connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
		QTimer::singleShot(5000, socket, &QTcpSocket::abort);
		connect(socket, &QTcpSocket::readyRead, this, [this, socket, attempt = epoch, handled = false]() mutable {
			if (handled)
				return;
			if (!socket->canReadLine())
				return;
			handled = true;
			const auto fields = socket->readLine().trimmed().split(' ');
			QUrl url = QUrl::fromEncoded(fields.value(1));
			QUrlQuery q(url);
			bool valid = attempt == epoch && server.isListening() && fields.value(0) == "GET" &&
				     url.isRelative() && url.path() == "/callback" && !state.isEmpty() &&
				     q.queryItemValue("state") == QString::fromLatin1(state);
			auto code = q.queryItemValue("code", QUrl::FullyDecoded);
			socket->write(valid && !code.isEmpty() ? "HTTP/1.1 200 OK\r\n"
							       : "HTTP/1.1 400 Bad Request\r\n");
			socket->write(
				"Content-Type: text/plain\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n");
			socket->write(valid && !code.isEmpty()
					      ? "Return to Category Capture in OBS to check your connection."
					      : "Sign-in cancelled or invalid.");
			socket->disconnectFromHost();
			if (!valid)
				return;
			authDeadline.stop();
			server.close();
			state.clear();
			if (code.isEmpty()) {
				verifier.clear();
				report("Sign-in cancelled.");
				return;
			}
			auto body = form({{"client_id", clientId},
					  {"code", code},
					  {"code_verifier", verifier},
					  {"grant_type", "authorization_code"},
					  {"redirect_uri", redirectUri}});
			verifier.clear();
			exchange(body, false);
		});
	}
}

void Twitch::send(Request req, Reply reply)
{
	network->request(req, [this, generation = epoch, reply](Response r) {
		if (generation == epoch)
			reply(r);
	});
}
Request Twitch::helix(QString path) const
{
	Request req;
	req.url = QUrl::fromEncoded("https://api.twitch.tv/helix/" + path.toUtf8());
	req.token = access;
	req.client = clientId.toUtf8();
	return req;
}
void Twitch::exchange(QByteArray body, bool refresh)
{
	Request req;
	req.url = QUrl("https://id.twitch.tv/oauth2/token");
	req.body = body;
	req.method = "POST";
	req.type = "application/x-www-form-urlencoded";
	send(req, [this, refresh](Response r) {
		refreshing = false;
		auto token = r.data["access_token"].toString().toUtf8();
		if (r.status == 200 && !token.isEmpty()) {
			start(token, r.data["refresh_token"].toString().toUtf8());
			save();
		} else if (refresh && (r.status == 0 || r.status == 429 || r.status >= 500)) {
			offline("Twitch unavailable");
		} else {
			signOut();
			report("Sign-in expired or failed. Connect again.");
		}
	});
}
void Twitch::start(QByteArray token, QByteArray refresh)
{
	reset();
	access = token;
	refreshToken = refresh;
	report("Verifying Twitch account…");
	validate();
}
void Twitch::validate()
{
	if (access.isEmpty() || refreshing)
		return;
	Request req;
	req.url = QUrl("https://id.twitch.tv/oauth2/validate");
	req.token = access;
	send(req, [this](Response r) {
		if (r.status == 401) {
			refreshAccess();
			return;
		}
		if (r.status != 200) {
			offline("Cannot reach Twitch");
			return;
		}
		if (r.data["client_id"].toString() != clientId || r.data["user_id"].toString().isEmpty()) {
			signOut();
			report("Wrong Twitch client or account. Connect again.");
			return;
		}
		login = r.data["login"].toString();
		broadcaster = r.data["user_id"].toString();
		hourly.start(3600000);
		if (!active) {
			report("Connecting to EventSub…");
			listen(QUrl("wss://eventsub.wss.twitch.tv/ws?keepalive_timeout_seconds=20"));
		}
	});
}
void Twitch::refreshAccess()
{
	if (refreshing)
		return;
	if (refreshToken.isEmpty()) {
		signOut();
		report("Connect again to renew sign-in.");
		return;
	}
	stopStream();
	refreshing = true;
	report("Renewing sign-in…");
	exchange(form({{"client_id", clientId},
		       {"grant_type", "refresh_token"},
		       {"refresh_token", QString::fromUtf8(refreshToken)}}),
		 true);
}
void Twitch::offline(QString reason)
{
	stopStream();
	retry.start(backoff * 1000);
	report(reason + QString(". Retrying in %1 s.").arg(backoff));
	backoff = qMin(60, backoff * 2);
}
void Twitch::listen(QUrl url, bool migrating)
{
	if (url.scheme() != "wss" || url.host() != "eventsub.wss.twitch.tv" || url.port(443) != 443 ||
	    !url.userInfo().isEmpty()) {
		offline("Unexpected EventSub address");
		return;
	}
	auto current = ++stream;
	watchdog.start(30000);
	auto handle = network->listen(url, [this, current, migrating](QJsonObject message) {
		if (current != stream)
			return;
		if (message.isEmpty()) {
			offline("Twitch connection lost");
			return;
		}
		auto type = message["metadata"].toObject()["message_type"].toString();
		auto payload = message["payload"].toObject();
		auto session = payload["session"].toObject();
		watchdog.start(30000);
		if (type == "session_welcome") {
			if (migrating) {
				if (active)
					*active = true;
				active = pending;
				pending.reset();
				snapshot();
			} else
				subscribe(session["id"].toString());
		} else if (type == "session_reconnect") {
			online = false;
			report("Reconnecting…");
			listen(QUrl(session["reconnect_url"].toString()), true);
		} else if (type == "revocation") {
			offline("Subscription revoked");
		} else if (type == "notification") {
			auto subscription = payload["subscription"].toObject();
			auto event = payload["event"].toObject();
			if (subscription["type"].toString() != "channel.update" ||
			    event["broadcaster_user_id"].toString() != broadcaster || !event.contains("category_id"))
				return;
			// Twitch can redeliver notifications. Compare the UTC timestamps with
			// fractional seconds padded to the same precision before accepting a change.
			auto time = message["metadata"].toObject()["message_timestamp"].toString();
			if (time.endsWith('Z')) {
				time.chop(1);
				if (!time.contains('.'))
					time += '.';
				time = time.leftJustified(29, '0');
				if (!latestEvent.isEmpty() && time <= latestEvent)
					return;
				latestEvent = time;
			}
			++revision;
			category = {event["category_id"].toString(), event["category_name"].toString()};
			online = true;
			backoff = 2;
			report("Connected");
		}
	});
	if (migrating)
		pending = handle;
	else
		active = handle;
}
void Twitch::subscribe(QString session)
{
	auto req = helix("eventsub/subscriptions");
	req.method = "POST";
	req.type = "application/json";
	req.body =
		QJsonDocument(QJsonObject{{"type", "channel.update"},
					  {"version", "2"},
					  {"condition", QJsonObject{{"broadcaster_user_id", broadcaster}}},
					  {"transport", QJsonObject{{"method", "websocket"}, {"session_id", session}}}})
			.toJson(QJsonDocument::Compact);
	send(req, [this, current = stream](Response r) {
		if (current != stream)
			return;
		if (r.status == 401) {
			refreshAccess();
			return;
		}
		if (r.status != 202) {
			offline(QString("Subscription failed (%1)").arg(r.status));
			return;
		}
		snapshot();
	});
}
void Twitch::snapshot()
{
	send(helix("channels?broadcaster_id=" + broadcaster), [this, current = stream,
							       expected = revision](Response r) {
		if (current != stream || expected != revision)
			return;
		if (r.status == 401) {
			refreshAccess();
			return;
		}
		auto list = r.data["data"].toArray();
		auto row = list.isEmpty() ? QJsonObject{} : list.first().toObject();
		if (r.status != 200 || row["broadcaster_id"].toString() != broadcaster || !row.contains("game_id")) {
			offline("Could not read category");
			return;
		}
		category = {row["game_id"].toString(), row["game_name"].toString()};
		online = true;
		backoff = 2;
		report("Connected");
	});
}
void Twitch::search(QString query, Results results)
{
	if (!online) {
		results({}, "Connect to Twitch to search.");
		return;
	}
	send(helix("search/categories?first=25&query=" + QString::fromLatin1(QUrl::toPercentEncoding(query))),
	     [this, results](Response r) {
		     QList<Category> list;
		     if (r.status == 200) {
			     for (auto value : r.data["data"].toArray()) {
				     auto obj = value.toObject();
				     list.append(Category{obj["id"].toString(), obj["name"].toString()});
			     }
		     }
		     results(list, r.status == 200 ? (list.isEmpty() ? "No categories found." : "")
						   : "Search failed. Try again.");
		     if (r.status == 401)
			     refreshAccess();
	     });
}
} // namespace capture
