#include "settings-window.hpp"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QTreeWidget>
#include <QFile>
#include <QCryptographicHash>
#include <QUrlQuery>
#include <QEventLoop>
#include <QTcpSocket>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
#include <QTemporaryDir>
#include <cstdio>
#include <cstdlib>

using namespace capture;
namespace {
int checks = 0;
#define CHECK(test) do { ++checks; if(!(test)){ std::fprintf(stderr,"FAILED line %d: %s\n",__LINE__,#test);std::exit(1); } } while(false)

const Mapping track{{"10", "Trackmania"}, "Trackmania.exe"};
const Mapping crysis{{"20", "Crysis 3 Remastered"}, "Crysis3Remastered.exe"};
const Window trackWindow = decodeWindow("Trackmania:Trackmania:TrackMania.EXE");
const Window crysisWindow = decodeWindow("Crysis 3 Remastered:CryENGINE:Crysis3Remastered.exe");

struct FakeHost : Host {
	Source source{"selected", "Current Game", "old:X:old.exe", true, false};
	QList<Window> available;
	int writes = 0;
	Source second{"second", "Current Game SDR", "other:class:sdr.exe", true, false};
	int scans = 0;
	QList<Source> sources() override { return {source, second}; }
	QList<Window> windows() override
	{
		++scans;
		return available;
	}
	bool select(const QString &id, const QString &selector) override
	{
		CHECK(id == source.id || id == second.id);
		(id == source.id ? source : second).selector = selector;
		++writes;
		return true;
	}
};

struct FakeNetwork : Transport {
	QList<Request> requests;
	QList<Reply> callbacks;
	QList<Message> sockets;
	QList<Cancel> flags;
	void request(Request req, Reply reply) override
	{
		requests.append(req);
		callbacks.append(reply);
	}
	Cancel listen(QUrl url, Message receive) override
	{
		CHECK(url.host() == "eventsub.wss.twitch.tv");
		sockets.append(receive);
		flags.append(std::make_shared<std::atomic_bool>(false));
		return flags.last();
	}
	void reply(int status, QJsonObject data = {})
	{
		CHECK(!callbacks.isEmpty());
		auto fn = callbacks.takeFirst();
		requests.removeFirst();
		fn({status, data});
	}
	void event(QString kind, QJsonObject payload, QString time = {})
	{
		auto fn = sockets.last();
		fn({{"metadata", QJsonObject{{"message_type", kind}, {"message_timestamp", time}}},
		    {"payload", payload}});
	}
	void update(const Category &game, QString channel = "123", QString time = {})
	{
		event("notification",
		      {{"subscription", QJsonObject{{"type", "channel.update"}}},
		       {"event", QJsonObject{{"category_id", game.id},
					     {"category_name", game.name},
					     {"broadcaster_user_id", channel}}}},
		      time);
	}
	void welcome() { event("session_welcome", {{"session", QJsonObject{{"id", "session"}}}}); }
	void connectAccount(Twitch &t)
	{
		t.start("fake", "renew");
		CHECK(requests.first().url.path() == "/oauth2/validate");
		reply(200, {{"client_id", defaultClient}, {"login", "tester"}, {"user_id", "123"}});
		welcome();
		auto obj = QJsonDocument::fromJson(requests.first().body).object();
		CHECK(requests.first().method == "POST" && obj["version"].toString() == "2");
		CHECK(obj["condition"].toObject()["broadcaster_user_id"].toString() == "123");
		CHECK(obj["transport"].toObject()["session_id"].toString() == "session");
		reply(202);
		CHECK(requests.first().url.query() == "broadcaster_id=123");
	}
	void snapshot(Category game)
	{
		reply(200, {{"data", QJsonArray{QJsonObject{{"broadcaster_id", "123"},
							    {"game_id", game.id},
							    {"game_name", game.name}}}}});
	}
};

void mappingTests()
{
	CHECK(decodeWindow("Game#3A Title#22:A:Game.exe").title == "Game: Title#");
	CHECK(decodeWindow("bad").selector.isEmpty());
	CHECK(valid(crysis));
	for (auto invalid : {"folder/game.exe", "C:\\game.exe", "x.exe.exe/", "*.exe", "game.bat", "", "game.exe\n"})
		CHECK(!valid({track.category, invalid}));
	Rules rules = {{"10", track}, {"20", crysis}};
	Rules read;
	CHECK(parseRules(serialize(rules), read));
	CHECK(read.size() == 2 && read["20"].exe == crysis.exe);
	CHECK(!parseRules("{}", read));
	CHECK(!parseRules(
		R"({"version":1,"mappings":[{"category":"A","id":"1","executable":"test.exe"},{"category":"B","id":"1","executable":"second.exe"}]})",
		read));
	CHECK(read.size() == 2);
	CHECK(!parseRules(R"({"version":1,"mappings":[{"category":"A","id":"1","executable":"../bad.exe"}]})", read));
	FakeHost host;
	Switcher s;
	auto update = [&](const Mapping &rule) {
		WindowScan scan{host, {}};
		return s.update(scan, host.source, rule);
	};
	CHECK(update(track).startsWith("Waiting"));
	host.available = {trackWindow, trackWindow};
	CHECK(update(track).startsWith("Multiple"));
	CHECK(host.writes == 0);
	host.available = {trackWindow};
	update(crysis);
	CHECK(host.writes == 0);
	host.available.append(crysisWindow);
	update(crysis);
	CHECK(host.writes == 1 && host.source.selector == crysisWindow.selector);
	host.source.capturing = true;
	CHECK(update(crysis).startsWith("Capturing"));
	host.source.selector = "Manual:Manual:Manual.exe";
	CHECK(update(crysis).startsWith("Manual"));
	CHECK(host.writes == 1);
	update({});
	host.source.specific = false;
	update(track);
	CHECK(host.writes == 1);
}

void authorizationTests(QString path)
{
	auto n = new FakeNetwork;
	Twitch t(path, n);
	QUrl browser;
	t.authorize(defaultClient, [&](QUrl url) {
		browser = url;
		return true;
	});
	CHECK(browser.host() == "id.twitch.tv");
	QUrlQuery params(browser);
	CHECK(params.queryItemValue("redirect_uri", QUrl::FullyDecoded) == redirectUri);
	CHECK(params.queryItemValue("code_challenge_method") == "S256");
	CHECK(params.queryItemValue("state").size() == 43);
	CHECK(!params.hasQueryItem("client_secret") && !params.hasQueryItem("code_verifier"));
	auto callback = [](QString state) {
		QTcpSocket socket;
		QEventLoop loop;
		QObject::connect(&socket, &QTcpSocket::disconnected, &loop, &QEventLoop::quit);
		QTimer::singleShot(2000, &loop, &QEventLoop::quit);
		socket.connectToHost(QHostAddress::LocalHost, 17653);
		socket.write(
			("GET /callback?code=example&state=" + state + " HTTP/1.1\r\nHost: localhost:17653\r\n\r\n")
				.toUtf8());
		loop.exec();
		return socket.readAll();
	};
	CHECK(callback("wrong").contains("400 Bad Request"));
	CHECK(n->requests.isEmpty());
	CHECK(callback(params.queryItemValue("state")).contains("200 OK"));
	CHECK(n->requests.size() == 1);
	auto req = n->requests.first();
	CHECK(req.method == "POST" && req.url.path() == "/oauth2/token");
	QUrlQuery exchange(QString::fromUtf8(req.body));
	auto verifier = exchange.queryItemValue("code_verifier").toLatin1();
	CHECK(verifier.size() == 43);
	CHECK(QCryptographicHash::hash(verifier, QCryptographicHash::Sha256)
		      .toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals) ==
	      params.queryItemValue("code_challenge").toLatin1());
	CHECK(exchange.queryItemValue("code") == "example");
	CHECK(!exchange.hasQueryItem("client_secret"));
	n->reply(200, {{"access_token", "fake-access"}, {"refresh_token", "fake-refresh"}});
	auto restoredNetwork = new FakeNetwork;
	Twitch restored(path, restoredNetwork);
	restored.restore();
	CHECK(restoredNetwork->requests.size() == 1 && restoredNetwork->requests.first().token == "fake-access");
	restored.signOut();
}

void networkTests(QString path)
{
	auto n = new FakeNetwork;
	Twitch t(path, n);
	n->connectAccount(t);
	n->update(crysis.category, "123", "2026-12-01T04:05:06.43Z");
	n->update(track.category, "123", "2026-12-01T04:05:06.4231Z");
	CHECK(t.category.id == "20");
	n->snapshot(track.category);
	CHECK(t.online && t.category.id == "20");
	n->update(track.category, "999");
	CHECK(t.category.id == "20");
	n->update({});
	CHECK(t.category.id.isEmpty());
	n->event("session_reconnect",
		 {{"session", QJsonObject{{"reconnect_url", "wss://eventsub.wss.twitch.tv/ws?test=1"}}}});
	CHECK(n->sockets.size() == 2 && !*n->flags.first());
	n->welcome();
	CHECK(*n->flags.first() && n->requests.first().url.path() == "/helix/channels");
	n->snapshot(track.category);
	CHECK(t.online && t.category.id == "10");
	t.search("A & B", [](QList<Category> data, QString) { CHECK(data.first().id == "10"); });
	CHECK(n->requests.first().url.toEncoded().contains("A%20%26%20B"));
	n->reply(200, {{"data", QJsonArray{QJsonObject{{"name", "Trackmania"}, {"id", "10"}}}}});
	auto lost = n->sockets.last();
	lost({});
	CHECK(!t.online && t.category.id.isEmpty());
	t.start("expired", "refresh+1");
	n->reply(401);
	CHECK(n->requests.first().body.contains("refresh%2B1") && !n->requests.first().body.contains("secret"));
	n->reply(200, {{"access_token", "new-test-token"}, {"refresh_token", "new-test-refresh"}});
	CHECK(n->requests.first().token == "new-test-token");
	QFile file(path + "/twitch.dat");
	CHECK(file.open(QIODevice::ReadOnly));
	CHECK(!file.readAll().contains("new-test"));
	file.close();
	t.signOut();
	n->reply(200, {{"client_id", defaultClient}, {"user_id", "123"}});
	CHECK(!t.online && t.login.isEmpty() && !QFile::exists(path + "/twitch.dat"));
}

void settingsTests(QString path)
{
	FakeHost host;
	auto n = new FakeNetwork;
	SettingsWindow window(host, path, n);
	CHECK(!window.isVisible() && !window.isModal());
	window.present();
	CHECK(window.isVisible() && window.windowTitle() == "Category Capture");
	window.present();
	CHECK(window.isVisible());
	window.collection("Test");
	auto list = window.findChild<QTreeWidget *>("sources");
	auto enabled = window.findChild<QCheckBox *>("enabled");
	CHECK(list && enabled && !enabled->isChecked());
	CHECK(list->topLevelItemCount() == 2);
	CHECK(list->topLevelItem(0)->checkState(0) == Qt::Unchecked);
	list->topLevelItem(0)->setCheckState(0, Qt::Checked);
	n->connectAccount(window.twitch);
	n->snapshot(track.category);
	host.available = {trackWindow};
	host.source.selector = trackWindow.selector;
	auto buttons = window.findChildren<QPushButton *>();
	for (auto button : buttons)
		if (button->text().startsWith("Map current"))
			button->click();
	auto editor = window.findChild<QDialog *>();
	CHECK(editor);
	auto fields = editor->findChildren<QComboBox *>();
	CHECK(fields.size() == 2 && fields[1]->currentText() == trackWindow.exe);
	for (auto button : editor->findChildren<QPushButton *>())
		if (button->text() == "Save")
			button->click();
	QFile file(path + "/mappings.json");
	Rules read;
	CHECK(file.open(QIODevice::ReadOnly) && parseRules(file.readAll(), read));
	CHECK(read.size() == 1 && read.first().exe == trackWindow.exe);
	window.close();
	QApplication::processEvents();
	CHECK(!window.isVisible());
	host.source.selector = crysisWindow.selector;
	window.tick();
	CHECK(host.writes == 0);
	window.toggle();
	CHECK(host.writes == 1 && host.source.selector == trackWindow.selector);
	n->update(track.category);
	CHECK(host.writes == 1);
	CHECK(host.second.selector == "other:class:sdr.exe");
	list->topLevelItem(1)->setCheckState(0, Qt::Checked);
	CHECK(host.writes == 2 && host.second.selector == trackWindow.selector);
	window.collection("Another");
	CHECK(!enabled->isChecked() && list->topLevelItem(0)->checkState(0) == Qt::Unchecked &&
	      list->topLevelItem(1)->checkState(0) == Qt::Unchecked);
	host.source.name = "A renamed source";
	window.collection("Test");
	CHECK(enabled->isChecked() && list->topLevelItem(0)->checkState(0) == Qt::Checked &&
	      list->topLevelItem(1)->checkState(0) == Qt::Checked);
	CHECK(list->topLevelItem(0)->text(0) == "A renamed source");
	n->update(crysis.category);
	CHECK(host.writes == 2);
	CHECK(window.findChild<QLabel *>("status")->text().startsWith("No mapping"));
	host.source.selector = host.second.selector = crysisWindow.selector;
	host.scans = 0;
	n->update(track.category);
	CHECK(host.writes == 4 && host.scans == 1);
	CHECK(!window.isVisible());
	window.present();
	CHECK(enabled->isChecked() && list->topLevelItem(0)->checkState(0) == Qt::Checked &&
	      list->topLevelItem(1)->checkState(0) == Qt::Checked);
	CHECK(window.twitch.online && window.twitch.category.id == track.category.id);
	for (auto *b : window.findChildren<QPushButton *>(QString(), Qt::FindDirectChildrenOnly))
		if (b->text() == "Close")
			b->click();
	CHECK(!window.isVisible());
	CHECK(host.source.selector == trackWindow.selector && host.second.selector == trackWindow.selector);
	host.source.selector = "Manual:X:manual.exe";
	host.second.capturing = true;
	window.tick();
	CHECK(list->topLevelItem(0)->text(1) == "Manual");
	CHECK(list->topLevelItem(1)->text(1) == "Capturing");
	CHECK(host.writes == 4);
	host.second.specific = false;
	window.tick();
	CHECK(list->topLevelItem(1)->text(1) == "Wrong mode" && host.writes == 4);
	list->topLevelItem(1)->setCheckState(0, Qt::Unchecked);
	host.second.specific = true;
	window.tick();
	CHECK(host.writes == 4);
	host.source.id = "replacement";
	window.tick();
	CHECK(list->topLevelItem(0)->checkState(0) == Qt::Unchecked);
	window.twitch.signOut();
	CHECK(host.writes == 4);
}
} // namespace
int main(int argc, char **argv)
{
	QApplication app(argc, argv);
	QTemporaryDir temp;
	CHECK(temp.isValid());
	mappingTests();
	authorizationTests(temp.path());
	networkTests(temp.path());
	settingsTests(temp.path());
	std::printf("Passed %d checks\n", checks);
}
