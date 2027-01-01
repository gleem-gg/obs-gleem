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

#include "slot-source.hpp"

#include "native-dialog.hpp"
#include "shape.hpp"
#include "source-common.hpp"

#include <obs-module.h>
#include <obs.hpp>
#include <plugin-support.h>
#include <util/platform.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>

namespace {

std::mutex shown_mutex;
std::vector<obs_source_t *> shown_before;

void remember_choice(obs_source_t *source)
{
	std::vector<obs_source_t *> gone;
	{
		std::lock_guard lock(shown_mutex);
		const auto removed = std::stable_partition(shown_before.begin(), shown_before.end(),
							   [](obs_source_t *s) { return !obs_source_removed(s); });
		gone.assign(removed, shown_before.end());
		shown_before.erase(removed, shown_before.end());
		if (std::find(shown_before.begin(), shown_before.end(), source) == shown_before.end())
			shown_before.push_back(obs_source_get_ref(source));
	}
	for (obs_source_t *s : gone)
		obs_source_release(s);
}

/**
 * A camera, game or other OBS source in the place and shape a slot has in the
 * Overlay Editor. The source stays an ordinary one with its own mixer entry
 * and filters; the slot only draws it. Everything it needs is in its
 * settings, so it works without gleem.gg.
 */
struct SlotSource {
	obs_source_t *source = nullptr;

	std::mutex mutex;
	Shape look;
	// A reference, or null while nothing is chosen or it is not there (yet).
	obs_source_t *child = nullptr;
	std::string child_uuid;
	std::string child_name;
	float since_search = 0.0f;
	// The chosen source contains this slot: no use in trying again.
	bool refused = false;
	std::atomic<bool> sound{true};

	Capture picture;
	ShapeEffect effect;

	OBSSourceAutoRelease get_child()
	{
		std::lock_guard lock(mutex);
		return obs_source_get_ref(child);
	}

	// Swap the source shown. Takes over the reference.
	void show(obs_source_t *next)
	{
		// Refused when the source contains this slot.
		if (next && !obs_source_add_active_child(source, next)) {
			obs_log(LOG_WARNING, "'%s' cannot show '%s', which contains it", obs_source_get_name(source),
				obs_source_get_name(next));
			obs_source_release(next);
			next = nullptr;
			std::lock_guard lock(mutex);
			refused = true;
		}
		if (next)
			remember_choice(next);
		obs_source_t *previous;
		{
			std::lock_guard lock(mutex);
			previous = child;
			child = next;
		}
		if (previous) {
			obs_source_remove_active_child(source, previous);
			obs_source_release(previous);
		}
	}

	// Find the chosen source if it is not shown yet. While a scene collection
	// loads it may come after the slot.
	void search()
	{
		std::string uuid;
		std::string name;
		{
			std::lock_guard lock(mutex);
			uuid = child_uuid;
			name = child_name;
			if (refused)
				return;
			if (child && uuid == obs_source_get_uuid(child))
				return;
		}
		obs_source_t *found = uuid.empty() ? nullptr : obs_get_source_by_uuid(uuid.c_str());
		// An imported scene collection may come with new ids.
		if (!found && !uuid.empty() && !name.empty())
			found = obs_get_source_by_name(name.c_str());
		if (found && (found == source || obs_source_removed(found))) {
			obs_source_release(found);
			found = nullptr;
		}
		bool had;
		{
			std::lock_guard lock(mutex);
			had = child != nullptr;
		}
		if (found || had)
			show(found);
	}
};

const char *get_name(void *)
{
	return obs_module_text("Gleem.Slot.Name");
}

void update(void *data, obs_data_t *settings)
{
	auto *s = static_cast<SlotSource *>(data);
	Shape look;
	look.width = static_cast<uint32_t>(std::clamp<long long>(obs_data_get_int(settings, "width"), 0, 16384));
	look.height = static_cast<uint32_t>(std::clamp<long long>(obs_data_get_int(settings, "height"), 0, 16384));
	look.fit = strcmp(obs_data_get_string(settings, "fit"), "contain") == 0 ? Shape::Fit::Contain
										: Shape::Fit::Cover;
	look.border = static_cast<float>(std::max(0.0, obs_data_get_double(settings, "border_width")));
	look.border_color = static_cast<uint32_t>(obs_data_get_int(settings, "border_color"));
	look.opacity = static_cast<float>(std::clamp(obs_data_get_double(settings, "opacity"), 0.0, 1.0));
	for (int i = 0; i < 4; i++)
		look.corners[i] = static_cast<float>(
			std::max(0.0, obs_data_get_double(settings, ("corner_" + std::to_string(i)).c_str())));
	look.fit_corners();

	const std::string uuid = obs_data_get_string(settings, "source_uuid");
	OBSSourceAutoRelease chosen = uuid.empty() ? nullptr : obs_get_source_by_uuid(uuid.c_str());
	if (chosen)
		obs_data_set_string(settings, "source_name", obs_source_get_name(chosen));
	else if (uuid.empty())
		obs_data_set_string(settings, "source_name", "");
	{
		std::lock_guard lock(s->mutex);
		s->look = look;
		s->child_uuid = uuid;
		s->refused = false;
		s->child_name = obs_data_get_string(settings, "source_name");
	}
	s->search();
}

void *create(obs_data_t *settings, obs_source_t *source)
{
	auto *s = new SlotSource();
	s->source = source;

	update(s, settings);
	return s;
}

void destroy(void *data)
{
	auto *s = static_cast<SlotSource *>(data);
	s->show(nullptr);
	delete s;
}

// Every source of the collection exists by now, and OBS lets go of those
// nobody holds right after.
void load(void *data, obs_data_t *)
{
	static_cast<SlotSource *>(data)->search();
}

// The source may have a new name, or have been found by it under a new id.
void save(void *data, obs_data_t *settings)
{
	auto *s = static_cast<SlotSource *>(data);
	OBSSourceAutoRelease child = s->get_child();
	if (!child)
		return;
	std::lock_guard lock(s->mutex);
	// Another choice that the slot takes with the next frame must stay.
	if (s->child_uuid != obs_data_get_string(settings, "source_uuid"))
		return;
	obs_data_set_string(settings, "source_uuid", obs_source_get_uuid(child));
	obs_data_set_string(settings, "source_name", obs_source_get_name(child));
	s->child_uuid = obs_source_get_uuid(child);
	s->child_name = obs_source_get_name(child);
}

void get_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, "width", 640);
	obs_data_set_default_int(settings, "height", 360);
	obs_data_set_default_string(settings, "fit", "cover");
	obs_data_set_default_double(settings, "opacity", 1.0);
}

void video_tick(void *data, float seconds)
{
	auto *s = static_cast<SlotSource *>(data);
	OBSSourceAutoRelease child = s->get_child();
	if (child && obs_source_removed(child)) {
		s->show(nullptr);
		return;
	}
	s->since_search += seconds;
	if (child || s->since_search < 1.0f)
		return;
	s->since_search = 0.0f;
	// Deleting a source can be undone.
	s->search();
}

uint32_t get_width(void *data)
{
	auto *s = static_cast<SlotSource *>(data);
	std::lock_guard lock(s->mutex);
	return s->look.width;
}

uint32_t get_height(void *data)
{
	auto *s = static_cast<SlotSource *>(data);
	std::lock_guard lock(s->mutex);
	return s->look.height;
}

void video_render(void *data, gs_effect_t *)
{
	auto *s = static_cast<SlotSource *>(data);
	Shape look;
	{
		std::lock_guard lock(s->mutex);
		look = s->look;
	}
	OBSSourceAutoRelease child = s->get_child();
	gs_texture_t *texture = child ? s->picture.of(child) : nullptr;
	if (texture)
		draw_shape(PageBlending(), texture, look);
}

// From OBS 32 on, a source that is live in several places is left out of its
// scenes and mixed once by OBS itself. Counts as OBS does just before this.
bool obs_mixes_itself(obs_source_t *source)
{
	struct Count {
		obs_source_t *source;
		int times = 0;
	} count{source};
	obs_enum_canvases(
		[](void *param, obs_canvas_t *canvas) {
			for (uint32_t i = 0; i < MAX_CHANNELS; i++) {
				OBSSourceAutoRelease top = obs_canvas_get_channel(canvas, i);
				if (!top || !obs_source_active(top) || obs_source_removed(top))
					continue;
				obs_source_enum_active_tree(
					top,
					[](obs_source_t *, obs_source_t *child, void *param) {
						auto *c = static_cast<Count *>(param);
						c->times += child == c->source;
					},
					param);
			}
			return true;
		},
		&count);
	return count.times > 1;
}

bool passes_sound(const SlotSource &slot, obs_source_t *child)
{
	static const bool obs_counts = obs_get_version() >= MAKE_SEMANTIC_VERSION(32, 0, 0);
	const uint32_t flags = obs_source_get_output_flags(child);
	if (obs_counts && obs_source_get_type(child) == OBS_SOURCE_TYPE_INPUT && (flags & OBS_SOURCE_AUDIO) &&
	    !(flags & OBS_SOURCE_COMPOSITE))
		return !obs_mixes_itself(child);
	return slot.sound;
}

// Pass the source's sound on as a scene does, so it keeps its own volume,
// tracks and mixer entry.
bool audio_render(void *data, uint64_t *ts_out, struct obs_source_audio_mix *output, uint32_t mixers, size_t channels,
		  size_t)
{
	auto *s = static_cast<SlotSource *>(data);
	OBSSourceAutoRelease child = s->get_child();
	if (!child || obs_source_audio_pending(child))
		return false;
	const uint64_t timestamp = obs_source_get_audio_timestamp(child);
	if (!timestamp || !passes_sound(*s, child))
		return false;

	struct obs_source_audio_mix mix;
	obs_source_get_audio_mix(child, &mix);
	for (size_t m = 0; m < MAX_AUDIO_MIXES; m++) {
		if (!(mixers & (1u << m)))
			continue;
		for (size_t ch = 0; ch < channels; ch++) {
			if (mix.output[m].data[ch] && output->output[m].data[ch])
				memcpy(output->output[m].data[ch], mix.output[m].data[ch],
				       AUDIO_OUTPUT_FRAMES * sizeof(float));
		}
	}
	*ts_out = timestamp;
	return true;
}

void enum_active_sources(void *data, obs_source_enum_proc_t callback, void *param)
{
	auto *s = static_cast<SlotSource *>(data);
	OBSSourceAutoRelease child = s->get_child();
	if (child)
		callback(s->source, child, param);
}

bool open_dialog_clicked(obs_properties_t *, obs_property_t *, void *)
{
	show_native_dialog();
	return false;
}

obs_properties_t *get_properties(void *data)
{
	auto *s = static_cast<SlotSource *>(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *list = obs_properties_add_list(props, "source_uuid", obs_module_text("Gleem.Slot.Source"),
						       OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(list, obs_module_text("Gleem.Slot.Nothing"), "");
	if (s) {
		std::string uuid;
		std::string name;
		{
			std::lock_guard lock(s->mutex);
			uuid = s->child_uuid;
			name = s->child_name;
		}
		bool listed = uuid.empty();
		for (const auto &[choice, label] : slot_choices(s->source)) {
			obs_property_list_add_string(list, label.c_str(), choice.c_str());
			listed = listed || choice == uuid;
		}
		if (!listed)
			obs_property_list_add_string(list, (name.empty() ? uuid : name).c_str(), uuid.c_str());
	}
	add_info(props, "look_hint", "", obs_module_text("Gleem.Slot.LookHint"));
	obs_properties_add_button2(props, "open_dialog", obs_module_text("Gleem.Native.Open"), open_dialog_clicked, s);
	return props;
}

} // namespace

std::vector<std::pair<std::string, std::string>> slot_choices(obs_source_t *slot)
{
	struct Search {
		obs_source_t *slot;
		std::vector<std::pair<std::string, std::string>> found;
	} search{slot, {}};
	obs_enum_sources(
		[](void *param, obs_source_t *source) {
			auto *s = static_cast<Search *>(param);
			if (source != s->slot && slot_can_show(source))
				s->found.emplace_back(obs_source_get_uuid(source), obs_source_get_name(source));
			return true;
		},
		&search);
	std::sort(search.found.begin(), search.found.end(),
		  [](const auto &a, const auto &b) { return a.second < b.second; });
	return search.found;
}

std::string slot_shown(obs_source_t *slot)
{
	OBSSourceAutoRelease child = static_cast<SlotSource *>(obs_obj_get_data(slot))->get_child();
	return child ? obs_source_get_uuid(child) : "";
}

void set_slot_sound(obs_source_t *slot, bool on)
{
	static_cast<SlotSource *>(obs_obj_get_data(slot))->sound = on;
}

void release_slot_choices()
{
	std::vector<obs_source_t *> all;
	{
		std::lock_guard lock(shown_mutex);
		all.swap(shown_before);
	}
	for (obs_source_t *s : all)
		obs_source_release(s);
}

namespace {

// What a slot of this kind is meant to show, the best first.
std::vector<const char *> source_kinds(const std::string &slot)
{
	if (slot == "irl")
		return {"gleem_irl_sidekick"};
#if defined(_WIN32)
	if (slot == "camera")
		return {"dshow_input"};
	if (slot == "game")
		return {"game_capture", "window_capture"};
	if (slot == "screen")
		return {"monitor_capture", "window_capture"};
#elif defined(__APPLE__)
	if (slot == "camera")
		return {"macos-avcapture", "macos-avcapture-fast", "av_capture_input"};
	if (slot == "game" || slot == "screen")
		return {"screen_capture", "display_capture", "window_capture"};
#else
	if (slot == "camera")
		return {"v4l2_input", "pipewire-camera-source"};
	if (slot == "game" || slot == "screen")
		return {"pipewire-screen-capture-source", "pipewire-desktop-capture-source",
			"pipewire-window-capture-source", "xshm_input", "xcomposite_input"};
#endif
	return {};
}

} // namespace

const char *source_kind_name(const char *kind)
{
	// Null for an unknown kind, which OBS cannot take as a question.
	const char *id = obs_get_latest_input_type_id(kind);
	return id ? obs_source_get_display_name(id) : nullptr;
}

std::string slot_source_kind(const std::string &slot)
{
	for (const char *kind : source_kinds(slot))
		if (source_kind_name(kind))
			return kind;
	return {};
}

bool slot_takes(const std::string &slot, obs_source_t *source)
{
	const std::vector<const char *> kinds = source_kinds(slot);
	const char *id = obs_source_get_unversioned_id(source);
	return kinds.empty() ||
	       (id && std::any_of(kinds.begin(), kinds.end(), [&](const char *kind) { return strcmp(kind, id) == 0; }));
}

void set_slot_choice(obs_source_t *slot, const std::string &uuid)
{
	OBSDataAutoRelease settings = obs_data_create();
	obs_data_set_string(settings, "source_uuid", uuid.c_str());
	// The slot takes it with the next frame. Until then nobody else may hold it.
	OBSSourceAutoRelease chosen = uuid.empty() ? nullptr : obs_get_source_by_uuid(uuid.c_str());
	if (chosen)
		remember_choice(chosen);
	obs_source_update(slot, settings);
}

obs_source_t *create_slot_choice(obs_source_t *slot)
{
	OBSDataAutoRelease settings = obs_source_get_settings(slot);
	return create_slot_choice(slot, slot_source_kind(obs_data_get_string(settings, "slot")), nullptr);
}

obs_source_t *create_slot_choice(obs_source_t *slot, const std::string &kind, obs_data_t *first_settings)
{
	const char *id = obs_get_latest_input_type_id(kind.c_str());
	if (!id)
		return nullptr;

	OBSDataAutoRelease settings = obs_source_get_settings(slot);
	std::string base = obs_data_get_string(settings, "slot_name");
	if (base.empty())
		base = source_kind_name(kind.c_str());
	std::string name = base;
	for (int i = 2;; i++) {
		OBSSourceAutoRelease taken = obs_get_source_by_name(name.c_str());
		if (!taken)
			break;
		name = base + " " + std::to_string(i);
	}
	obs_source_t *created = obs_source_create(id, name.c_str(), first_settings, nullptr);
	if (created)
		set_slot_choice(slot, obs_source_get_uuid(created));
	return created;
}

bool slot_can_show(obs_source_t *source)
{
	const char *id = obs_source_get_unversioned_id(source);
	const bool ours = id && (strcmp(id, slot_source_id) == 0 || strcmp(id, "gleem_layers") == 0);
	return !ours && (obs_source_get_output_flags(source) & OBS_SOURCE_VIDEO);
}

void register_slot_source()
{
	struct obs_source_info info = {};
	info.id = slot_source_id;
	info.type = OBS_SOURCE_TYPE_INPUT;
	// Made by Gleem scenes only, so not in the list of sources to add.
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_COMPOSITE | OBS_SOURCE_CUSTOM_DRAW |
			    OBS_SOURCE_DO_NOT_DUPLICATE | OBS_SOURCE_SRGB | OBS_SOURCE_CAP_DISABLED;
	info.icon_type = OBS_ICON_TYPE_CAMERA;
	info.get_name = get_name;
	info.create = create;
	info.destroy = destroy;
	info.update = update;
	info.load = load;
	info.save = save;
	info.get_defaults = get_defaults;
	info.get_properties = get_properties;
	info.get_width = get_width;
	info.get_height = get_height;
	info.video_tick = video_tick;
	info.video_render = video_render;
	info.audio_render = audio_render;
	info.enum_active_sources = enum_active_sources;
	obs_register_source(&info);
}
