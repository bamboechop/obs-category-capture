#include <obs-module.h>
#include <obs-frontend-api.h>
#include <obs-hotkey.h>
#include <plugin-support.h>
#include "settings-window.hpp"
#include <QAction>
#include <QDir>
#include <QCoreApplication>

OBS_DECLARE_MODULE()

namespace {
using namespace capture;
constexpr char toggleKey[] = "obs-category-capture.toggle";

bool game(obs_source_t *src)
{
	return src && !obs_source_removed(src) && strcmp(obs_source_get_unversioned_id(src), "game_capture") == 0;
}
bool windowMode(obs_data_t *settings)
{
	return strcmp(obs_data_get_string(settings, "capture_mode"), "window") == 0;
}

class ObsHost final : public Host {
public:
	QList<Source> sources() override
	{
		QList<Source> result;
		obs_enum_sources(
			[](void *ctx, obs_source_t *src) {
				if (!game(src))
					return true;
				auto settings = obs_source_get_settings(src);
				Source source{obs_source_get_uuid(src), obs_source_get_name(src),
					      obs_data_get_string(settings, "window"), windowMode(settings)};
				obs_data_release(settings);
				calldata_t cd = {};
				if (proc_handler_call(obs_source_get_proc_handler(src), "get_hooked", &cd))
					source.capturing = calldata_bool(&cd, "hooked");
				calldata_free(&cd);
				static_cast<QList<Source> *>(ctx)->append(source);
				return true;
			},
			&result);
		return result;
	}
	QList<Window> windows() override
	{
		QList<Window> result;
		// Use the type list to avoid running change callbacks for the old selection.
		auto props = obs_get_source_properties("game_capture");
		auto list = props ? obs_properties_get(props, "window") : nullptr;
		if (list && obs_property_get_type(list) == OBS_PROPERTY_LIST) {
			const auto count = obs_property_list_item_count(list);
			for (size_t i = 0; i < count; ++i) {
				// OBS may retain the unavailable previous selection as a disabled entry.
				if (obs_property_list_item_disabled(list, i))
					continue;
				auto item = decodeWindow(obs_property_list_item_string(list, i));
				if (!item.exe.isEmpty())
					result.append(item);
			}
		}
		if (props)
			obs_properties_destroy(props);
		return result;
	}
	bool select(const QString &id, const QString &selector) override
	{
		auto src = obs_get_source_by_uuid(id.toUtf8().constData());
		bool ok = false;
		if (game(src) && !selector.isEmpty()) {
			auto settings = obs_source_get_settings(src);
			if (windowMode(settings)) {
				auto patch = obs_data_create();
				obs_data_set_string(patch, "window", selector.toUtf8().constData());
				obs_source_update(src, patch);
				obs_data_release(patch);
				ok = true;
			}
			obs_data_release(settings);
		}
		obs_source_release(src);
		return ok;
	}
};

ObsHost host;
QPointer<SettingsWindow> settingsWindow;
QPointer<QAction> toolsAction;
obs_hotkey_id hotkey = OBS_INVALID_HOTKEY_ID;

void bindings(obs_data_t *data, bool saving, void *)
{
	if (hotkey == OBS_INVALID_HOTKEY_ID)
		return;
	if (saving) {
		auto keys = obs_hotkey_save(hotkey);
		obs_data_set_array(data, toggleKey, keys);
		obs_data_array_release(keys);
	} else {
		auto keys = obs_data_get_array(data, toggleKey);
		obs_hotkey_load(hotkey, keys);
		obs_data_array_release(keys);
	}
}
void onEvent(obs_frontend_event event, void *)
{
	if (!settingsWindow)
		return;
	switch (event) {
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_RENAMED: {
		auto name = obs_frontend_get_current_scene_collection();
		settingsWindow->collection(QString::fromUtf8(name));
		bfree(name);
		break;
	}
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP:
		settingsWindow->collection({});
		break;
	case OBS_FRONTEND_EVENT_EXIT:
	case OBS_FRONTEND_EVENT_SCRIPTING_SHUTDOWN:
		delete settingsWindow.data();
		break;
	default:
		break;
	}
}
} // namespace

MODULE_EXPORT const char *obs_module_name(void)
{
	return "Category Capture";
}
MODULE_EXPORT const char *obs_module_description(void)
{
	return "Follow your Twitch category with a mapped Game Capture window.";
}
MODULE_EXPORT const char *obs_module_author(void)
{
	return "bamboechop";
}

bool obs_module_load(void)
{
	auto *mainWindow = static_cast<QWidget *>(obs_frontend_get_main_window());
	if (!mainWindow)
		return false;
	auto path = obs_module_config_path("");
	QString directory = QString::fromUtf8(path);
	bfree(path);
	if (directory.isEmpty() || !QDir().mkpath(directory))
		return false;
	toolsAction = static_cast<QAction *>(obs_frontend_add_tools_menu_qaction("Category Capture"));
	if (!toolsAction)
		return false;
	settingsWindow = new capture::SettingsWindow(host, directory, nullptr, mainWindow);
	QObject::connect(toolsAction.data(), &QAction::triggered, settingsWindow.data(),
			 &capture::SettingsWindow::present);
	hotkey = obs_hotkey_register_frontend(
		toggleKey, "Category Capture: Toggle automatic switching",
		[](void *, obs_hotkey_id, obs_hotkey_t *, bool pressed) {
			if (pressed)
				QMetaObject::invokeMethod(
					QCoreApplication::instance(),
					[] {
						if (settingsWindow)
							settingsWindow->toggle();
					},
					Qt::QueuedConnection);
		},
		nullptr);
	obs_frontend_add_save_callback(bindings, nullptr);
	obs_frontend_add_event_callback(onEvent, nullptr);
	obs_log(LOG_INFO, "Loaded %s", PLUGIN_VERSION);
	return true;
}

void obs_module_unload(void)
{
	obs_frontend_remove_event_callback(onEvent, nullptr);
	obs_frontend_remove_save_callback(bindings, nullptr);
	if (hotkey != OBS_INVALID_HOTKEY_ID)
		obs_hotkey_unregister(hotkey);
	hotkey = OBS_INVALID_HOTKEY_ID;
	delete toolsAction.data();
	delete settingsWindow.data();
}
