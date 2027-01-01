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

#pragma once

#include "gleem-http.hpp"
#include "irl-device.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

// A scene from the Overlay Editor, as the list has it.
struct OverlayInfo {
	std::string id;
	std::string name;
	bool published = false;

	bool operator==(const OverlayInfo &other) const
	{
		return id == other.id && name == other.name && published == other.published;
	}
};

// One published layout of an overlay: the page to load and its canvas.
struct OverlayPage {
	std::string url;
	uint32_t width = 0;
	uint32_t height = 0;
	// Never published, the page is there but empty.
	bool published = false;
};

enum class FetchResult {
	Ok,
	SignedOut,
	// The sign-in predates overlays:read, or is a rented machine's token.
	MissingScope,
	NotFound,
	// The overlay exists but is not published in the layout asked for.
	NoLayout,
	Failed,
};

// How one request for the device list went.
struct DevicePoll {
	FetchResult result = FetchResult::Failed;
	// What went wrong, for people.
	std::string error;
	// Only with an answer.
	std::vector<IrlDevice> devices;
	std::chrono::steady_clock::time_point at;
	// The sign-in it was made with.
	uint64_t sign_in = 0;
};

enum class AuthMode {
	// Not signed in.
	None,
	// A rented Gleem OBS machine hands OBS a token in GLEEM_API_TOKEN.
	Environment,
	// Signed in with the OAuth device flow.
	OAuth,
};

struct SignInState {
	enum class Phase { Idle, Starting, Waiting, Done, Failed };

	Phase phase = Phase::Idle;
	std::string user_code;
	std::string verification_uri;
	std::string verification_uri_complete;
	std::string error;
};

/**
 * The plugin's one connection to gleem.gg: who is signed in, their tokens,
 * and the IRL Sidekicks and overlays on the account. Every source shares it, so a scene
 * with several Sidekick sources polls the device list once.
 */
class GleemAccount {
public:
	static GleemAccount &instance();

	void load();
	void shutdown();

	std::string base_url() const;
	AuthMode mode() const;
	bool signed_in() const { return mode() != AuthMode::None; }
	std::string account_name() const;
	bool can_sign_in() const { return !client_id().empty(); }

	void start_sign_in();
	void cancel_sign_in();
	// The dialog closed: give an approval just made in the browser a last
	// chance to arrive, then give up the code.
	void finish_sign_in();
	SignInState sign_in_state() const;
	void sign_out();

	// The device list, fetched now. Blocks; call it off the render thread.
	bool refresh_devices(std::string &error);
	std::vector<IrlDevice> devices() const;
	std::optional<IrlDevice> device(const std::string &uuid) const;
	bool devices_loaded() const;

	// The SRT URL to pull a device's stream from. Blocks, until `cancel` is
	// set when given: a source that is going away must not hold up OBS.
	bool playback_url(const std::string &uuid, std::string &url, std::string &error,
			  const std::atomic<bool> *cancel = nullptr);

	// The creator's overlays. Asking for them fetches the list in the
	// background, at most every few seconds; the changed callback says when
	// it is there.
	void request_overlays();
	std::vector<OverlayInfo> overlays() const;
	FetchResult overlays_result() const;

	// Where to load one layout of an overlay from. Blocks, until `cancel`.
	FetchResult overlay_page(const std::string &id, const std::string &layout, OverlayPage &page,
				 std::string &error, const std::atomic<bool> *cancel = nullptr);

	// One layout taken apart into layers, as the JSON gleem.gg sends, and a
	// picture of it. Block, until `cancel`.
	FetchResult overlay_scene(const std::string &id, const std::string &layout, std::string &json,
				  std::string &error, const std::atomic<bool> *cancel);
	FetchResult overlay_picture(const std::string &id, const std::string &key, std::string &png, std::string &error,
				    const std::atomic<bool> *cancel);

	// Whether this sign-in may and should control the IRL Sidekicks. Turning
	// it on needs the irl:write scope: without it this returns false, and the
	// next sign-in or approval asks for it and turns the controls on.
	bool controls() const;
	bool set_controls(bool on);
	// A request that controls an IRL Sidekick: "/commands" or "/bitrate".
	// Blocks, until OBS quits.
	HttpResponse control_device(const std::string &uuid, const std::string &method, const std::string &action,
				    const std::string &body);

	// Whether the Overlay Editor on gleem.gg may set up this OBS. Turned on
	// like the controls, with the obs:control scope.
	bool setup() const;
	bool set_setup(bool on);
	// Whether the editor may also see what the sources show. Only with setup().
	bool pictures() const;
	void set_pictures(bool on);
	// Approved, but gleem.gg did not grant it.
	bool setup_refused() const;
	// A request below /api/v1/obs. Blocks, until `cancel`.
	HttpResponse setup_request(const std::string &method, const std::string &path, const std::string &body,
				   const std::atomic<bool> *cancel);

	// Goes up when someone signs in or out, so sources try again at once.
	uint64_t sign_in_count() const;

	// Sources register while they exist, so the list is only polled while
	// someone needs it. `closely` polls as often as gleem.gg allows, for
	// scene switching; give unwatch() the same.
	void watch(bool closely = false);
	void unwatch(bool closely = false);

	// The latest request for the device list; empty before the first one of
	// this sign-in. The callback gets every one, on the thread that made it.
	std::optional<DevicePoll> last_poll() const;
	void set_polled_callback(std::function<void(const DevicePoll &)> callback);

	// Called, from the polling thread, when the device or the overlay list
	// changed: devices added, renamed, gone on- or offline.
	void set_changed_callback(std::function<void()> callback);

private:
	GleemAccount() = default;

	std::string client_id() const;
	std::string auth_path() const;
	void load_tokens();
	void save_tokens();
	void clear_tokens();

	// The access token to send, refreshed first when it is about to expire.
	std::string access_token(bool force_refresh, const std::atomic<bool> *cancel);
	bool refresh_tokens_locked(const std::atomic<bool> *cancel);
	// `requested`: the scopes asked for, for an answer that names none.
	bool store_token_response(const std::string &body, const std::string &requested = std::string());
	void fetch_account_name();

	HttpResponse api_request(const std::string &method, const std::string &path, const std::string &body,
				 const std::atomic<bool> *cancel);
	HttpResponse api_get(const std::string &path, const std::atomic<bool> *cancel = nullptr);

	void refresh_overlays();
	FetchResult fetch_overlay(const std::string &id, const std::string &path, std::string &body, std::string &error,
				  const std::atomic<bool> *cancel);

	void sign_in_loop(uint64_t generation);
	void poll_loop();

	mutable std::mutex mutex_;
	std::string env_token_;
	std::string base_url_;
	std::string access_token_;
	std::string refresh_token_;
	int64_t expires_at_ = 0;
	std::string account_name_;
	// What the sign-in covers, separated by spaces. Empty for one from
	// before this was kept, until its next refresh.
	std::string scopes_;
	bool controls_ = false;
	// Ask for the controls' scope with the next sign-in.
	bool want_controls_ = false;
	// The same for setting up OBS from gleem.gg.
	bool setup_ = false;
	bool want_setup_ = false;
	bool setup_refused_ = false;
	bool pictures_ = false;
	std::mutex save_mutex_;

	// Serialises refreshes: the refresh token rotates on every use.
	std::timed_mutex refresh_mutex_;

	std::vector<IrlDevice> devices_;
	bool devices_loaded_ = false;

	std::vector<OverlayInfo> overlays_;
	FetchResult overlays_result_ = FetchResult::Ok;
	bool overlays_wanted_ = false;
	std::chrono::steady_clock::time_point overlays_fetched_at_;
	uint64_t sign_in_count_ = 0;
	// The sign-in whose token was refreshed for a missing scope.
	std::optional<uint64_t> scope_refreshed_for_;

	SignInState sign_in_;
	uint64_t sign_in_generation_ = 0;
	// Polls left once the dialog closed; negative while it is open.
	int sign_in_polls_left_ = -1;
	std::thread sign_in_thread_;

	std::thread poll_thread_;
	std::condition_variable wake_;
	// Ends this object's own requests when OBS quits.
	std::atomic<bool> stopping_{false};
	bool poll_now_ = false;
	int watchers_ = 0;
	int close_watchers_ = 0;
	std::optional<DevicePoll> last_poll_;
	std::function<void(const DevicePoll &)> polled_;
	std::function<void()> changed_;
};
