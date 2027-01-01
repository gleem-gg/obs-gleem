/*
 * obs-gleem
 * Copyright (C) 2026 Anikeen UG (haftungsbeschränkt) & Co. KG
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <https://www.gnu.org/licenses/>.
 */

#include "gleem-account.hpp"
#include "gleem-dock.hpp"
#include "layers-source.hpp"
#include "log-redact.hpp"
#include "native-scenes.hpp"
#include "overlay-source.hpp"
#include "remote-setup.hpp"
#include "scene-menu.hpp"
#include "scene-switcher.hpp"
#include "settings-dialog.hpp"
#include "sidekick-controls.hpp"
#include "sidekick-source.hpp"
#include "slot-source.hpp"
#include "source-common.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <plugin-support.h>

#include <curl/curl.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

MODULE_EXPORT const char *obs_module_name(void)
{
	return "Gleem";
}

MODULE_EXPORT const char *obs_module_description(void)
{
	return obs_module_text("Gleem.Description");
}

bool obs_module_load(void)
{
	curl_global_init(CURL_GLOBAL_DEFAULT);
	install_log_redaction();

	GleemAccount::instance().load();
	GleemAccount::instance().set_changed_callback(refresh_gleem_properties);
	register_sidekick_source();
	register_overlay_source();
	register_slot_source();
	register_layers_source();
	register_mosaic_source();
	register_live_output();
	native_scenes::start();
	start_scene_menu();
	RemoteSetup::instance().start();
	SceneSwitcher::instance().load();
	register_gleem_dock();
	obs_frontend_add_tools_menu_item(
		obs_module_text("Gleem.Menu.Settings"), [](void *) { show_settings_dialog(); }, nullptr);

	obs_log(LOG_INFO, "loaded (version %s)", PLUGIN_VERSION);
	return true;
}

void obs_module_post_load(void)
{
	SceneSwitcher::instance().register_vendor();
}

void obs_module_unload(void)
{
	RemoteSetup::instance().stop();
	LiveVideo::shut_down();
	stop_scene_menu();
	native_scenes::stop();
	SceneSwitcher::instance().unload();
	GleemAccount::instance().shutdown();
	SidekickControls::instance().shutdown();
	remove_log_redaction();
	curl_global_cleanup();
	obs_log(LOG_INFO, "unloaded");
}
