/*
 * obs-gleem
 * Copyright (C) 2027 Anikeen UG (haftungsbeschränkt) & Co. KG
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

#include "scene-switcher.hpp"

#include <obs-frontend-api.h>
#include <obs.hpp>
#include <plugin-support.h>
#include <util/platform.h>

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <memory>

#include "obs-websocket-api.h"

namespace {

constexpr const char *vendor_name = "gleem";
constexpr const char *irl_control = "obs-irl-control";
constexpr auto answer_max_age = std::chrono::seconds(30);

struct HotkeyInfo {
	const char *name;
	const char *text;
	// The same hotkey in IRL Control's settings.
	const char *irl_control_name;
};

constexpr HotkeyInfo hotkey_infos[] = {
	{"gleem.switching.pause", "Gleem.Hotkey.Pause", "irl_control.pause"},
	{"gleem.switching.resume", "Gleem.Hotkey.Resume", "irl_control.resume"},
	{"gleem.switching.toggle", "Gleem.Hotkey.Toggle", "irl_control.toggle"},
	{"gleem.switching.online", "Gleem.Hotkey.Online", "irl_control.force_online"},
	{"gleem.switching.offline", "Gleem.Hotkey.Offline", "irl_control.force_offline"},
};

std::string config_path(const char *file)
{
	char *path = obs_module_config_path(file);
	std::string result = path ? path : "";
	bfree(path);
	return result;
}

// Next to this plugin's own folder.
std::string irl_control_config_path()
{
	std::string path = config_path("");
	while (!path.empty() && (path.back() == '/' || path.back() == '\\'))
		path.pop_back();
	const size_t slash = path.find_last_of("/\\");
	return slash == std::string::npos ? "" : path.substr(0, slash + 1) + irl_control + "/config.json";
}

const IrlDevice *find_device(const std::vector<IrlDevice> &devices, const std::string &uuid)
{
	for (const IrlDevice &device : devices)
		if (device.uuid == uuid)
			return &device;
	return nullptr;
}

// Without a choice: the first that streams, or else the first of all.
const IrlDevice *pick_device(const std::vector<IrlDevice> &devices)
{
	for (const IrlDevice &device : devices)
		if (device.stream)
			return &device;
	return devices.empty() ? nullptr : &devices.front();
}

StreamHealth judge(const IrlDevice &device, int max_rtt_ms)
{
	if (!device.complete)
		return StreamHealth::Unknown;
	// gleem.gg says so itself: the device is gone, or streams nothing.
	if (!device.online || !device.stream)
		return StreamHealth::Unhealthy;
	if (!device.stream->healthy)
		return StreamHealth::Unknown;
	if (!*device.stream->healthy)
		return StreamHealth::Unhealthy;
	return max_rtt_ms > 0 && device.stream->rtt_ms > max_rtt_ms ? StreamHealth::Unhealthy : StreamHealth::Healthy;
}

// On the UI thread only.
bool switch_scene(const std::string &name)
{
	OBSSourceAutoRelease source = obs_get_source_by_name(name.c_str());
	if (!source || !obs_scene_from_source(source))
		return false;
	OBSSourceAutoRelease current = obs_frontend_get_current_scene();
	if (current != source)
		obs_frontend_set_current_scene(source);
	return true;
}

const char *health_name(StreamHealth health)
{
	switch (health) {
	case StreamHealth::Healthy:
		return "online";
	case StreamHealth::Unhealthy:
		return "offline";
	default:
		return "unknown";
	}
}

void fill_status(obs_data_t *out)
{
	const SwitchStatus s = SceneSwitcher::instance().status();
	obs_data_set_bool(out, "configured", s.settings.scenes_chosen());
	obs_data_set_bool(out, "enabled", s.settings.enabled);
	obs_data_set_bool(out, "running", s.running());
	obs_data_set_bool(out, "paused", s.paused);
	obs_data_set_string(out, "blocked_by", s.blocked ? irl_control : "");
	obs_data_set_string(out, "device", s.device_name.c_str());
	obs_data_set_string(out, "state", health_name(s.health));
	obs_data_set_bool(out, "marked_offline", s.marked_offline);
	obs_data_set_double(out, "ms_rtt", s.rtt_ms);
	obs_data_set_double(out, "mbps", std::round(s.bitrate_bps / 10000) / 100);
	obs_data_set_int(out, "links", s.live_links);
	obs_data_set_int(out, "offline_duration", s.unhealthy_s);
	obs_data_set_string(out, "missing_scene", s.missing_scene.c_str());
	obs_data_set_string(out, "last_error", s.last_error.c_str());
}

void fill_settings(obs_data_t *out, const SwitchSettings &s)
{
	obs_data_set_bool(out, "enabled", s.enabled);
	obs_data_set_string(out, "device_uuid", s.device_uuid.c_str());
	obs_data_set_string(out, "scene_online", s.online_scene.c_str());
	obs_data_set_string(out, "scene_offline", s.offline_scene.c_str());
	obs_data_set_int(out, "max_ms_rtt", s.max_rtt_ms);
	obs_data_set_int(out, "offline_threshold_sec", s.threshold_s);
	obs_data_set_bool(out, "start_paused", s.start_paused);
}

using Action = void (*)(SceneSwitcher &);

// The requests of obs-irl-control, under the same names. Each answers with the
// status after it.
struct VendorRequest {
	const char *name;
	Action action;
};

const VendorRequest vendor_requests[] = {
	{"GetStatus",
	 [](SceneSwitcher &) {
	 }},
	{"Pause",
	 [](SceneSwitcher &s) {
		 s.pause();
	 }},
	{"Resume",
	 [](SceneSwitcher &s) {
		 s.resume();
	 }},
	{"TogglePause",
	 [](SceneSwitcher &s) {
		 s.toggle_pause();
	 }},
	{"ForceOnline",
	 [](SceneSwitcher &s) {
		 s.force(true);
	 }},
	{"ForceOffline",
	 [](SceneSwitcher &s) {
		 s.force(false);
	 }},
};

void run_vendor_request(obs_data_t *, obs_data_t *response, void *param)
{
	static_cast<const VendorRequest *>(param)->action(SceneSwitcher::instance());
	fill_status(response);
}

void get_config(obs_data_t *, obs_data_t *response, void *)
{
	fill_settings(response, SceneSwitcher::instance().settings());
}

} // namespace

SceneSwitcher &SceneSwitcher::instance()
{
	static SceneSwitcher switcher;
	return switcher;
}

void SceneSwitcher::load()
{
	OBSDataAutoRelease data = obs_data_create_from_json_file_safe(config_path("switching.json").c_str(), "bak");
	const bool first = !data;
	if (first)
		data = obs_data_create();

	{
		SwitchSettings s;
		obs_data_set_default_int(data, "max_ms_rtt", s.max_rtt_ms);
		obs_data_set_default_int(data, "offline_threshold_sec", s.threshold_s);
		s.device_uuid = obs_data_get_string(data, "device_uuid");
		s.online_scene = obs_data_get_string(data, "scene_online");
		s.offline_scene = obs_data_get_string(data, "scene_offline");
		s.max_rtt_ms = std::max(0, static_cast<int>(obs_data_get_int(data, "max_ms_rtt")));
		s.threshold_s = std::max(0, static_cast<int>(obs_data_get_int(data, "offline_threshold_sec")));
		s.start_paused = obs_data_get_bool(data, "start_paused");
		s.enabled = obs_data_get_bool(data, "enabled") && s.scenes_chosen();

		std::lock_guard lock(mutex_);
		status_.settings = s;
		status_.paused = s.enabled && s.start_paused;
		status_.imported = obs_data_get_bool(data, "imported");
	}

	for (int i = 0; i < hotkey_count; i++) {
		hotkeys_[i] = obs_hotkey_register_frontend(hotkey_infos[i].name, obs_module_text(hotkey_infos[i].text),
							   hotkey_pressed, this);
		OBSDataArrayAutoRelease bindings = obs_data_get_array(data, hotkey_infos[i].name);
		if (bindings)
			obs_hotkey_load(hotkeys_[i], bindings);
	}
	saved_ = obs_data_get_json(to_data());
	if (first)
		import_irl_control();

	GleemAccount::instance().set_polled_callback([](const DevicePoll &poll) {
		obs_queue_task(
			OBS_TASK_UI,
			[](void *param) {
				std::unique_ptr<DevicePoll> poll(static_cast<DevicePoll *>(param));
				SceneSwitcher::instance().on_poll(*poll);
			},
			new DevicePoll(poll), false);
	});
	obs_frontend_add_event_callback(frontend_event, this);
	obs_frontend_add_save_callback(frontend_save, this);
}

// Once, for someone who comes from IRL Control with its Gleem type: as long as
// nothing was ever set up here. Its file holds a token, which stays there.
void SceneSwitcher::import_irl_control()
{
	// Not the "safe" variant: that one may put a backup in place.
	OBSDataAutoRelease old = obs_data_create_from_json_file(irl_control_config_path().c_str());
	if (!old || strcmp(obs_data_get_string(old, "stats_server_type"), "gleem") != 0)
		return;

	{
		std::lock_guard lock(mutex_);
		SwitchSettings &s = status_.settings;
		const std::string uuid = obs_data_get_string(old, "stats_server_publisher");
		if (uuid.size() == 36 && uuid.find_first_not_of("0123456789abcdefABCDEF-") == std::string::npos)
			s.device_uuid = uuid;
		s.online_scene = obs_data_get_string(old, "scene_normal");
		s.offline_scene = obs_data_get_string(old, "scene_offline");
		if (obs_data_has_user_value(old, "max_ms_rtt"))
			s.max_rtt_ms = std::max(0, static_cast<int>(obs_data_get_int(old, "max_ms_rtt")));
		if (obs_data_has_user_value(old, "offline_threshold_sec"))
			s.threshold_s = std::max(0, static_cast<int>(obs_data_get_int(old, "offline_threshold_sec")));
		s.start_paused = obs_data_get_bool(old, "start_paused");
		status_.imported = true;
	}
	for (int i = 0; i < hotkey_count; i++) {
		OBSDataArrayAutoRelease bindings = obs_data_get_array(old, hotkey_infos[i].irl_control_name);
		if (bindings)
			obs_hotkey_load(hotkeys_[i], bindings);
	}
	save_if_changed();
	obs_log(LOG_INFO, "Took over the scene switching settings of IRL Control; switching stays off until turned on");
}

void SceneSwitcher::start()
{
	std::lock_guard lock(mutex_);
	started_ = true;
	status_.blocked = obs_get_module(irl_control) != nullptr;
	if (status_.blocked && status_.settings.enabled)
		obs_log(LOG_WARNING, "Scene switching stays paused while the IRL Control plugin is loaded");
	update_watch_locked();
}

void SceneSwitcher::stop()
{
	{
		std::lock_guard lock(mutex_);
		if (!started_)
			return;
		started_ = false;
		update_watch_locked();
	}
	save_if_changed();
}

void SceneSwitcher::unload()
{
	obs_frontend_remove_save_callback(frontend_save, this);
	obs_frontend_remove_event_callback(frontend_event, this);
	GleemAccount::instance().set_polled_callback(nullptr);
	stop();
}

SwitchStatus SceneSwitcher::status() const
{
	std::lock_guard lock(mutex_);
	SwitchStatus status = status_;
	// Signed out, switched off or stuck in a request: the last answer no
	// longer says how the stream is doing.
	const std::optional<DevicePoll> poll = GleemAccount::instance().last_poll();
	if (!poll || std::chrono::steady_clock::now() - poll->at > answer_max_age) {
		status.health = StreamHealth::Unknown;
		status.rtt_ms = status.bitrate_bps = 0;
		status.live_links = 0;
		if (!poll)
			status.last_error.clear();
	}
	if (unhealthy_at_ && status.health == StreamHealth::Unhealthy)
		status.unhealthy_now_s = std::chrono::duration<double>(
						 unhealthy_for_ + (std::chrono::steady_clock::now() - *unhealthy_at_))
						 .count();
	return status;
}

void SceneSwitcher::apply(const SwitchSettings &settings)
{
	{
		std::lock_guard lock(mutex_);
		const SwitchSettings old = status_.settings;
		status_.settings = settings;
		status_.settings.enabled = settings.enabled && settings.scenes_chosen();
		status_.imported = false;
		status_.missing_scene.clear();
		if (!status_.settings.enabled || !old.enabled) {
			status_.paused = false;
			status_.marked_offline = false;
		}
		if (settings.device_uuid != old.device_uuid) {
			status_.marked_offline = false;
			status_.health = StreamHealth::Unknown;
			status_.device_uuid.clear();
			followed_.clear();
		}
		forget_unhealthy_locked();
		update_watch_locked();
	}
	save_if_changed();
}

void SceneSwitcher::set_paused(bool paused)
{
	OBSSourceAutoRelease current = obs_frontend_get_current_scene();
	const bool on_offline_scene = current && settings().offline_scene == obs_source_get_name(current);
	{
		std::lock_guard lock(mutex_);
		if (!status_.settings.enabled || status_.paused == paused)
			return;
		status_.paused = paused;
		// Whoever left the offline scene meanwhile wants to be where they are.
		if (!paused && !on_offline_scene)
			status_.marked_offline = false;
		forget_unhealthy_locked();
		update_watch_locked();
	}
	obs_log(LOG_INFO, "Scene switching %s", paused ? "paused" : "resumed");

	OBSDataAutoRelease data = obs_data_create();
	obs_data_set_bool(data, "paused", paused);
	emit_event("PausedChanged", data);
}

void SceneSwitcher::force(bool online)
{
	const SwitchSettings s = settings();
	const std::string &scene = online ? s.online_scene : s.offline_scene;
	if (scene.empty())
		return;
	obs_queue_task(
		OBS_TASK_UI,
		[](void *param) {
			const std::unique_ptr<std::string> scene(static_cast<std::string *>(param));
			SceneSwitcher &self = instance();
			{
				std::lock_guard lock(self.mutex_);
				if (!self.started_)
					return;
			}
			const bool switched = switch_scene(*scene);
			obs_log(switched ? LOG_INFO : LOG_WARNING,
				switched ? "Switched to scene '%s' by hand" : "Scene '%s' does not exist",
				scene->c_str());
			std::lock_guard lock(self.mutex_);
			self.status_.missing_scene = switched ? "" : *scene;
		},
		new std::string(scene), false);
}

void SceneSwitcher::forget_unhealthy_locked()
{
	unhealthy_for_ = {};
	unhealthy_at_.reset();
	gap_ = false;
	status_.unhealthy_s = 0;
}

void SceneSwitcher::update_watch_locked()
{
	const Watch want = !started_ || !status_.settings.enabled ? Watch::None
			   : status_.running()                    ? Watch::Closely
								  : Watch::Normal;
	if (want == watch_)
		return;
	if (watch_ != Watch::None)
		GleemAccount::instance().unwatch(watch_ == Watch::Closely);
	if (want != Watch::None)
		GleemAccount::instance().watch(want == Watch::Closely);
	watch_ = want;
}

void SceneSwitcher::on_poll(const DevicePoll &poll)
{
	std::string scene;
	bool offline = false;
	int seconds = 0;
	{
		std::lock_guard lock(mutex_);
		if (!started_)
			return;

		const bool answered = poll.result == FetchResult::Ok;
		const std::string &chosen = status_.settings.device_uuid;
		const IrlDevice *device = nullptr;
		if (answered) {
			if (!chosen.empty() || !followed_.empty())
				device = find_device(poll.devices, chosen.empty() ? followed_ : chosen);
			else
				device = pick_device(poll.devices);
			// The one that streams stays the one: another device on the
			// account says nothing about this stream.
			if (chosen.empty() && device && device->stream)
				followed_ = device->uuid;
		}
		const StreamHealth health = device ? judge(*device, status_.settings.max_rtt_ms)
						   : StreamHealth::Unknown;
		const IrlStream *stream = device && device->stream ? &*device->stream : nullptr;
		status_.health = health;
		status_.last_error = poll.error;
		if (answered) {
			status_.device_uuid = device ? device->uuid : "";
			status_.device_name = device ? device->name : "";
		}
		status_.rtt_ms = stream ? stream->rtt_ms : 0;
		status_.rtt_too_high = health == StreamHealth::Unhealthy && stream && stream->healthy == true;
		status_.bitrate_bps = stream ? stream->bitrate_bps : 0;
		status_.live_links = stream ? static_cast<int>(std::count_if(stream->links.begin(), stream->links.end(),
									     [](const IrlLink &l) { return l.live; }))
					    : 0;

		if (sign_in_ != poll.sign_in)
			gap_ = true;
		sign_in_ = poll.sign_in;

		if (!status_.running())
			return;
		if (health == StreamHealth::Unknown) {
			gap_ = true;
			return;
		}

		if (health == StreamHealth::Healthy) {
			forget_unhealthy_locked();
			if (!status_.marked_offline)
				return;
			scene = status_.settings.online_scene;
		} else {
			if (unhealthy_at_) {
				auto step = poll.at - *unhealthy_at_;
				// The stream may have been fine while nobody could
				// tell, so that time counts as one poll at most.
				if (gap_)
					step = std::min<std::chrono::steady_clock::duration>(step,
											     std::chrono::seconds(2));
				unhealthy_for_ += step;
			}
			unhealthy_at_ = poll.at;
			gap_ = false;
			seconds = static_cast<int>(
				std::chrono::duration_cast<std::chrono::seconds>(unhealthy_for_).count());
			status_.unhealthy_s = seconds;
			if (status_.marked_offline ||
			    unhealthy_for_ < std::chrono::seconds(status_.settings.threshold_s))
				return;
			scene = status_.settings.offline_scene;
			offline = true;
		}
	}

	// Not under the lock: OBS tells every plugin about the new scene.
	const bool switched = switch_scene(scene);
	{
		std::lock_guard lock(mutex_);
		if (!switched) {
			// Tried again with the next answer.
			if (status_.missing_scene != scene)
				obs_log(LOG_WARNING, "Cannot switch: scene '%s' does not exist", scene.c_str());
			status_.missing_scene = scene;
			return;
		}
		status_.missing_scene.clear();
		status_.marked_offline = offline;
	}

	OBSDataAutoRelease data = obs_data_create();
	if (offline) {
		obs_log(LOG_INFO, "The stream has been unhealthy for %d seconds, switched to scene '%s'", seconds,
			scene.c_str());
		obs_data_set_int(data, "offline_duration", seconds);
		emit_event("StreamOffline", data);
	} else {
		obs_log(LOG_INFO, "The stream is healthy again, switched to scene '%s'", scene.c_str());
		emit_event("StreamReconnected", data);
	}
}

OBSDataAutoRelease SceneSwitcher::to_data() const
{
	OBSDataAutoRelease data = obs_data_create();
	{
		std::lock_guard lock(mutex_);
		fill_settings(data, status_.settings);
		if (status_.imported)
			obs_data_set_bool(data, "imported", true);
	}
	for (int i = 0; i < hotkey_count; i++) {
		OBSDataArrayAutoRelease bindings = obs_hotkey_save(hotkeys_[i]);
		if (bindings)
			obs_data_set_array(data, hotkey_infos[i].name, bindings);
	}
	return data;
}

void SceneSwitcher::save_if_changed()
{
	OBSDataAutoRelease data = to_data();
	const std::string json = obs_data_get_json(data);
	if (json == saved_)
		return;

	os_mkdirs(config_path("").c_str());
	const std::string path = config_path("switching.json");
	if (obs_data_save_json_safe(data, path.c_str(), "tmp", "bak"))
		saved_ = json;
	else
		obs_log(LOG_WARNING, "Could not save the scene switching settings to %s", path.c_str());
}

void SceneSwitcher::frontend_event(enum obs_frontend_event event, void *param)
{
	auto *self = static_cast<SceneSwitcher *>(param);
	if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING)
		self->start();
	else if (event == OBS_FRONTEND_EVENT_EXIT)
		self->stop();
}

// OBS saves after its settings window closed, which is where hotkeys change.
void SceneSwitcher::frontend_save(obs_data_t *, bool saving, void *param)
{
	if (saving)
		static_cast<SceneSwitcher *>(param)->save_if_changed();
}

void SceneSwitcher::hotkey_pressed(void *param, obs_hotkey_id id, obs_hotkey_t *, bool pressed)
{
	if (!pressed)
		return;
	auto *self = static_cast<SceneSwitcher *>(param);
	if (id == self->hotkeys_[0])
		self->pause();
	else if (id == self->hotkeys_[1])
		self->resume();
	else if (id == self->hotkeys_[2])
		self->toggle_pause();
	else if (id == self->hotkeys_[3])
		self->force(true);
	else if (id == self->hotkeys_[4])
		self->force(false);
}

void SceneSwitcher::register_vendor()
{
	vendor_ = obs_websocket_register_vendor(vendor_name);
	if (!vendor_) {
		obs_log(LOG_INFO, "obs-websocket is not available, so there are no vendor requests");
		return;
	}

	for (const VendorRequest &request : vendor_requests)
		obs_websocket_vendor_register_request(vendor_, request.name, run_vendor_request,
						      const_cast<VendorRequest *>(&request));
	obs_websocket_vendor_register_request(vendor_, "GetConfig", get_config, nullptr);
}

void SceneSwitcher::emit_event(const char *name, obs_data_t *data)
{
	if (vendor_)
		obs_websocket_vendor_emit_event(vendor_, name, data);
}
