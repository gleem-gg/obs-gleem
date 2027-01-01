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

#include "mosaic-source.hpp"

#include <obs-module.h>

#include <algorithm>
#include <cmath>
#include <mutex>

namespace {

// Keeps the edge of one picture out of its neighbour when it is scaled.
constexpr int gap = 4;

int even(double value)
{
	return std::max(2, static_cast<int>(value / 2.0) * 2);
}

struct Mosaic {
	struct Shown {
		MosaicCell cell;
		obs_source_t *source;
	};
	// Not held on to: a scene collection that closes must get rid of them.
	struct Kept {
		MosaicCell cell;
		obs_weak_source_t *source;
	};

	obs_source_t *self = nullptr;
	uint32_t width = 0;
	uint32_t height = 0;
	std::mutex mutex;
	std::vector<Kept> shown;

	std::vector<Shown> take()
	{
		std::lock_guard lock(mutex);
		std::vector<Shown> copy;
		for (const Kept &one : shown)
			if (obs_source_t *source = obs_weak_source_get_source(one.source))
				copy.push_back({one.cell, source});
		return copy;
	}

	void set(const std::vector<MosaicCell> &cells)
	{
		std::vector<Kept> next;
		for (const MosaicCell &cell : cells) {
			obs_source_t *source = obs_get_source_by_uuid(cell.id.c_str());
			if (source && obs_source_add_active_child(self, source))
				next.push_back({cell, obs_source_get_weak_source(source)});
			obs_source_release(source);
		}
		{
			std::lock_guard lock(mutex);
			shown.swap(next);
		}
		for (const Kept &old : next) {
			if (obs_source_t *source = obs_weak_source_get_source(old.source)) {
				obs_source_remove_active_child(self, source);
				obs_source_release(source);
			}
			obs_weak_source_release(old.source);
		}
	}
};

void render(void *data, gs_effect_t *)
{
	for (const Mosaic::Shown &one : static_cast<Mosaic *>(data)->take()) {
		const uint32_t width = obs_source_get_width(one.source);
		const uint32_t height = obs_source_get_height(one.source);
		if (width && height) {
			gs_matrix_push();
			gs_matrix_translate3f(static_cast<float>(one.cell.x), static_cast<float>(one.cell.y), 0.0f);
			gs_matrix_scale3f(static_cast<float>(one.cell.width) / static_cast<float>(width),
					  static_cast<float>(one.cell.height) / static_cast<float>(height), 1.0f);
			obs_source_video_render(one.source);
			gs_matrix_pop();
		}
		obs_source_release(one.source);
	}
}

} // namespace

std::vector<MosaicCell> arrange_mosaic(const std::vector<MosaicWish> &wishes, int width, int height)
{
	// Rows of similar height waste the least.
	std::vector<MosaicWish> sorted;
	for (const MosaicWish &wish : wishes)
		if (wish.width >= 1 && wish.height >= 1)
			sorted.push_back(wish);
	std::stable_sort(sorted.begin(), sorted.end(),
			 [](const MosaicWish &a, const MosaicWish &b) { return a.height > b.height; });

	for (double scale = 2.0; scale > 0.02; scale *= 0.96) {
		std::vector<MosaicCell> cells;
		int x = 0;
		int y = 0;
		int row = 0;
		bool fits = true;
		for (const MosaicWish &wish : sorted) {
			const double own = std::min(scale, std::max(1.0, wish.room));
			const int w = even(wish.width * own);
			const int h = even(wish.height * own);
			if (x > 0 && x + w > width) {
				y += row + gap;
				x = 0;
				row = 0;
			}
			fits = fits && w <= width && y + h <= height;
			cells.push_back({wish.id, x, y, w, h});
			x += w + gap;
			row = std::max(row, h);
		}
		if (fits)
			return cells;
	}
	return {};
}

void register_mosaic_source()
{
	struct obs_source_info info = {};
	info.id = mosaic_source_id;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_CAP_DISABLED |
			    OBS_SOURCE_DO_NOT_DUPLICATE;
	info.get_name = [](void *) {
		return obs_module_text("Gleem.Layers.Name");
	};
	info.create = [](obs_data_t *settings, obs_source_t *source) -> void * {
		auto *m = new Mosaic();
		m->self = source;
		m->width = static_cast<uint32_t>(obs_data_get_int(settings, "width"));
		m->height = static_cast<uint32_t>(obs_data_get_int(settings, "height"));
		return m;
	};
	info.destroy = [](void *data) {
		auto *m = static_cast<Mosaic *>(data);
		m->set({});
		delete m;
	};
	info.get_width = [](void *data) {
		return static_cast<Mosaic *>(data)->width;
	};
	info.get_height = [](void *data) {
		return static_cast<Mosaic *>(data)->height;
	};
	info.video_render = render;
	info.enum_active_sources = [](void *data, obs_source_enum_proc_t callback, void *param) {
		auto *m = static_cast<Mosaic *>(data);
		for (const Mosaic::Shown &one : m->take()) {
			callback(m->self, one.source, param);
			obs_source_release(one.source);
		}
	};
	obs_register_source(&info);
}

obs_source_t *create_mosaic(int width, int height)
{
	OBSDataAutoRelease settings = obs_data_create();
	obs_data_set_int(settings, "width", width);
	obs_data_set_int(settings, "height", height);
	return obs_source_create_private(mosaic_source_id, "Gleem live video", settings);
}

void set_mosaic_cells(obs_source_t *mosaic, const std::vector<MosaicCell> &cells)
{
	static_cast<Mosaic *>(obs_obj_get_data(mosaic))->set(cells);
}
