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

#include "overlay-source.hpp"
#include "gleem-account.hpp"
#include "sign-in-dialog.hpp"
#include "source-common.hpp"

#include <obs-module.h>
#include <obs.hpp>
#include <graphics/vec4.h>
#include <plugin-support.h>
#include <util/platform.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

/*
 * "Gleem Overlay": a Browser Source that knows the creator's overlays. The
 * page is drawn by OBS's own Browser Source as a private child; this source
 * picks the overlay and asks gleem.gg for its address. The address is a
 * secret and never reaches the saved scene collection: settings hold the
 * overlay's id and name only. Publishing needs nothing from here, the page
 * updates itself.
 */

namespace {

using Clock = std::chrono::steady_clock;

constexpr const char *source_id = "gleem_overlay";
constexpr const char *browser_id = "browser_source";

// How often a shown overlay's address is checked: the creator may have made
// a new one or changed the canvas.
constexpr auto check_interval = std::chrono::seconds(60);
constexpr auto retry_after_error = std::chrono::seconds(10);
constexpr auto tick = std::chrono::seconds(1);
// How long a page may show nothing before the status stops saying it loads.
constexpr auto load_patience = std::chrono::seconds(20);
constexpr uint32_t probe_width = 320;
constexpr uint32_t probe_height = 180;

enum class Status {
	NoOverlay,
	SignedOut,
	MissingScope,
	Loading,
	NotFound,
	NoLayout,
	NoBrowser,
	LoadingPage,
	Empty,
	Unpublished,
	Shown,
	Error
};

const char *status_key(Status status)
{
	switch (status) {
	case Status::NoOverlay:
		return "Gleem.Overlay.Status.NoOverlay";
	case Status::SignedOut:
		return "Gleem.Overlay.Status.SignedOut";
	case Status::MissingScope:
		return GleemAccount::instance().mode() == AuthMode::Environment ? "Gleem.Overlay.Status.RentalScope"
										: "Gleem.Overlay.Status.MissingScope";
	case Status::Loading:
		return "Gleem.Status.Loading";
	case Status::NotFound:
		return "Gleem.Status.NotFound";
	case Status::NoLayout:
		return "Gleem.Overlay.Status.NoLayout";
	case Status::NoBrowser:
		return "Gleem.Overlay.Status.NoBrowser";
	case Status::LoadingPage:
		return "Gleem.Overlay.Status.LoadingPage";
	case Status::Empty:
		return "Gleem.Overlay.Status.Empty";
	case Status::Unpublished:
		return "Gleem.Overlay.Status.Unpublished";
	case Status::Shown:
		return "Gleem.Overlay.Status.Shown";
	case Status::Error:
		break;
	}
	return "Gleem.Status.Error";
}

/**
 * Looks whether the page draws anything. The Browser Source does not say when
 * a page has loaded, so a small copy of its picture is checked about twice a
 * second until there is something in it. Graphics thread, but for the flags.
 */
class PictureProbe {
public:
	// Look again from the start, for a new page.
	void restart()
	{
		looked_ = false;
		seen_ = false;
	}
	bool looked() const { return looked_; }
	bool seen() const { return seen_; }

	void render(obs_source_t *child, uint32_t width, uint32_t height)
	{
		if (seen_)
			return;
		if (staged_) {
			staged_ = false;
			read();
			return;
		}
		const uint64_t now = os_gettime_ns();
		if (now - last_ < 500000000ULL)
			return;
		last_ = now;

		if (!target_)
			target_ = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		if (!stage_)
			stage_ = gs_stagesurface_create(probe_width, probe_height, GS_RGBA);
		if (!target_ || !stage_)
			return;

		gs_texrender_reset(target_);
		if (!gs_texrender_begin(target_, probe_width, probe_height))
			return;
		struct vec4 clear;
		vec4_zero(&clear);
		gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
		gs_ortho(0.0f, static_cast<float>(width), 0.0f, static_cast<float>(height), -100.0f, 100.0f);
		obs_source_video_render(child);
		gs_texrender_end(target_);
		gs_stage_texture(stage_, gs_texrender_get_texture(target_));
		staged_ = true;
	}

	void destroy()
	{
		obs_enter_graphics();
		gs_texrender_destroy(target_);
		gs_stagesurface_destroy(stage_);
		obs_leave_graphics();
	}

private:
	void read()
	{
		uint8_t *data = nullptr;
		uint32_t linesize = 0;
		if (!gs_stagesurface_map(stage_, &data, &linesize))
			return;
		bool found = false;
		for (uint32_t y = 0; y < probe_height && !found; y++) {
			const uint8_t *pixel = data + static_cast<size_t>(y) * linesize;
			for (uint32_t x = 0; x < probe_width && !found; x++, pixel += 4)
				found = pixel[3] > 8 && (pixel[0] > 16 || pixel[1] > 16 || pixel[2] > 16);
		}
		gs_stagesurface_unmap(stage_);
		looked_ = true;
		if (found)
			seen_ = true;
	}

	gs_texrender_t *target_ = nullptr;
	gs_stagesurf_t *stage_ = nullptr;
	bool staged_ = false;
	uint64_t last_ = 0;
	std::atomic<bool> looked_{false};
	std::atomic<bool> seen_{false};
};

struct OverlaySource {
	obs_source_t *source = nullptr;
	// Null when this OBS has no Browser Source.
	obs_source_t *child = nullptr;
	std::unique_ptr<AudioForwarder> audio;

	std::mutex mutex;
	std::condition_variable wake;
	std::atomic<bool> stopping{false};
	bool changed = false;
	std::string overlay;
	std::string layout;
	bool unload_hidden = false;
	Status status = Status::NoOverlay;
	std::string error;

	std::atomic<uint32_t> width{0};
	std::atomic<uint32_t> height{0};
	PictureProbe probe;
	// Set by the Reload button.
	std::atomic<bool> reloaded{false};

	std::thread worker;

	void set_status(Status next, const std::string &message = std::string())
	{
		{
			std::lock_guard lock(mutex);
			if (status == next && error == message)
				return;
			status = next;
			error = message;
		}
		if (next == Status::Error)
			obs_log(LOG_WARNING, "'%s': %s", obs_source_get_name(source), message.c_str());
		else
			obs_log(LOG_INFO, "'%s': %s", obs_source_get_name(source), strrchr(status_key(next), '.') + 1);
		refresh_source_properties(source);
	}

	// Worker thread only.
	OverlayPage shown;
	bool shown_unload_hidden = false;
	Clock::time_point shown_at;

	// What to say about a page that is up.
	Status page_status() const
	{
		if (probe.seen())
			return Status::Shown;
		if (!shown.published)
			return Status::Unpublished;
		// Nobody looks at it, so there is nothing to tell yet.
		if (!probe.looked() || Clock::now() - shown_at < load_patience)
			return Status::LoadingPage;
		return Status::Empty;
	}

	void show_page(const OverlayPage &page, bool unload)
	{
		shown.published = page.published;
		if (page.url == shown.url && page.width == shown.width && page.height == shown.height &&
		    unload == shown_unload_hidden)
			return;

		OBSDataAutoRelease settings = obs_data_create();
		obs_data_set_string(settings, "url", page.url.c_str());
		if (page.width && page.height) {
			obs_data_set_int(settings, "width", page.width);
			obs_data_set_int(settings, "height", page.height);
		}
		obs_data_set_bool(settings, "reroute_audio", true);
		obs_data_set_bool(settings, "shutdown", unload);
		// The page draws on a transparent background by itself.
		obs_data_set_string(settings, "css", "");
		obs_source_update(child, settings);

		if (page.url != shown.url) {
			probe.restart();
			shown_at = Clock::now();
		}
		shown = page;
		shown_unload_hidden = unload;
		width = page.width;
		height = page.height;
	}

	void run()
	{
		GleemAccount &account = GleemAccount::instance();
		std::string applied_overlay;
		std::string applied_layout;
		uint64_t applied_sign_in = account.sign_in_count();
		Clock::time_point next_check;

		while (true) {
			std::string want_overlay;
			std::string want_layout;
			bool want_unload;
			{
				std::unique_lock lock(mutex);
				wake.wait_for(lock, tick, [this] { return stopping || changed; });
				if (stopping)
					return;
				changed = false;
				want_overlay = overlay;
				want_layout = layout;
				want_unload = unload_hidden;
			}

			const uint64_t sign_in = account.sign_in_count();
			if (want_overlay != applied_overlay || want_layout != applied_layout) {
				// Not the old overlay while the new one loads.
				show_page(OverlayPage(), want_unload);
				applied_overlay = want_overlay;
				applied_layout = want_layout;
				next_check = Clock::time_point();
			} else if (sign_in != applied_sign_in) {
				next_check = Clock::time_point();
			}
			applied_sign_in = sign_in;

			if (want_overlay.empty()) {
				show_page(OverlayPage(), want_unload);
				set_status(Status::NoOverlay);
				continue;
			}
			if (Clock::now() < next_check) {
				show_page(OverlayPage(shown), want_unload);
				if (reloaded.exchange(false)) {
					probe.restart();
					shown_at = Clock::now();
				}
				if (!shown.url.empty())
					set_status(page_status());
				continue;
			}
			if (shown.url.empty() && account.signed_in() && next_check == Clock::time_point())
				set_status(Status::Loading);

			OverlayPage page;
			std::string message;
			const FetchResult result =
				account.overlay_page(want_overlay, want_layout, page, message, &stopping);
			if (stopping)
				return;
			next_check = Clock::now() + (result == FetchResult::Ok ? check_interval : retry_after_error);

			switch (result) {
			case FetchResult::Ok:
				show_page(page, want_unload);
				set_status(page_status());
				break;
			case FetchResult::Failed:
				// gleem.gg is out of reach: a page that is up stays up.
				if (shown.url.empty())
					set_status(Status::Error, message);
				break;
			case FetchResult::SignedOut:
				show_page(OverlayPage(), want_unload);
				set_status(Status::SignedOut);
				break;
			case FetchResult::MissingScope:
				show_page(OverlayPage(), want_unload);
				set_status(Status::MissingScope);
				break;
			case FetchResult::NotFound:
				show_page(OverlayPage(), want_unload);
				set_status(Status::NotFound);
				break;
			case FetchResult::NoLayout:
				show_page(OverlayPage(), want_unload);
				set_status(Status::NoLayout);
				break;
			}
		}
	}
};

const char *get_name(void *)
{
	return obs_module_text("Gleem.Overlay.Name");
}

void update(void *data, obs_data_t *settings)
{
	auto *s = static_cast<OverlaySource *>(data);
	// Kept for when the list is not there. Not done while the properties are
	// only being opened: OBS would ask to save changes nobody made.
	const std::string id = obs_data_get_string(settings, "overlay_id");
	for (const OverlayInfo &overlay : GleemAccount::instance().overlays())
		if (overlay.id == id)
			obs_data_set_string(settings, "overlay_name", overlay.name.c_str());
	{
		std::lock_guard lock(s->mutex);
		s->overlay = obs_data_get_string(settings, "overlay_id");
		s->layout = obs_data_get_string(settings, "layout");
		s->unload_hidden = obs_data_get_bool(settings, "unload_hidden");
		s->changed = true;
	}
	s->wake.notify_all();
}

void *create(obs_data_t *settings, obs_source_t *source)
{
	auto *s = new OverlaySource();
	s->source = source;
	update(s, settings);

	// Some Linux packages of OBS come without the Browser Source. Keep the
	// source and its settings, and say why it stays empty.
	if (!obs_source_get_display_name(browser_id)) {
		obs_log(LOG_WARNING, "This OBS has no Browser Source, which the Gleem Overlay source needs");
		s->status = Status::NoBrowser;
		return s;
	}

	const std::string child_name = std::string(obs_source_get_name(source)) + " (Gleem)";
	OBSDataAutoRelease child_settings = obs_data_create();
	obs_data_set_string(child_settings, "url", "");
	obs_data_set_string(child_settings, "css", "");
	obs_data_set_bool(child_settings, "reroute_audio", true);
	s->child = obs_source_create_private(browser_id, child_name.c_str(), child_settings);
	if (!s->child) {
		s->status = Status::NoBrowser;
		return s;
	}

	s->audio = std::make_unique<AudioForwarder>(s->child, source);
	s->worker = std::thread(&OverlaySource::run, s);
	return s;
}

void destroy(void *data)
{
	auto *s = static_cast<OverlaySource *>(data);
	{
		std::lock_guard lock(s->mutex);
		s->stopping = true;
	}
	s->wake.notify_all();
	if (s->worker.joinable())
		s->worker.join();

	s->audio.reset();
	obs_source_release(s->child);
	s->probe.destroy();
	delete s;
}

void get_defaults(obs_data_t *settings)
{
	obs_data_set_default_string(settings, "layout", "landscape");
	obs_data_set_default_bool(settings, "unload_hidden", false);
}

bool approve_clicked(obs_properties_t *, obs_property_t *, void *)
{
	// The dialog is non-modal; it refreshes the properties when it closes.
	SignInDialog::run(true);
	return false;
}

// Press the Browser Source's own "Refresh cache of current page".
bool reload_clicked(obs_properties_t *, obs_property_t *, void *data)
{
	auto *s = static_cast<OverlaySource *>(data);
	obs_properties_t *props = obs_source_properties(s->child);
	if (obs_property_t *button = obs_properties_get(props, "refreshnocache"))
		obs_property_button_clicked(button, s->child);
	s->reloaded = true;
	obs_properties_destroy(props);
	return false;
}

enum obs_text_info_type status_type(Status status)
{
	switch (status) {
	case Status::Error:
	case Status::NoBrowser:
		return OBS_TEXT_INFO_ERROR;
	case Status::SignedOut:
	case Status::MissingScope:
	case Status::NotFound:
	case Status::NoLayout:
	case Status::Empty:
	case Status::Unpublished:
		return OBS_TEXT_INFO_WARNING;
	default:
		return OBS_TEXT_INFO_NORMAL;
	}
}

obs_properties_t *overlay_group(OverlaySource *s, GleemAccount &account)
{
	obs_properties_t *group = obs_properties_create();
	account.request_overlays();

	obs_property_t *list = obs_properties_add_list(group, "overlay_id", obs_module_text("Gleem.Overlay.Overlay"),
						       OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(list, obs_module_text("Gleem.Overlay.Choose"), "");

	std::string selected;
	std::string selected_name;
	if (s) {
		OBSDataAutoRelease settings = obs_source_get_settings(s->source);
		selected = obs_data_get_string(settings, "overlay_id");
		selected_name = obs_data_get_string(settings, "overlay_name");
	}

	bool selected_listed = false;
	for (const OverlayInfo &overlay : account.overlays()) {
		std::string label = overlay.name;
		if (!overlay.published)
			label += std::string(" (") + obs_module_text("Gleem.Overlay.NotPublished") + ")";
		obs_property_list_add_string(list, label.c_str(), overlay.id.c_str());
		selected_listed = selected_listed || overlay.id == selected;
	}
	// Keep a saved overlay selectable while the list loads or after it was
	// deleted, so opening the properties never drops it.
	if (!selected.empty() && !selected_listed)
		obs_property_list_add_string(list, (selected_name.empty() ? selected : selected_name).c_str(),
					     selected.c_str());
	obs_property_set_enabled(list, account.signed_in());

	obs_property_t *layout = obs_properties_add_list(group, "layout", obs_module_text("Gleem.Overlay.Layout"),
							 OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(layout, obs_module_text("Gleem.Overlay.Landscape"), "landscape");
	obs_property_list_add_string(layout, obs_module_text("Gleem.Overlay.Vertical"), "vertical");

	if (s) {
		Status status;
		std::string error;
		{
			std::lock_guard lock(s->mutex);
			status = s->status;
			error = s->error;
		}
		// Before anything is picked, a list that did not load is what to fix.
		if (status == Status::NoOverlay && !account.signed_in())
			status = Status::SignedOut;
		else if (status == Status::NoOverlay && account.overlays_result() == FetchResult::MissingScope)
			status = Status::MissingScope;
		else if (status == Status::NoOverlay && account.overlays_result() == FetchResult::Failed) {
			status = Status::Error;
			error = obs_module_text("Gleem.Overlay.Status.ListFailed");
		}

		add_info(group, "status", obs_module_text("Gleem.Source.Status"),
			 status == Status::Error ? error : obs_module_text(status_key(status)), status_type(status));
		if (status == Status::MissingScope && account.mode() == AuthMode::OAuth)
			obs_properties_add_button2(group, "approve", obs_module_text("Gleem.Overlay.Approve"),
						   approve_clicked, s);
		if (status == Status::Shown || status == Status::LoadingPage || status == Status::Empty ||
		    status == Status::Unpublished)
			obs_properties_add_button2(group, "reload", obs_module_text("Gleem.Overlay.Reload"),
						   reload_clicked, s);
	}

	const std::string link = "<a href=\"" + account.base_url() + "/dashboard/overlays\">" +
				 obs_module_text("Gleem.Overlay.Dashboard") + "</a>";
	add_info(group, "dashboard", "", link);

	return group;
}

obs_properties_t *get_properties(void *data)
{
	auto *s = static_cast<OverlaySource *>(data);
	GleemAccount &account = GleemAccount::instance();
	obs_properties_t *props = obs_properties_create();

	obs_properties_add_group(props, "account_group", obs_module_text("Gleem.Group.Account"), OBS_GROUP_NORMAL,
				 account_group(account));
	obs_properties_add_group(props, "overlay_group", obs_module_text("Gleem.Overlay.Overlay"), OBS_GROUP_NORMAL,
				 overlay_group(s, account));
	obs_properties_add_bool(props, "unload_hidden", obs_module_text("Gleem.Overlay.UnloadHidden"));
	return props;
}

uint32_t get_width(void *data)
{
	return static_cast<OverlaySource *>(data)->width;
}

uint32_t get_height(void *data)
{
	return static_cast<OverlaySource *>(data)->height;
}

void video_render(void *data, gs_effect_t *)
{
	auto *s = static_cast<OverlaySource *>(data);
	const uint32_t width = s->width;
	const uint32_t height = s->height;
	if (!s->child || !width || !height)
		return;
	s->probe.render(s->child, width, height);
	obs_source_video_render(s->child);
}

enum gs_color_space video_get_color_space(void *data, size_t count, const enum gs_color_space *preferred_spaces)
{
	auto *s = static_cast<OverlaySource *>(data);
	return s->child ? obs_source_get_color_space(s->child, count, preferred_spaces) : GS_CS_SRGB;
}

void enum_active_sources(void *data, obs_source_enum_proc_t callback, void *param)
{
	auto *s = static_cast<OverlaySource *>(data);
	if (s->child)
		callback(s->source, s->child, param);
}

} // namespace

void register_overlay_source()
{
	struct obs_source_info info = {};
	info.id = source_id;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_DO_NOT_DUPLICATE |
			    OBS_SOURCE_SRGB;
	info.icon_type = OBS_ICON_TYPE_BROWSER;
	info.get_name = get_name;
	info.create = create;
	info.destroy = destroy;
	info.update = update;
	info.get_defaults = get_defaults;
	info.get_properties = get_properties;
	info.get_width = get_width;
	info.get_height = get_height;
	info.video_render = video_render;
	info.video_get_color_space = video_get_color_space;
	info.enum_active_sources = enum_active_sources;
	obs_register_source(&info);
}
