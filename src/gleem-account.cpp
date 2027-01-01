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

#include <obs-module.h>
#include <obs.hpp>
#include <plugin-support.h>
#include <util/platform.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <sstream>

#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace {

constexpr const char *scope = "irl:read overlays:read";
// What a gleem.gg without overlays:read still knows.
constexpr const char *fallback_scope = "irl:read";
// Only asked for once someone turns the controls on.
constexpr const char *controls_scope = "irl:write";
// Only asked for once someone lets the Overlay Editor set up this OBS.
constexpr const char *setup_scope = "obs:control";
constexpr const char *device_grant = "urn:ietf:params:oauth:grant-type:device_code";
constexpr auto poll_interval = std::chrono::seconds(5);
// The fastest gleem.gg asks to be polled.
constexpr auto close_poll_interval = std::chrono::seconds(2);
// Refresh this long before the access token runs out.
constexpr int64_t refresh_margin = 60;
// Opening the properties asks for the overlays; do not fetch them each time.
constexpr auto overlays_max_age = std::chrono::seconds(10);

bool has_scope(const std::string &scopes, const std::string &scope)
{
	return (" " + scopes + " ").find(" " + scope + " ") != std::string::npos;
}

// `scopes` with those of `more` that it lacks, and without `except`.
std::string merge_scopes(const std::string &scopes, const std::string &more, const std::string &except = "")
{
	std::string merged;
	std::istringstream all(scopes + " " + more);
	for (std::string one; all >> one;)
		if (one != except && !has_scope(merged, one))
			merged += (merged.empty() ? "" : " ") + one;
	return merged;
}

std::string env(const char *name)
{
	const char *value = getenv(name);
	return value ? std::string(value) : std::string();
}

std::string trim_trailing_slash(std::string url)
{
	while (!url.empty() && url.back() == '/')
		url.pop_back();
	return url;
}

int64_t now_seconds()
{
	return static_cast<int64_t>(time(nullptr));
}

// obs_data from a JSON body; nullptr when the body is not a JSON object.
OBSDataAutoRelease parse(const std::string &body)
{
	if (body.empty() || body.front() != '{')
		return nullptr;
	return obs_data_create_from_json(body.c_str());
}

std::string oauth_error(const HttpResponse &response)
{
	OBSDataAutoRelease data = parse(response.body);
	if (!data)
		return {};
	return obs_data_get_string(data, "error");
}

// The Developer API's error message, or a fallback naming the status.
std::string api_error(const HttpResponse &response)
{
	if (response.transport_failed())
		return response.error;

	OBSDataAutoRelease data = parse(response.body);
	if (data) {
		OBSDataAutoRelease error = obs_data_get_obj(data, "error");
		if (error) {
			const char *message = obs_data_get_string(error, "message");
			if (message && *message)
				return message;
		}
	}
	return "HTTP " + std::to_string(response.status);
}

// The Developer API's error code, such as insufficient_scope.
std::string api_error_code(const HttpResponse &response)
{
	OBSDataAutoRelease data = parse(response.body);
	OBSDataAutoRelease error = data ? obs_data_get_obj(data, "error") : nullptr;
	return error ? obs_data_get_string(error, "code") : "";
}

FetchResult fetch_result(const HttpResponse &response)
{
	// An answer that broke off still has its status.
	if (response.transport_failed())
		return FetchResult::Failed;
	if (response.status == 200)
		return FetchResult::Ok;
	if (response.status == 401)
		return FetchResult::SignedOut;
	if (response.status == 403 && api_error_code(response) == "insufficient_scope")
		return FetchResult::MissingScope;
	if (response.status == 404)
		return FetchResult::NotFound;
	return FetchResult::Failed;
}

} // namespace

GleemAccount &GleemAccount::instance()
{
	static GleemAccount account;
	return account;
}

void GleemAccount::load()
{
	{
		std::lock_guard lock(mutex_);
		env_token_ = env("GLEEM_API_TOKEN");
		const std::string env_url = env("GLEEM_API_URL");
		base_url_ = trim_trailing_slash(env_url.empty() ? GLEEM_DEFAULT_API_URL : env_url);
		stopping_ = false;
	}

	if (env_token_.empty())
		load_tokens();
	else
		obs_log(LOG_INFO, "Using the Gleem API token this machine provides");

	poll_thread_ = std::thread(&GleemAccount::poll_loop, this);
}

void GleemAccount::shutdown()
{
	cancel_sign_in();
	{
		std::lock_guard lock(mutex_);
		stopping_ = true;
	}
	wake_.notify_all();
	if (poll_thread_.joinable())
		poll_thread_.join();
	if (sign_in_thread_.joinable())
		sign_in_thread_.join();
}

std::string GleemAccount::base_url() const
{
	std::lock_guard lock(mutex_);
	return base_url_;
}

AuthMode GleemAccount::mode() const
{
	std::lock_guard lock(mutex_);
	if (!env_token_.empty())
		return AuthMode::Environment;
	if (!refresh_token_.empty())
		return AuthMode::OAuth;
	return AuthMode::None;
}

std::string GleemAccount::account_name() const
{
	std::lock_guard lock(mutex_);
	return account_name_;
}

std::string GleemAccount::client_id() const
{
	const std::string from_env = env("GLEEM_OAUTH_CLIENT_ID");
	return from_env.empty() ? std::string(GLEEM_OAUTH_CLIENT_ID) : from_env;
}

std::string GleemAccount::auth_path() const
{
	char *path = obs_module_config_path("auth.json");
	std::string result = path ? path : "";
	bfree(path);
	return result;
}

void GleemAccount::load_tokens()
{
	const std::string path = auth_path();
	OBSDataAutoRelease data = obs_data_create_from_json_file_safe(path.c_str(), "bak");
	if (!data)
		return;

	std::lock_guard lock(mutex_);
	// Tokens belong to the gleem.gg they came from; a build pointed at
	// another one starts signed out.
	if (base_url_ != obs_data_get_string(data, "base_url"))
		return;

	access_token_ = obs_data_get_string(data, "access_token");
	refresh_token_ = obs_data_get_string(data, "refresh_token");
	expires_at_ = obs_data_get_int(data, "expires_at");
	account_name_ = obs_data_get_string(data, "account_name");
	scopes_ = obs_data_get_string(data, "scope");
	controls_ = obs_data_get_bool(data, "controls");
	setup_ = obs_data_get_bool(data, "setup");
	pictures_ = obs_data_get_bool(data, "pictures");
}

void GleemAccount::save_tokens()
{
	std::lock_guard save_lock(save_mutex_);
	OBSDataAutoRelease data = obs_data_create();
	{
		std::lock_guard lock(mutex_);
		obs_data_set_string(data, "base_url", base_url_.c_str());
		obs_data_set_string(data, "access_token", access_token_.c_str());
		obs_data_set_string(data, "refresh_token", refresh_token_.c_str());
		obs_data_set_int(data, "expires_at", expires_at_);
		obs_data_set_string(data, "account_name", account_name_.c_str());
		obs_data_set_string(data, "scope", scopes_.c_str());
		obs_data_set_bool(data, "controls", controls_);
		obs_data_set_bool(data, "setup", setup_);
		obs_data_set_bool(data, "pictures", pictures_);
	}

	char *dir = obs_module_config_path("");
	if (dir) {
		os_mkdirs(dir);
		bfree(dir);
	}

	const std::string path = auth_path();
	if (!obs_data_save_json_safe(data, path.c_str(), "tmp", "bak")) {
		obs_log(LOG_WARNING, "Could not save the Gleem sign-in to %s", path.c_str());
		return;
	}
#ifndef _WIN32
	chmod(path.c_str(), 0600);
	chmod((path + ".bak").c_str(), 0600);
#endif
}

void GleemAccount::clear_tokens()
{
	{
		std::lock_guard lock(mutex_);
		access_token_.clear();
		refresh_token_.clear();
		expires_at_ = 0;
		account_name_.clear();
		scopes_.clear();
		controls_ = false;
		want_controls_ = false;
		setup_ = false;
		want_setup_ = false;
		setup_refused_ = false;
		pictures_ = false;
		devices_.clear();
		devices_loaded_ = false;
		last_poll_.reset();
		overlays_.clear();
		overlays_result_ = FetchResult::Ok;
		overlays_fetched_at_ = {};
		sign_in_count_++;
	}

	const std::string path = auth_path();
	os_unlink(path.c_str());
	os_unlink((path + ".bak").c_str());
}

bool GleemAccount::store_token_response(const std::string &body, const std::string &requested)
{
	OBSDataAutoRelease data = parse(body);
	if (!data)
		return false;

	const std::string access = obs_data_get_string(data, "access_token");
	const std::string refresh = obs_data_get_string(data, "refresh_token");
	if (access.empty() || refresh.empty())
		return false;

	int64_t expires_in = obs_data_get_int(data, "expires_in");
	if (expires_in <= 0)
		expires_in = 3600;

	std::string scopes = obs_data_get_string(data, "scope");
	if (scopes.empty())
		scopes = requested;

	std::lock_guard lock(mutex_);
	// A refresh that names no scopes did not change them.
	if (!scopes.empty())
		scopes_ = scopes;
	access_token_ = access;
	refresh_token_ = refresh;
	expires_at_ = now_seconds() + expires_in;
	return true;
}

std::string GleemAccount::access_token(bool force_refresh, const std::atomic<bool> *cancel)
{
	{
		std::lock_guard lock(mutex_);
		if (!env_token_.empty())
			return env_token_;
		if (refresh_token_.empty())
			return {};
	}

	// Someone else may be refreshing; do not outwait a cancel.
	std::unique_lock refresh_lock(refresh_mutex_, std::defer_lock);
	while (!refresh_lock.try_lock_for(std::chrono::milliseconds(100)))
		if (cancel && *cancel)
			return {};
	{
		std::lock_guard lock(mutex_);
		if (refresh_token_.empty())
			return {};
		if (!force_refresh && expires_at_ - refresh_margin > now_seconds())
			return access_token_;
	}

	if (!refresh_tokens_locked(cancel))
		return {};

	std::lock_guard lock(mutex_);
	return access_token_;
}

bool GleemAccount::refresh_tokens_locked(const std::atomic<bool> *cancel)
{
	std::string base;
	std::string refresh;
	{
		std::lock_guard lock(mutex_);
		base = base_url_;
		refresh = refresh_token_;
	}

	const HttpResponse response = http_request(
		"POST", base + "/oauth/token",
		{"Accept: application/json", "Content-Type: application/x-www-form-urlencoded"},
		form_encode({{"grant_type", "refresh_token"}, {"refresh_token", refresh}, {"client_id", client_id()}}),
		10000, cancel, CancelWhen::BeforeSent);

	if (response.status == 200 && store_token_response(response.body)) {
		save_tokens();
		return true;
	}

	const std::string error = oauth_error(response);
	if (error == "invalid_grant" || error == "invalid_client") {
		// Revoked, expired after six months unused, or the app is gone.
		obs_log(LOG_WARNING, "The Gleem sign-in is no longer valid (%s); signed out", error.c_str());
		clear_tokens();
	} else {
		obs_log(LOG_WARNING, "Could not refresh the Gleem sign-in: %s",
			response.transport_failed() ? response.error.c_str() : error.c_str());
	}
	return false;
}

HttpResponse GleemAccount::api_get(const std::string &path, const std::atomic<bool> *cancel)
{
	return api_request("GET", path, "", cancel);
}

// A refused request did nothing yet, so sending it again with a fresh token is
// fine for commands too.
HttpResponse GleemAccount::api_request(const std::string &method, const std::string &path, const std::string &body,
				       const std::atomic<bool> *cancel)
{
	std::string token = access_token(false, cancel);
	if (token.empty()) {
		HttpResponse response;
		response.status = 401;
		return response;
	}

	const std::string url = base_url() + path;
	auto send = [&] {
		std::vector<std::string> headers{"Accept: application/json", "Authorization: Bearer " + token};
		if (!body.empty())
			headers.push_back("Content-Type: application/json");
		return http_request(method, url, headers, body, 10000, cancel);
	};
	HttpResponse response = send();
	if (mode() != AuthMode::OAuth)
		return response;

	// The token may have been revoked or rotated elsewhere: one fresh try.
	bool refresh = response.status == 401;
	if (response.status == 403 && api_error_code(response) == "insufficient_scope") {
		// The creator may have approved more in another OBS, which this
		// sign-in gets with its next token. Look once per sign-in.
		std::lock_guard lock(mutex_);
		refresh = scope_refreshed_for_ != sign_in_count_;
		scope_refreshed_for_ = sign_in_count_;
	}
	if (refresh) {
		token = access_token(true, cancel);
		if (!token.empty())
			response = send();
	}
	return response;
}

void GleemAccount::fetch_account_name()
{
	const HttpResponse response = api_get("/api/v1/me", &stopping_);
	OBSDataAutoRelease data = response.status == 200 ? parse(response.body) : nullptr;
	if (!data)
		return;

	OBSDataAutoRelease creator = obs_data_get_obj(data, "creator");
	if (!creator)
		return;

	std::lock_guard lock(mutex_);
	account_name_ = obs_data_get_string(creator, "display_name");
}

void GleemAccount::start_sign_in()
{
	cancel_sign_in();
	if (sign_in_thread_.joinable())
		sign_in_thread_.join();

	uint64_t generation;
	{
		std::lock_guard lock(mutex_);
		generation = ++sign_in_generation_;
		sign_in_ = SignInState();
		sign_in_.phase = SignInState::Phase::Starting;
		sign_in_polls_left_ = -1;
	}
	sign_in_thread_ = std::thread(&GleemAccount::sign_in_loop, this, generation);
}

void GleemAccount::cancel_sign_in()
{
	{
		std::lock_guard lock(mutex_);
		sign_in_generation_++;
		if (sign_in_.phase == SignInState::Phase::Starting || sign_in_.phase == SignInState::Phase::Waiting)
			sign_in_.phase = SignInState::Phase::Idle;
	}
	wake_.notify_all();
}

void GleemAccount::finish_sign_in()
{
	{
		std::lock_guard lock(mutex_);
		want_controls_ = false;
		want_setup_ = false;
		if (sign_in_.phase == SignInState::Phase::Waiting) {
			// Two, as the first may be told to slow down.
			sign_in_polls_left_ = 2;
			return;
		}
	}
	cancel_sign_in();
}

SignInState GleemAccount::sign_in_state() const
{
	std::lock_guard lock(mutex_);
	return sign_in_;
}

void GleemAccount::sign_in_loop(uint64_t generation)
{
	const std::string base = base_url();
	const std::string client = client_id();

	auto fail = [&](const std::string &message) {
		std::lock_guard lock(mutex_);
		if (sign_in_generation_ != generation)
			return;
		sign_in_.phase = SignInState::Phase::Failed;
		sign_in_.error = message;
	};

	auto request_code = [&](const char *scopes) {
		return http_request("POST", base + "/oauth/device_authorization",
				    {"Accept: application/json", "Content-Type: application/x-www-form-urlencoded"},
				    form_encode({{"client_id", client}, {"scope", scopes}}), 10000, &stopping_);
	};
	// Approving again keeps what was approved before.
	bool want_controls;
	bool want_setup;
	std::string scopes;
	{
		std::lock_guard lock(mutex_);
		want_controls = want_controls_;
		want_setup = want_setup_;
		scopes = merge_scopes(scope, scopes_ + " " + (want_controls ? controls_scope : "") + " " +
						     (want_setup ? setup_scope : ""));
	}
	HttpResponse start = request_code(scopes.c_str());
	// A gleem.gg that does not know one of them yet refuses them all.
	const std::string without_setup = merge_scopes(scopes, "", setup_scope);
	for (const std::string &fewer :
	     {without_setup, merge_scopes(without_setup, "", "overlays:read"), std::string(fallback_scope)}) {
		if (start.status != 400 || oauth_error(start) != "invalid_scope" || fewer == scopes)
			continue;
		scopes = fewer;
		start = request_code(scopes.c_str());
	}
	OBSDataAutoRelease started = start.status == 200 ? parse(start.body) : nullptr;
	if (!started) {
		obs_log(LOG_WARNING, "Gleem sign-in could not start: %s",
			start.transport_failed() ? start.error.c_str() : start.body.c_str());
		fail(start.transport_failed() ? start.error : obs_module_text("Gleem.SignIn.StartFailed"));
		return;
	}

	const std::string device_code = obs_data_get_string(started, "device_code");
	int64_t interval = obs_data_get_int(started, "interval");
	if (interval < 1)
		interval = 5;
	int64_t expires_in = obs_data_get_int(started, "expires_in");
	if (expires_in < 1)
		expires_in = 600;
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(expires_in);

	{
		std::lock_guard lock(mutex_);
		if (sign_in_generation_ != generation)
			return;
		sign_in_.phase = SignInState::Phase::Waiting;
		sign_in_.user_code = obs_data_get_string(started, "user_code");
		sign_in_.verification_uri = obs_data_get_string(started, "verification_uri");
		sign_in_.verification_uri_complete = obs_data_get_string(started, "verification_uri_complete");
	}

	while (true) {
		{
			std::unique_lock lock(mutex_);
			wake_.wait_for(lock, std::chrono::seconds(interval),
				       [&] { return stopping_ || sign_in_generation_ != generation; });
			if (stopping_ || sign_in_generation_ != generation)
				return;
			if (sign_in_polls_left_ == 0) {
				sign_in_.phase = SignInState::Phase::Idle;
				return;
			}
			if (sign_in_polls_left_ > 0)
				sign_in_polls_left_--;
		}

		if (std::chrono::steady_clock::now() > deadline) {
			fail(obs_module_text("Gleem.SignIn.Expired"));
			return;
		}

		const HttpResponse poll = http_request(
			"POST", base + "/oauth/token",
			{"Accept: application/json", "Content-Type: application/x-www-form-urlencoded"},
			form_encode(
				{{"grant_type", device_grant}, {"device_code", device_code}, {"client_id", client}}),
			10000, &stopping_, CancelWhen::BeforeSent);

		if (poll.transport_failed())
			continue;

		if (poll.status == 200) {
			{
				// Approving again happens next to a sign-in in use: a
				// refresh of the old one must not end up on top.
				std::lock_guard refresh_lock(refresh_mutex_);
				if (!store_token_response(poll.body, scopes)) {
					fail(obs_module_text("Gleem.SignIn.StartFailed"));
					return;
				}
				if (want_controls) {
					std::lock_guard lock(mutex_);
					controls_ = true;
					want_controls_ = false;
				}
				if (want_setup) {
					std::lock_guard lock(mutex_);
					setup_ = has_scope(scopes_, setup_scope);
					setup_refused_ = !setup_;
					want_setup_ = false;
				}
				save_tokens();
			}
			fetch_account_name();
			save_tokens();
			std::function<void()> changed;
			{
				std::lock_guard lock(mutex_);
				if (sign_in_generation_ == generation)
					sign_in_.phase = SignInState::Phase::Done;
				changed = changed_;
				poll_now_ = true;
				overlays_fetched_at_ = {};
				overlays_result_ = FetchResult::Ok;
				last_poll_.reset();
				sign_in_count_++;
			}
			obs_log(LOG_INFO, "Signed in to Gleem as %s", account_name().c_str());
			wake_.notify_all();
			if (changed)
				changed();
			return;
		}

		const std::string error = oauth_error(poll);
		if (error == "authorization_pending")
			continue;
		if (error == "slow_down") {
			interval += 5;
			continue;
		}
		if (error == "access_denied") {
			fail(obs_module_text("Gleem.SignIn.Denied"));
			return;
		}
		if (error == "expired_token") {
			fail(obs_module_text("Gleem.SignIn.Expired"));
			return;
		}

		obs_log(LOG_WARNING, "Gleem sign-in failed: HTTP %ld %s", poll.status, error.c_str());
		fail(obs_module_text("Gleem.SignIn.StartFailed"));
		return;
	}
}

void GleemAccount::sign_out()
{
	cancel_sign_in();

	std::string refresh;
	std::string base;
	{
		std::lock_guard lock(mutex_);
		if (!env_token_.empty())
			return;
		refresh = refresh_token_;
		base = base_url_;
	}

	if (!refresh.empty()) {
		// Revoking the refresh token ends the whole session on gleem.gg.
		http_request("POST", base + "/oauth/revoke", {"Content-Type: application/x-www-form-urlencoded"},
			     form_encode({{"token", refresh}, {"client_id", client_id()}}), 5000);
	}

	clear_tokens();
	{
		std::lock_guard lock(mutex_);
		sign_in_ = SignInState();
	}
	obs_log(LOG_INFO, "Signed out of Gleem");
}

bool GleemAccount::refresh_devices(std::string &error)
{
	if (!signed_in()) {
		error = obs_module_text("Gleem.Status.SignedOut");
		return false;
	}

	DevicePoll poll;
	poll.sign_in = sign_in_count();
	const HttpResponse response = api_get("/api/v1/irl/devices", &stopping_);
	poll.at = std::chrono::steady_clock::now();
	poll.result = fetch_result(response);
	if (poll.result != FetchResult::Ok) {
		poll.error = api_error(response);
		// See refresh_overlays().
		if (poll.result == FetchResult::SignedOut && signed_in())
			poll.result = FetchResult::Failed;
	} else if (!parse_irl_devices(response.body, poll.devices)) {
		poll.result = FetchResult::Failed;
		poll.error = "Unexpected answer from gleem.gg";
	}

	std::function<void(const DevicePoll &)> polled;
	{
		std::lock_guard lock(mutex_);
		// Someone signed in or out meanwhile: this answers the old sign-in.
		if (poll.sign_in != sign_in_count_)
			return true;
		last_poll_ = poll;
		polled = polled_;
	}
	if (polled)
		polled(poll);
	if (poll.result != FetchResult::Ok) {
		error = poll.error;
		return false;
	}
	std::vector<IrlDevice> devices = std::move(poll.devices);

	std::function<void()> changed;
	{
		std::lock_guard lock(mutex_);
		const bool same = devices_loaded_ && devices_.size() == devices.size() &&
				  std::equal(devices_.begin(), devices_.end(), devices.begin(),
					     [](const IrlDevice &a, const IrlDevice &b) {
						     return a.uuid == b.uuid && a.name == b.name &&
							    a.online == b.online;
					     });
		devices_ = std::move(devices);
		devices_loaded_ = true;
		if (!same)
			changed = changed_;
	}
	if (changed)
		changed();
	return true;
}

void GleemAccount::set_changed_callback(std::function<void()> callback)
{
	std::lock_guard lock(mutex_);
	changed_ = std::move(callback);
}

std::vector<IrlDevice> GleemAccount::devices() const
{
	std::lock_guard lock(mutex_);
	return devices_;
}

std::optional<IrlDevice> GleemAccount::device(const std::string &uuid) const
{
	std::lock_guard lock(mutex_);
	for (const IrlDevice &device : devices_)
		if (device.uuid == uuid)
			return device;
	return std::nullopt;
}

bool GleemAccount::devices_loaded() const
{
	std::lock_guard lock(mutex_);
	return devices_loaded_;
}

bool GleemAccount::playback_url(const std::string &uuid, std::string &url, std::string &error,
				const std::atomic<bool> *cancel)
{
	// The uuid comes from a scene collection file; keep it to a uuid's
	// characters before it goes into a path.
	if (uuid.empty() || uuid.find_first_not_of("0123456789abcdefABCDEF-") != std::string::npos) {
		error = obs_module_text("Gleem.Status.NotFound");
		return false;
	}

	const HttpResponse response = api_get("/api/v1/irl/devices/" + uuid + "/playback", cancel);
	OBSDataAutoRelease data = response.status == 200 ? parse(response.body) : nullptr;
	if (!data) {
		error = api_error(response);
		return false;
	}

	url = obs_data_get_string(data, "url");
	if (url.rfind("srt://", 0) != 0) {
		error = "Unexpected answer from gleem.gg";
		return false;
	}
	return true;
}

void GleemAccount::request_overlays()
{
	{
		std::lock_guard lock(mutex_);
		const auto now = std::chrono::steady_clock::now();
		if (overlays_wanted_ || (overlays_fetched_at_.time_since_epoch().count() != 0 &&
					 now - overlays_fetched_at_ < overlays_max_age))
			return;
		overlays_wanted_ = true;
		poll_now_ = true;
	}
	wake_.notify_all();
}

std::vector<OverlayInfo> GleemAccount::overlays() const
{
	std::lock_guard lock(mutex_);
	return overlays_;
}

FetchResult GleemAccount::overlays_result() const
{
	std::lock_guard lock(mutex_);
	return overlays_result_;
}

uint64_t GleemAccount::sign_in_count() const
{
	std::lock_guard lock(mutex_);
	return sign_in_count_;
}

void GleemAccount::refresh_overlays()
{
	const uint64_t sign_in = sign_in_count();
	const HttpResponse response = api_get("/api/v1/overlays", &stopping_);
	FetchResult result = fetch_result(response);
	// A refresh that failed for now also ends in a 401; only a sign-in that
	// is gone counts as signed out.
	if (result == FetchResult::SignedOut && signed_in())
		result = FetchResult::Failed;

	std::vector<OverlayInfo> overlays;
	if (result == FetchResult::Ok) {
		OBSDataAutoRelease data = parse(response.body);
		OBSDataArrayAutoRelease list = data ? obs_data_get_array(data, "data") : nullptr;
		if (!list)
			result = FetchResult::Failed;
		for (size_t i = 0; list && i < obs_data_array_count(list); i++) {
			OBSDataAutoRelease item = obs_data_array_item(list, i);
			OverlayInfo overlay{obs_data_get_string(item, "id"), obs_data_get_string(item, "name"),
					    *obs_data_get_string(item, "published_at") != 0};
			if (!overlay.id.empty())
				overlays.push_back(std::move(overlay));
		}
	}
	if (result == FetchResult::Failed)
		obs_log(LOG_WARNING, "Could not load the overlays: %s", api_error(response).c_str());

	std::function<void()> changed;
	{
		std::lock_guard lock(mutex_);
		// Someone signed in or out meanwhile: this answers the old sign-in.
		if (sign_in != sign_in_count_)
			return;
		// A passing failure keeps the list there was.
		if (result == FetchResult::Failed)
			overlays = overlays_;
		if (result != overlays_result_ || overlays != overlays_)
			changed = changed_;
		overlays_ = std::move(overlays);
		overlays_result_ = result;
		overlays_fetched_at_ = std::chrono::steady_clock::now();
	}
	if (changed)
		changed();
}

FetchResult GleemAccount::overlay_page(const std::string &id, const std::string &layout, OverlayPage &page,
				       std::string &error, const std::atomic<bool> *cancel)
{
	// The id comes from a scene collection file; keep it to a ulid's
	// characters before it goes into a path.
	if (id.empty() ||
	    id.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") != std::string::npos)
		return FetchResult::NotFound;
	if (!signed_in())
		return FetchResult::SignedOut;

	const HttpResponse response = api_get("/api/v1/overlays/" + id, cancel);
	const FetchResult result = fetch_result(response);
	if (result != FetchResult::Ok) {
		error = api_error(response);
		// A refresh that failed for now also ends in a 401; only a
		// sign-in that is gone counts as signed out.
		return result == FetchResult::SignedOut && signed_in() ? FetchResult::Failed : result;
	}

	OBSDataAutoRelease data = parse(response.body);
	OBSDataAutoRelease layouts = data ? obs_data_get_obj(data, "layouts") : nullptr;
	if (!layouts) {
		error = "Unexpected answer from gleem.gg";
		return FetchResult::Failed;
	}
	OBSDataAutoRelease found = obs_data_get_obj(layouts, layout.c_str());
	if (!found)
		return FetchResult::NoLayout;

	page.url = obs_data_get_string(found, "url");
	page.published = *obs_data_get_string(data, "published_at") != 0;
	page.width = static_cast<uint32_t>(obs_data_get_int(found, "width"));
	page.height = static_cast<uint32_t>(obs_data_get_int(found, "height"));
	if ((page.url.rfind("https://", 0) != 0 && page.url.rfind("http://", 0) != 0) || !page.width || !page.height) {
		error = "Unexpected answer from gleem.gg";
		return FetchResult::Failed;
	}
	return FetchResult::Ok;
}

FetchResult GleemAccount::fetch_overlay(const std::string &id, const std::string &path, std::string &body,
					std::string &error, const std::atomic<bool> *cancel)
{
	// As in overlay_page: the id comes from a scene collection file.
	if (id.empty() ||
	    id.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") != std::string::npos)
		return FetchResult::NotFound;
	if (!signed_in())
		return FetchResult::SignedOut;

	HttpResponse response = api_get("/api/v1/overlays/" + id + path, cancel);
	const FetchResult result = fetch_result(response);
	if (result != FetchResult::Ok) {
		error = api_error(response);
		return result == FetchResult::SignedOut && signed_in() ? FetchResult::Failed : result;
	}
	body = std::move(response.body);
	return result;
}

FetchResult GleemAccount::overlay_scene(const std::string &id, const std::string &layout, std::string &json,
					std::string &error, const std::atomic<bool> *cancel)
{
	return fetch_overlay(id, layout == "vertical" ? "/scene/vertical" : "/scene/landscape", json, error, cancel);
}

FetchResult GleemAccount::overlay_picture(const std::string &id, const std::string &key, std::string &png,
					  std::string &error, const std::atomic<bool> *cancel)
{
	return fetch_overlay(id, "/pictures/" + key, png, error, cancel);
}

std::optional<DevicePoll> GleemAccount::last_poll() const
{
	std::lock_guard lock(mutex_);
	return last_poll_;
}

void GleemAccount::set_polled_callback(std::function<void(const DevicePoll &)> callback)
{
	std::lock_guard lock(mutex_);
	polled_ = std::move(callback);
}

bool GleemAccount::controls() const
{
	std::lock_guard lock(mutex_);
	// Never with a rented machine's token.
	return env_token_.empty() && controls_ && has_scope(scopes_, controls_scope);
}

bool GleemAccount::set_controls(bool on)
{
	{
		std::lock_guard lock(mutex_);
		if (!env_token_.empty() || refresh_token_.empty())
			return false;
		if (on && !has_scope(scopes_, controls_scope)) {
			want_controls_ = true;
			return false;
		}
		controls_ = on;
	}
	save_tokens();
	return true;
}

HttpResponse GleemAccount::control_device(const std::string &uuid, const std::string &method, const std::string &action,
					  const std::string &body)
{
	HttpResponse response = api_request(method, "/api/v1/irl/devices/" + uuid + action, body, &stopping_);
	if (fetch_result(response) == FetchResult::MissingScope) {
		// Taken back on gleem.gg: turning the controls on asks again.
		{
			std::lock_guard lock(mutex_);
			scopes_ = merge_scopes(scopes_, "", controls_scope);
			controls_ = false;
		}
		save_tokens();
	}
	return response;
}

bool GleemAccount::setup() const
{
	std::lock_guard lock(mutex_);
	return env_token_.empty() && setup_ && has_scope(scopes_, setup_scope);
}

bool GleemAccount::setup_refused() const
{
	std::lock_guard lock(mutex_);
	return setup_refused_;
}

bool GleemAccount::set_setup(bool on)
{
	{
		std::lock_guard lock(mutex_);
		if (!env_token_.empty())
			return false;
		setup_refused_ = false;
		if (on && (refresh_token_.empty() || !has_scope(scopes_, setup_scope))) {
			want_setup_ = true;
			return false;
		}
		setup_ = on;
	}
	save_tokens();
	return true;
}

bool GleemAccount::pictures() const
{
	std::lock_guard lock(mutex_);
	return env_token_.empty() && setup_ && pictures_ && has_scope(scopes_, setup_scope);
}

void GleemAccount::set_pictures(bool on)
{
	{
		std::lock_guard lock(mutex_);
		pictures_ = on;
	}
	save_tokens();
}

HttpResponse GleemAccount::setup_request(const std::string &method, const std::string &path, const std::string &body,
					 const std::atomic<bool> *cancel)
{
	HttpResponse response = api_request(method, "/api/v1/obs" + path, body, cancel);
	if (fetch_result(response) == FetchResult::MissingScope) {
		// Taken back on gleem.gg: turning it on asks again.
		{
			std::lock_guard lock(mutex_);
			scopes_ = merge_scopes(scopes_, "", setup_scope);
			setup_ = false;
		}
		save_tokens();
	}
	return response;
}

void GleemAccount::watch(bool closely)
{
	{
		std::lock_guard lock(mutex_);
		watchers_++;
		close_watchers_ += closely;
		poll_now_ = true;
	}
	wake_.notify_all();
}

void GleemAccount::unwatch(bool closely)
{
	std::lock_guard lock(mutex_);
	watchers_--;
	close_watchers_ -= closely;
}

void GleemAccount::poll_loop()
{
	std::string last_error;

	while (true) {
		bool wanted;
		bool overlays_wanted;
		{
			std::unique_lock lock(mutex_);
			if (stopping_)
				return;
			poll_now_ = false;
			const bool has_token = !env_token_.empty() || !refresh_token_.empty();
			wanted = watchers_ > 0 && has_token;
			overlays_wanted = overlays_wanted_ && has_token;
			overlays_wanted_ = false;
		}

		if (wanted) {
			std::string error;
			if (refresh_devices(error)) {
				last_error.clear();
			} else if (error != last_error) {
				obs_log(LOG_WARNING, "Could not load the IRL Sidekicks: %s", error.c_str());
				last_error = error;
			}
		}

		if (overlays_wanted)
			refresh_overlays();

		std::unique_lock lock(mutex_);
		wake_.wait_for(lock, close_watchers_ > 0 ? close_poll_interval : poll_interval,
			       [&] { return stopping_ || poll_now_; });
	}
}
