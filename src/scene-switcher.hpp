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

#pragma once

#include "gleem-account.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <obs.hpp>

#include <chrono>
#include <mutex>
#include <optional>
#include <string>

struct SwitchSettings {
	// Nothing switches until someone chose both scenes and turned this on.
	bool enabled = false;
	// Empty: the first IRL Sidekick on the account.
	std::string device_uuid;
	std::string online_scene;
	std::string offline_scene;
	// A round trip above this counts as unhealthy; zero: any is fine.
	int max_rtt_ms = 2000;
	// Seconds the stream has to be unhealthy before the offline scene.
	int threshold_s = 5;
	bool start_paused = false;

	bool scenes_chosen() const
	{
		return !online_scene.empty() && !offline_scene.empty() && online_scene != offline_scene;
	}
};

enum class StreamHealth {
	// No answer, or one that does not say. Never a reason to switch.
	Unknown,
	Healthy,
	Unhealthy,
};

struct SwitchStatus {
	SwitchSettings settings;
	// IRL Control is loaded too; two plugins must not fight over the scene.
	bool blocked = false;
	bool paused = false;
	// Came from IRL Control and nobody confirmed them yet.
	bool imported = false;
	StreamHealth health = StreamHealth::Unknown;
	// The IRL Sidekick it goes by; empty until there is an answer.
	std::string device_uuid;
	std::string device_name;
	double rtt_ms = 0;
	// gleem.gg calls the stream healthy, but the round trip is above the limit.
	bool rtt_too_high = false;
	double bitrate_bps = 0;
	int live_links = 0;
	// How long the stream has been unhealthy, and whether that already
	// led to the offline scene.
	int unhealthy_s = 0;
	// The same up to this moment, not just to the latest answer. For showing
	// only: an answer decides.
	double unhealthy_now_s = 0;
	bool marked_offline = false;
	// The scene it wanted to switch to but that does not exist.
	std::string missing_scene;
	std::string last_error;

	bool running() const { return settings.enabled && !paused && !blocked; }
};

/**
 * Switches between an online and an offline scene by the health of one IRL
 * Sidekick's stream: the offline scene once it has been unhealthy for a while,
 * the online scene as soon as it is healthy again. The state machine, hotkeys
 * and obs-websocket requests come from the obs-irl-control plugin.
 *
 * It decides on the UI thread, where scenes are switched, each time the
 * account's poll of the device list has an answer.
 */
class SceneSwitcher {
public:
	static SceneSwitcher &instance();

	// obs_module_load, obs_module_post_load, obs_module_unload.
	void load();
	void register_vendor();
	void unload();

	SwitchStatus status() const;
	SwitchSettings settings() const { return status().settings; }
	void apply(const SwitchSettings &settings);

	void pause() { set_paused(true); }
	void resume() { set_paused(false); }
	void toggle_pause() { set_paused(!status().paused); }
	// Switch by hand. Leaves the automatic switching as it is.
	void force(bool online);

private:
	SceneSwitcher() = default;

	void start();
	void stop();
	void on_poll(const DevicePoll &poll);
	void set_paused(bool paused);
	void forget_unhealthy_locked();
	void update_watch_locked();
	void import_irl_control();
	void save_if_changed();
	OBSDataAutoRelease to_data() const;
	void emit_event(const char *name, obs_data_t *data);

	static void frontend_event(enum obs_frontend_event event, void *param);
	static void frontend_save(obs_data_t *, bool saving, void *param);
	static void hotkey_pressed(void *param, obs_hotkey_id id, obs_hotkey_t *, bool pressed);

	static constexpr int hotkey_count = 5;
	obs_hotkey_id hotkeys_[hotkey_count] = {};
	void *vendor_ = nullptr;
	// What the settings file holds, or would if it were written.
	std::string saved_;

	mutable std::mutex mutex_;
	SwitchStatus status_;
	bool started_ = false;
	enum class Watch { None, Normal, Closely } watch_ = Watch::None;

	// Time between two answers that both said unhealthy, added up.
	// The device that stands in while none is chosen.
	std::string followed_;
	std::chrono::steady_clock::duration unhealthy_for_{};
	std::optional<std::chrono::steady_clock::time_point> unhealthy_at_;
	// Requests failed since then, so nobody knows what happened meanwhile.
	bool gap_ = false;
	uint64_t sign_in_ = 0;
};
