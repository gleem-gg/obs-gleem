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

#include "native-scenes.hpp"

#include "layers-source.hpp"
#include "native-feed.hpp"
#include "slot-source.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <plugin-support.h>

#include <QTimer>

#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <set>

namespace {

// In a scene's private settings, which OBS saves with it.
constexpr const char *link_key = "gleem";

bool running = false;
QTimer *timer = nullptr;
std::map<std::string, std::shared_ptr<NativeFeed>> feeds; // by scene uuid
std::function<void()> changed;

OBSDataAutoRelease link_of(obs_source_t *scene)
{
	OBSDataAutoRelease settings = obs_source_get_private_settings(scene);
	return obs_data_get_obj(settings, link_key);
}

void save_link(obs_source_t *scene, obs_data_t *link)
{
	OBSDataAutoRelease settings = obs_source_get_private_settings(scene);
	obs_data_set_obj(settings, link_key, link);
}

std::string free_name(const std::string &base)
{
	std::string name = base;
	for (int i = 2;; i++) {
		OBSSourceAutoRelease taken = obs_get_source_by_name(name.c_str());
		if (!taken)
			return name;
		name = base + " " + std::to_string(i);
	}
}

bool is_a(obs_source_t *source, const char *id)
{
	const char *own = obs_source_get_unversioned_id(source);
	return own && strcmp(own, id) == 0;
}

// One of Gleem's items in a scene, in the order of the scene.
struct Placed {
	obs_sceneitem_t *item;
	// "layers/<slot below>" or "slot/<slot>"; empty for the user's own.
	std::string part;
	// In a group the user made, whose layout is theirs.
	bool grouped = false;
};

// On the first pass what is in the scene itself, on the second what its slots
// show.
template<typename Look> bool hear_item(obs_scene_t *, obs_sceneitem_t *item, void *param)
{
	auto *l = static_cast<Look *>(param);
	obs_source_t *source = obs_sceneitem_get_source(item);
	if (!obs_sceneitem_visible(item)) {
		return true;
	} else if (obs_sceneitem_is_group(item)) {
		obs_sceneitem_group_enum_items(item, hear_item<Look>, param);
	} else if (!is_a(source, slot_source_id)) {
		if (!l->slots)
			l->heard.insert(obs_source_get_uuid(source));
	} else if (l->slots) {
		const std::string shown = slot_shown(source);
		const bool first = shown.empty() || l->heard.insert(shown).second;
		// The same slot can be in two scenes: heard if it is in one.
		l->sound[source] = l->sound[source] || first;
	}
	return true;
}

template<typename Search> bool look_at_item(obs_scene_t *, obs_sceneitem_t *item, void *param)
{
	auto *s = static_cast<Search *>(param);
	obs_source_t *source = obs_sceneitem_get_source(item);
	Placed placed{item, {}, s->grouped};
	const bool layers = is_a(source, layers_source_id);
	if (layers || is_a(source, slot_source_id)) {
		OBSDataAutoRelease settings = obs_source_get_settings(source);
		if (s->overlay == obs_data_get_string(settings, "overlay_id") &&
		    s->layout == obs_data_get_string(settings, "layout"))
			placed.part = layers ? std::string("layers/") + obs_data_get_string(settings, "above")
					     : std::string("slot/") + obs_data_get_string(settings, "slot_id");
	}
	s->items.push_back(placed);
	if (obs_sceneitem_is_group(item)) {
		s->grouped = true;
		obs_sceneitem_group_enum_items(item, look_at_item<Search>, param);
		s->grouped = false;
	}
	return true;
}

std::vector<Placed> placed_items(obs_scene_t *scene, const std::string &overlay, const std::string &layout)
{
	struct Search {
		const std::string &overlay;
		const std::string &layout;
		std::vector<Placed> items;
		bool grouped = false;
	} search{overlay, layout, {}};
	obs_scene_enum_items(scene, look_at_item<Search>, &search);
	return search.items;
}

OBSDataAutoRelease slot_settings(const NativeLayer &slot, const std::string &overlay, const std::string &layout)
{
	OBSDataAutoRelease settings = obs_data_create();
	obs_data_set_string(settings, "overlay_id", overlay.c_str());
	obs_data_set_string(settings, "layout", layout.c_str());
	obs_data_set_string(settings, "slot_id", slot.id.c_str());
	obs_data_set_string(settings, "slot", slot.slot.c_str());
	obs_data_set_string(settings, "slot_name", slot.name.c_str());
	obs_data_set_int(settings, "width", static_cast<long long>(slot.width + 0.5));
	obs_data_set_int(settings, "height", static_cast<long long>(slot.height + 0.5));
	obs_data_set_string(settings, "fit", slot.contain ? "contain" : "cover");
	obs_data_set_double(settings, "opacity", slot.opacity);
	obs_data_set_double(settings, "border_width", slot.border_width);
	obs_data_set_int(settings, "border_color", slot.border_color);
	for (int i = 0; i < 4; i++)
		obs_data_set_double(settings, ("corner_" + std::to_string(i)).c_str(), slot.corners[i]);
	return settings;
}

// What an overlay is made of in OBS, back to front: a slot, and one source for
// everything between two slots.
struct Part {
	std::string name;
	const NativeLayer *slot = nullptr;
};

std::vector<Part> parts_of(const NativeScene &native)
{
	std::vector<Part> parts;
	std::string above;
	bool open = false;
	for (const NativeLayer &layer : native.layers) {
		if (layer.type == NativeLayer::Type::Slot) {
			parts.push_back({"slot/" + layer.id, &layer});
			above = layer.id;
			open = false;
		} else if (!open) {
			parts.push_back({"layers/" + above, nullptr});
			open = true;
		}
	}
	return parts;
}

// Whether a scene has exactly the overlay's parts. Undoing something can take
// one away that came with a later publish, or bring back one that went.
bool has_its_parts(obs_source_t *source, obs_data_t *link, const NativeScene &native)
{
	const std::vector<Placed> items = placed_items(obs_scene_from_source(source),
						       obs_data_get_string(link, "overlay_id"),
						       obs_data_get_string(link, "layout"));
	const std::vector<Part> parts = parts_of(native);
	return std::all_of(parts.begin(), parts.end(),
			   [&](const Part &part) {
				   return std::any_of(items.begin(), items.end(),
						      [&](const Placed &placed) { return placed.part == part.name; });
			   }) &&
	       std::all_of(items.begin(), items.end(), [&](const Placed &placed) {
		       return placed.part.empty() || std::any_of(parts.begin(), parts.end(), [&](const Part &part) {
				      return part.name == placed.part;
			      });
	       });
}

// How the overlay's canvas sits on OBS's: as large as fits, in the middle.
struct Fit {
	float scale = 1.0f;
	float x = 0.0f;
	float y = 0.0f;
};

Fit fit_canvas(const NativeScene &scene)
{
	struct obs_video_info video = {};
	if (!obs_get_video_info(&video) || !video.base_width || !video.base_height)
		return {};
	Fit fit;
	const float width = static_cast<float>(video.base_width);
	const float height = static_cast<float>(video.base_height);
	fit.scale = std::min(width / static_cast<float>(scene.width), height / static_cast<float>(scene.height));
	fit.x = (width - static_cast<float>(scene.width) * fit.scale) / 2.0f;
	fit.y = (height - static_cast<float>(scene.height) * fit.scale) / 2.0f;
	return fit;
}

void place(obs_sceneitem_t *item, const Fit &fit, const NativeLayer *slot)
{
	struct obs_transform_info info = {};
	info.scale.x = fit.scale;
	info.scale.y = fit.scale;
	info.bounds_type = OBS_BOUNDS_NONE;
	info.bounds_alignment = OBS_ALIGN_CENTER;
	info.alignment = OBS_ALIGN_LEFT | OBS_ALIGN_TOP;
	info.pos.x = fit.x;
	info.pos.y = fit.y;
	if (slot) {
		// The editor turns a slot around its middle.
		info.alignment = OBS_ALIGN_CENTER;
		info.rot = static_cast<float>(slot->rotation);
		info.pos.x += static_cast<float>(slot->x + slot->width / 2.0) * fit.scale;
		info.pos.y += static_cast<float>(slot->y + slot->height / 2.0) * fit.scale;
	}
	const struct obs_sceneitem_crop crop = {};
	obs_sceneitem_defer_update_begin(item);
	obs_sceneitem_set_info2(item, &info);
	obs_sceneitem_set_crop(item, &crop);
	obs_sceneitem_defer_update_end(item);
}

// What a slot showed is remembered per kind, so one that is a camera again shows
// the camera again.
std::string choice_key(const std::string &slot, const std::string &kind)
{
	return slot + "/" + kind;
}

// What a slot showed the last time it was of this kind, if that still exists.
std::string last_choice(obs_data_t *link, const NativeLayer &slot)
{
	OBSDataAutoRelease choices = obs_data_get_obj(link, "choices");
	const std::string uuid = choices ? obs_data_get_string(choices, choice_key(slot.id, slot.slot).c_str()) : "";
	OBSSourceAutoRelease source = uuid.empty() ? nullptr : obs_get_source_by_uuid(uuid.c_str());
	return source ? uuid : "";
}

// A camera slot that became a game slot should ask for a game, not go on with
// the camera.
void take_new_kind(obs_source_t *slot, obs_data_t *settings, obs_data_t *link, const NativeLayer &layer)
{
	OBSDataAutoRelease old = obs_source_get_settings(slot);
	if (layer.slot == obs_data_get_string(old, "slot"))
		return;
	OBSSourceAutoRelease shown = obs_get_source_by_uuid(obs_data_get_string(old, "source_uuid"));
	if (!shown || !slot_takes(layer.slot, shown))
		obs_data_set_string(settings, "source_uuid", last_choice(link, layer).c_str());
}

// A slot renamed in the editor is renamed in OBS, unless the user did already.
void rename_slot(obs_source_t *slot, const NativeLayer &layer)
{
	OBSDataAutoRelease old = obs_source_get_settings(slot);
	const std::string before = obs_data_get_string(old, "slot_name");
	const std::string name = obs_source_get_name(slot);
	if (before.empty() || layer.name.empty() || before == layer.name || name.rfind(before + " – ", 0) != 0)
		return;
	obs_source_set_name(slot, free_name(layer.name + name.substr(before.size())).c_str());
}

// Without `move`, what is there stays where the user put it; parts that are
// new still come and old ones still go, or some of the overlay would be missing.
void sync(obs_source_t *source, obs_data_t *link, const NativeScene &native, bool move)
{
	obs_scene_t *scene = obs_scene_from_source(source);
	const std::string overlay = obs_data_get_string(link, "overlay_id");
	const std::string layout = obs_data_get_string(link, "layout");
	const Fit fit = fit_canvas(native);

	std::vector<Placed> items = placed_items(scene, overlay, layout);
	auto find = [&](const std::string &part) -> Placed {
		for (const Placed &placed : items)
			if (placed.part == part)
				return placed;
		return {nullptr, {}, false};
	};

	const std::vector<Part> parts = parts_of(native);

	std::vector<obs_sceneitem_t *> order;
	for (const Part &part : parts) {
		const Placed found = find(part.name);
		obs_sceneitem_t *item = found.item;
		const bool is_new = !item;
		if (part.slot) {
			OBSDataAutoRelease settings = slot_settings(*part.slot, overlay, layout);
			if (item) {
				obs_source_t *slot = obs_sceneitem_get_source(item);
				take_new_kind(slot, settings, link, *part.slot);
				rename_slot(slot, *part.slot);
				obs_source_update(slot, settings);
			} else {
				const std::string base = part.slot->name.empty() ? "Slot" : part.slot->name;
				const std::string name = free_name(base + " – " + obs_source_get_name(source));
				// A slot that was here before shows the same again.
				obs_data_set_string(settings, "source_uuid", last_choice(link, *part.slot).c_str());
				OBSSourceAutoRelease made =
					obs_source_create(slot_source_id, name.c_str(), settings, nullptr);
				item = obs_scene_add(scene, made);
				if (item)
					obs_sceneitem_set_locked(item, true);
			}
		} else if (!item) {
			OBSDataAutoRelease settings = obs_data_create();
			obs_data_set_string(settings, "overlay_id", overlay.c_str());
			obs_data_set_string(settings, "layout", layout.c_str());
			obs_data_set_string(settings, "above", part.name.c_str() + strlen("layers/"));
			const std::string name = free_name(std::string(obs_module_text("Gleem.Layers.Name")) + " – " +
							   obs_source_get_name(source));
			OBSSourceAutoRelease made =
				obs_source_create(layers_source_id, name.c_str(), settings, nullptr);
			item = obs_scene_add(scene, made);
			if (item)
				obs_sceneitem_set_locked(item, true);
		}
		if (!item)
			continue;

		if (found.grouped)
			continue;
		if (move || is_new)
			place(item, fit, part.slot);
		order.push_back(item);
	}

	// Parts the overlay no longer has. What a slot showed is not touched.
	for (const Placed &placed : items) {
		// A second copy of a part the user made is theirs.
		if (placed.part.empty() ||
		    std::any_of(parts.begin(), parts.end(), [&](const Part &part) { return part.name == placed.part; }))
			continue;
		obs_sceneitem_remove(placed.item);
	}

	// Bring Gleem's items into order among themselves. Known ones trade
	// places, and a new one goes right above the one below it, so the user's
	// own sources stay where they are between them.
	std::vector<obs_sceneitem_t *> now;
	std::vector<obs_sceneitem_t *> known;
	for (const Placed &placed : items) {
		if (std::find(order.begin(), order.end(), placed.item) != order.end())
			known.push_back(placed.item);
	}
	std::vector<obs_sceneitem_t *> sorted_known;
	for (obs_sceneitem_t *item : order)
		if (std::find(known.begin(), known.end(), item) != known.end())
			sorted_known.push_back(item);
	size_t next_known = 0;
	for (const Placed &placed : placed_items(scene, overlay, layout)) {
		if (placed.grouped)
			continue;
		if (std::find(known.begin(), known.end(), placed.item) != known.end())
			now.push_back(sorted_known[next_known++]);
		else if (std::find(order.begin(), order.end(), placed.item) == order.end())
			now.push_back(placed.item);
	}
	for (size_t i = 0; i < order.size(); i++) {
		if (std::find(known.begin(), known.end(), order[i]) != known.end())
			continue;
		auto at = now.begin();
		if (i > 0) {
			at = std::find(now.begin(), now.end(), order[i - 1]) + 1;
		} else {
			for (obs_sceneitem_t *item : order) {
				const auto found = std::find(now.begin(), now.end(), item);
				if (found != now.end()) {
					at = found;
					break;
				}
			}
		}
		now.insert(at, order[i]);
	}
	obs_scene_reorder_items(scene, now.data(), now.size());
}

// Bring a scene up to date, once for every change of its overlay. What the
// user moves stays moved until the next one.
void follow(obs_source_t *source, const NativeFeed &feed, bool again = false)
{
	OBSDataAutoRelease link = link_of(source);
	const std::shared_ptr<const NativeScene> native = feed.scene();
	if (!link || !native)
		return;
	const bool is_new = native->signature != obs_data_get_string(link, "applied");
	if (!again && !is_new && has_its_parts(source, link, *native))
		return;
	// Only to put back what is missing, nothing else moves.
	sync(source, link, *native, again || (is_new && obs_data_get_bool(link, "linked")));
	obs_data_set_string(link, "applied", native->signature.c_str());
	save_link(source, link);
	obs_log(LOG_INFO, "Scene '%s' follows its overlay: %zu layers", obs_source_get_name(source),
		native->layers.size());
	obs_frontend_save();
}

// A scene mixes the sound of a source once, however often the source is in it,
// but to OBS every slot is a source of its own. So of all that show the same
// in a scene, one is heard. Also notes what the slots of Gleem scenes show.
void look_after_slots()
{
	struct Look {
		std::map<obs_source_t *, bool> sound;
		std::set<std::string> heard;
		bool slots = false;
	} look;
	obs_enum_scenes(
		[](void *param, obs_source_t *source) {
			auto *l = static_cast<Look *>(param);
			l->heard.clear();
			obs_scene_t *scene = obs_scene_from_source(source);
			for (const bool slots : {false, true}) {
				l->slots = slots;
				obs_scene_enum_items(scene, hear_item<Look>, param);
			}
			return true;
		},
		&look);
	for (const auto &[slot, sound] : look.sound)
		set_slot_sound(slot, sound);

	for (const auto &[uuid, feed] : feeds) {
		OBSSourceAutoRelease source = obs_get_source_by_uuid(uuid.c_str());
		OBSDataAutoRelease link = source ? link_of(source) : OBSDataAutoRelease();
		if (!link)
			continue;
		OBSDataAutoRelease known = obs_data_get_obj(link, "choices");
		OBSDataAutoRelease choices = obs_data_create();
		if (known)
			obs_data_apply(choices, known);
		bool news = false;
		for (const Placed &placed :
		     placed_items(obs_scene_from_source(source), feed->overlay(), feed->layout())) {
			if (placed.part.rfind("slot/", 0) != 0)
				continue;
			OBSDataAutoRelease settings = obs_source_get_settings(obs_sceneitem_get_source(placed.item));
			const std::string choice = obs_data_get_string(settings, "source_uuid");
			const std::string slot =
				choice_key(placed.part.substr(strlen("slot/")), obs_data_get_string(settings, "slot"));
			if (choice == obs_data_get_string(choices, slot.c_str()))
				continue;
			obs_data_set_string(choices, slot.c_str(), choice.c_str());
			news = true;
		}
		if (news) {
			obs_data_set_obj(link, "choices", choices);
			save_link(source, link);
		}
	}
}

void notify()
{
	if (changed)
		changed();
}

void follow_all()
{
	if (!running)
		return;
	// Syncing can change the scene list, and with it this map.
	const auto now = feeds;
	for (const auto &[uuid, feed] : now) {
		OBSSourceAutoRelease source = obs_get_source_by_uuid(uuid.c_str());
		if (source)
			follow(source, *feed);
	}
	notify();
}

// Hold a feed for every Gleem scene of the collection.
void find_scenes()
{
	if (!running)
		return;
	std::map<std::string, std::shared_ptr<NativeFeed>> found;
	obs_enum_scenes(
		[](void *param, obs_source_t *scene) {
			OBSDataAutoRelease link = link_of(scene);
			if (link)
				(*static_cast<std::map<std::string, std::shared_ptr<NativeFeed>> *>(
					param))[obs_source_get_uuid(scene)] =
					NativeFeed::get(obs_data_get_string(link, "overlay_id"),
							obs_data_get_string(link, "layout"));
			return true;
		},
		&found);
	feeds.swap(found);
	follow_all();
}

void on_frontend_event(enum obs_frontend_event event, void *)
{
	switch (event) {
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
		running = true;
		find_scenes();
		break;
	case OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED:
		find_scenes();
		break;
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP:
	case OBS_FRONTEND_EVENT_EXIT:
		running = false;
		feeds.clear();
		release_slot_choices();
		notify();
		break;
	default:
		break;
	}
}

} // namespace

namespace native_scenes {

bool ready()
{
	return running;
}

void start()
{
	obs_frontend_add_event_callback(on_frontend_event, nullptr);
	timer = new QTimer();
	QObject::connect(timer, &QTimer::timeout, [] {
		if (running && !feeds.empty())
			look_after_slots();
	});
	timer->start(500);
	NativeFeed::set_changed_callback(
		[] { obs_queue_task(OBS_TASK_UI, [](void *) { follow_all(); }, nullptr, false); });
}

void stop()
{
	NativeFeed::set_changed_callback(nullptr);
	running = false;
	delete timer;
	timer = nullptr;
	changed = nullptr;
	feeds.clear();
	release_slot_choices();
}

std::string add(const std::string &overlay, const std::string &name, const std::string &layout)
{
	OBSSceneAutoRelease scene = obs_scene_create(free_name(name.empty() ? "Gleem" : name).c_str());
	if (!scene)
		return {};
	obs_source_t *source = obs_scene_get_source(scene);
	OBSDataAutoRelease link = obs_data_create();
	obs_data_set_string(link, "overlay_id", overlay.c_str());
	obs_data_set_string(link, "layout", layout.c_str());
	obs_data_set_bool(link, "linked", true);
	save_link(source, link);
	find_scenes();
	return obs_source_get_uuid(source);
}

std::vector<SceneRow> list()
{
	std::vector<SceneRow> rows;
	for (const auto &[uuid, feed] : feeds) {
		OBSSourceAutoRelease source = obs_get_source_by_uuid(uuid.c_str());
		if (!source)
			continue;
		OBSDataAutoRelease link = link_of(source);
		SceneRow row;
		row.uuid = uuid;
		row.name = obs_source_get_name(source);
		row.linked = link && obs_data_get_bool(link, "linked");
		row.overlay = feed->overlay();
		row.layout = feed->layout();
		row.waiting = feed->waiting() && !feed->scene();
		row.result = feed->result(row.error);
		if (link) {
			for (const Placed &placed :
			     placed_items(obs_scene_from_source(source), obs_data_get_string(link, "overlay_id"),
					  obs_data_get_string(link, "layout"))) {
				if (placed.part.rfind("slot/", 0) != 0)
					continue;
				obs_source_t *slot = obs_sceneitem_get_source(placed.item);
				OBSDataAutoRelease settings = obs_source_get_settings(slot);
				row.slots.push_back({obs_source_get_uuid(slot),
						     obs_data_get_string(settings, "slot_name"),
						     obs_data_get_string(settings, "slot"),
						     obs_data_get_string(settings, "source_uuid"),
						     obs_data_get_string(settings, "slot_id")});
			}
		}
		rows.push_back(std::move(row));
	}
	std::sort(rows.begin(), rows.end(), [](const SceneRow &a, const SceneRow &b) { return a.name < b.name; });
	return rows;
}

void set_linked(const std::string &scene, bool linked)
{
	OBSSourceAutoRelease source = obs_get_source_by_uuid(scene.c_str());
	OBSDataAutoRelease link = source ? link_of(source) : OBSDataAutoRelease();
	if (!link || obs_data_get_bool(link, "linked") == linked)
		return;
	obs_data_set_bool(link, "linked", linked);
	save_link(source, link);
	const auto feed = feeds.find(scene);
	if (linked && feed != feeds.end())
		follow(source, *feed->second, true);
	notify();
}

void update_now(const std::string &scene)
{
	const auto feed = feeds.find(scene);
	OBSSourceAutoRelease source = obs_get_source_by_uuid(scene.c_str());
	if (!source || feed == feeds.end())
		return;
	follow(source, *feed->second, true);
	feed->second->check_now();
}

void set_changed_callback(std::function<void()> callback)
{
	changed = std::move(callback);
}

} // namespace native_scenes
