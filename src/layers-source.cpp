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

#include "layers-source.hpp"

#include "native-dialog.hpp"
#include "native-feed.hpp"
#include "shape.hpp"
#include "source-common.hpp"

#include <graphics/vec4.h>
#include <obs-module.h>
#include <obs.hpp>
#include <plugin-support.h>
#include <util/platform.h>

#include <QImage>
#include <QString>

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <vector>

namespace {

constexpr const char *browser_id = "browser_source";

// A picture of the overlay, decoded off the graphics thread.
struct Picture {
	std::string file;
	QImage image;
	gs_texture_t *loaded = nullptr;

	explicit Picture(const std::string &path)
		: file(path),
		  image(QImage(QString::fromStdString(path)).convertToFormat(QImage::Format_RGBA8888_Premultiplied))
	{
		if (image.isNull()) {
			obs_log(LOG_WARNING, "Could not read a picture of an overlay");
			// Loaded again the next time it is needed.
			os_unlink(path.c_str());
		}
	}
	~Picture()
	{
		obs_enter_graphics();
		gs_texture_destroy(loaded);
		obs_leave_graphics();
	}
	Picture(const Picture &) = delete;
	Picture &operator=(const Picture &) = delete;

	gs_texture_t *texture()
	{
		if (!loaded && !image.isNull()) {
			const uint8_t *data = image.constBits();
			loaded = gs_texture_create(static_cast<uint32_t>(image.width()),
						   static_cast<uint32_t>(image.height()), GS_RGBA, 1, &data, 0);
			image = QImage();
		}
		return loaded;
	}
};

// A source of OBS's own that plays a part of the overlay: a page of live
// content in a Browser Source, or a video in a Media Source.
struct Player {
	obs_source_t *parent;
	obs_source_t *child = nullptr;
	std::unique_ptr<AudioForwarder> audio;
	Capture picture;
	// What it was made from, to keep it while that stays the same.
	std::string made_from;
	bool attached = false;

	Player(obs_source_t *source, const char *kind, obs_data_t *settings, const std::string &from)
		: parent(source),
		  made_from(from)
	{
		const std::string name = std::string(obs_source_get_name(source)) + " (Gleem)";
		child = obs_source_create_private(kind, name.c_str(), settings);
		if (!child)
			return;
		audio = std::make_unique<AudioForwarder>(child, parent);
	}
	// From now on it is shown whenever the parent is.
	void attach()
	{
		if (!attached)
			attached = obs_source_add_active_child(parent, child);
	}
	~Player()
	{
		audio.reset();
		if (attached)
			obs_source_remove_active_child(parent, child);
		obs_source_release(child);
	}
	Player(const Player &) = delete;
	Player &operator=(const Player &) = delete;
};

OBSDataAutoRelease page_settings(const NativeLayer &layer)
{
	OBSDataAutoRelease settings = obs_data_create();
	obs_data_set_string(settings, "url", layer.url.c_str());
	obs_data_set_string(settings, "css", "");
	obs_data_set_int(settings, "width", static_cast<long long>(layer.width));
	obs_data_set_int(settings, "height", static_cast<long long>(layer.height));
	obs_data_set_bool(settings, "reroute_audio", true);
	return settings;
}

OBSDataAutoRelease video_settings(const NativeLayer &layer)
{
	OBSDataAutoRelease settings = obs_data_create();
	obs_data_set_bool(settings, "is_local_file", true);
	obs_data_set_string(settings, "local_file", layer.file.c_str());
	obs_data_set_bool(settings, "looping", layer.loop);
	obs_data_set_bool(settings, "hw_decode", true);
	// As on a page, it plays on out of sight, and ends on its last picture.
	obs_data_set_bool(settings, "restart_on_activate", false);
	obs_data_set_bool(settings, "close_when_inactive", false);
	obs_data_set_bool(settings, "clear_on_media_end", false);
	obs_data_set_bool(settings, "log_changes", false);
	return settings;
}

Shape video_shape(const NativeLayer &layer)
{
	Shape shape;
	shape.width = static_cast<uint32_t>(layer.width + 0.5);
	shape.height = static_cast<uint32_t>(layer.height + 0.5);
	shape.fit = layer.fill ? Shape::Fit::Fill : layer.contain ? Shape::Fit::Contain : Shape::Fit::Cover;
	shape.opacity = static_cast<float>(layer.opacity);
	for (int i = 0; i < 4; i++)
		shape.corners[i] = static_cast<float>(layer.corners[i]);
	shape.fit_corners();
	return shape;
}

struct Item {
	std::shared_ptr<Picture> picture;
	std::shared_ptr<Player> player;
	// Of a video; a page is drawn as it is.
	bool video = false;
	Shape shape;
	float x = 0.0f;
	float y = 0.0f;
};

struct Content {
	uint32_t width = 0;
	uint32_t height = 0;
	// What the items cover together.
	float left = 0.0f;
	float top = 0.0f;
	uint32_t box_width = 0;
	uint32_t box_height = 0;
	bool live = false;
	std::vector<Item> items;
};

/**
 * Everything of an overlay between two slots, or below the first or above
 * the last one. Which part is named by the slot under it, which stays the
 * same when the overlay is published again.
 */
struct LayersSource {
	obs_source_t *source = nullptr;
	std::string above;
	std::shared_ptr<NativeFeed> feed;

	std::mutex mutex;
	std::shared_ptr<Content> content;

	// Graphics thread.
	// Not held: an old page must go even while nothing is drawn.
	std::weak_ptr<Content> composed_from;
	gs_texrender_t *composed = nullptr;
	ShapeEffect effect;

	std::shared_ptr<Content> current()
	{
		std::lock_guard lock(mutex);
		return content;
	}

	// The one that already plays this, or a new one.
	std::shared_ptr<Player> player(const Content *before, const Content &next, const char *kind,
				       obs_data_t *settings)
	{
		const std::string from = obs_data_get_json(settings);
		for (const Item &known : before ? before->items : std::vector<Item>()) {
			if (known.player && known.player->made_from == from &&
			    std::none_of(next.items.begin(), next.items.end(),
					 [&](const Item &taken) { return taken.player == known.player; }))
				return known.player;
		}
		return std::make_shared<Player>(source, kind, settings, from);
	}

	// Build what a new scene shows here, keeping what stays the same, so a
	// page that did not change goes on without loading again.
	void take(const NativeScene &scene)
	{
		const std::shared_ptr<Content> before = current();
		auto next = std::make_shared<Content>();
		next->width = scene.width;
		next->height = scene.height;
		double left = scene.width;
		double top = scene.height;
		double right = 0.0;
		double bottom = 0.0;
		std::string under;
		for (const NativeLayer &layer : scene.layers) {
			if (layer.type == NativeLayer::Type::Slot) {
				under = layer.id;
				continue;
			}
			if (under != above)
				continue;
			Item item;
			item.x = static_cast<float>(layer.x);
			item.y = static_cast<float>(layer.y);
			if (layer.type == NativeLayer::Type::Picture) {
				if (layer.file.empty())
					continue;
				for (const Item &known : before ? before->items : std::vector<Item>())
					if (known.picture && known.picture->file == layer.file)
						item.picture = known.picture;
				if (!item.picture)
					item.picture = std::make_shared<Picture>(layer.file);
			} else {
				// A page remembered from last time has no address, and a
				// video may still be on its way.
				item.video = layer.type == NativeLayer::Type::Video;
				if (item.video ? layer.file.empty() : layer.url.empty())
					continue;
				if (item.video) {
					item.shape = video_shape(layer);
					item.player =
						player(before.get(), *next, "ffmpeg_source", video_settings(layer));
				} else {
					item.player = player(before.get(), *next, browser_id, page_settings(layer));
				}
				if (!item.player->child)
					continue;
				next->live = true;
			}
			left = std::min(left, layer.x);
			top = std::min(top, layer.y);
			right = std::max(right, layer.x + layer.width);
			bottom = std::max(bottom, layer.y + layer.height);
			next->items.push_back(std::move(item));
		}
		if (!next->items.empty()) {
			next->left = static_cast<float>(left);
			next->top = static_cast<float>(top);
			next->box_width = static_cast<uint32_t>(std::ceil(right - left));
			next->box_height = static_cast<uint32_t>(std::ceil(bottom - top));
		}
		// Last, and right before they are listed: a scene that is switched
		// to in between would leave them asleep.
		for (const Item &item : next->items)
			if (item.player)
				item.player->attach();
		{
			std::lock_guard lock(mutex);
			content = next;
		}
		// Only content that can make a sound belongs in the mixer.
		obs_source_set_audio_active(source, next->live);
	}
};

const char *get_name(void *)
{
	return obs_module_text("Gleem.Layers.Name");
}

void *create(obs_data_t *settings, obs_source_t *source)
{
	auto *s = new LayersSource();
	s->source = source;
	s->above = obs_data_get_string(settings, "above");
	obs_source_set_audio_active(source, false);
	const std::string overlay = obs_data_get_string(settings, "overlay_id");
	if (!overlay.empty()) {
		s->feed = NativeFeed::get(overlay, obs_data_get_string(settings, "layout"));
		s->feed->subscribe(s, [s](const std::shared_ptr<const NativeScene> &scene) { s->take(*scene); });
	}
	return s;
}

void destroy(void *data)
{
	auto *s = static_cast<LayersSource *>(data);
	if (s->feed)
		s->feed->unsubscribe(s);
	s->feed.reset();
	s->composed_from.reset();
	s->content.reset();
	obs_enter_graphics();
	gs_texrender_destroy(s->composed);
	obs_leave_graphics();
	delete s;
}

void show(void *data)
{
	auto *s = static_cast<LayersSource *>(data);
	if (s->feed)
		s->feed->add_viewer();
}

void hide(void *data)
{
	auto *s = static_cast<LayersSource *>(data);
	if (s->feed)
		s->feed->remove_viewer();
}

uint32_t get_width(void *data)
{
	const std::shared_ptr<Content> content = static_cast<LayersSource *>(data)->current();
	return content ? content->width : 0;
}

uint32_t get_height(void *data)
{
	const std::shared_ptr<Content> content = static_cast<LayersSource *>(data)->current();
	return content ? content->height : 0;
}

// A page alone on an empty texture comes out as its own pixels, ready to be
// mixed as in a page.
gs_texture_t *texture_of(const Item &item)
{
	return item.picture ? item.picture->texture() : item.player->picture.of(item.player->child);
}

void draw(const PageBlending &blending, const Item &item, gs_texture_t *texture, float x, float y)
{
	if (item.video) {
		gs_matrix_push();
		gs_matrix_translate3f(x, y, 0.0f);
		draw_shape(blending, texture, item.shape);
		gs_matrix_pop();
		return;
	}
	gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	blending.set_texture(gs_effect_get_param_by_name(effect, "image"), texture);
	gs_matrix_push();
	gs_matrix_translate3f(x, y, 0.0f);
	while (gs_effect_loop(effect, "Draw"))
		gs_draw_sprite(texture, 0, 0, 0);
	gs_matrix_pop();
}

void draw_items(const PageBlending &blending, const Content &content)
{
	for (const Item &item : content.items)
		if (gs_texture_t *texture = texture_of(item))
			draw(blending, item, texture, item.x, item.y);
}

// Several layers as one picture, made again only while something in it moves.
gs_texture_t *compose(LayersSource *s, const std::shared_ptr<Content> &content)
{
	if (s->composed && s->composed_from.lock() == content && !content->live)
		return gs_texrender_get_texture(s->composed);

	if (!s->composed)
		s->composed = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	gs_texrender_reset(s->composed);
	if (!gs_texrender_begin(s->composed, content->box_width, content->box_height))
		return nullptr;
	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(content->left, content->left + static_cast<float>(content->box_width), content->top,
		 content->top + static_cast<float>(content->box_height), -100.0f, 100.0f);
	draw_items(PageBlending(), *content);
	gs_texrender_end(s->composed);
	s->composed_from = content;
	return gs_texrender_get_texture(s->composed);
}

void video_render(void *data, gs_effect_t *)
{
	auto *s = static_cast<LayersSource *>(data);
	const std::shared_ptr<Content> content = s->current();
	if (!content || content->items.empty() || !content->box_width || !content->box_height)
		return;

	const PageBlending blending;
	// Mixed in one go they look right also where OBS mixes differently, and
	// still pictures only have to be mixed once. Anything else goes straight
	// to the canvas.
	if (content->items.size() > 1 && (blending.linear() || !content->live)) {
		if (gs_texture_t *texture = compose(s, content))
			draw(blending, Item(), texture, content->left, content->top);
		return;
	}
	draw_items(blending, *content);
}

void enum_active_sources(void *data, obs_source_enum_proc_t callback, void *param)
{
	auto *s = static_cast<LayersSource *>(data);
	const std::shared_ptr<Content> content = s->current();
	if (!content)
		return;
	for (const Item &item : content->items)
		if (item.player)
			callback(s->source, item.player->child, param);
}

bool open_dialog_clicked(obs_properties_t *, obs_property_t *, void *)
{
	show_native_dialog();
	return false;
}

obs_properties_t *get_properties(void *data)
{
	auto *s = static_cast<LayersSource *>(data);
	obs_properties_t *props = obs_properties_create();
	add_info(props, "hint", "", obs_module_text(s && s->feed ? "Gleem.Layers.Hint" : "Gleem.Layers.Alone"));
	obs_properties_add_button2(props, "open_dialog", obs_module_text("Gleem.Native.Open"), open_dialog_clicked, s);
	return props;
}

} // namespace

void register_layers_source()
{
	struct obs_source_info info = {};
	info.id = layers_source_id;
	info.type = OBS_SOURCE_TYPE_INPUT;
	// Only useful inside a Gleem scene, so not in the list of sources to add.
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_DO_NOT_DUPLICATE |
			    OBS_SOURCE_SRGB | OBS_SOURCE_CAP_DISABLED;
	info.icon_type = OBS_ICON_TYPE_IMAGE;
	info.get_name = get_name;
	info.create = create;
	info.destroy = destroy;
	info.get_properties = get_properties;
	info.get_width = get_width;
	info.get_height = get_height;
	info.show = show;
	info.hide = hide;
	info.video_render = video_render;
	info.enum_active_sources = enum_active_sources;
	obs_register_source(&info);
}
