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

#include "source-pictures.hpp"

#include <graphics/vec4.h>
#include <obs-module.h>
#include <plugin-support.h>

#include <QBuffer>
#include <QImage>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

namespace {

struct Shot {
	std::string id;
	int width = 0;
	int height = 0;
	gs_stagesurf_t *stage = nullptr;
	QImage image;
};

// Draw a source small, and ask the graphics card for a copy. Graphics thread.
void draw(obs_source_t *source, uint32_t longest, Shot &shot)
{
	const uint32_t width = obs_source_get_width(source);
	const uint32_t height = obs_source_get_height(source);
	if (!width || !height)
		return;
	const double scale = std::min(1.0, static_cast<double>(longest) / std::max(width, height));
	shot.width = std::max(1, static_cast<int>(std::lround(width * scale)));
	shot.height = std::max(1, static_cast<int>(std::lround(height * scale)));

	gs_texrender_t *target = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	if (gs_texrender_begin(target, shot.width, shot.height)) {
		struct vec4 black;
		vec4_set(&black, 0.0f, 0.0f, 0.0f, 1.0f);
		gs_clear(GS_CLEAR_COLOR, &black, 0.0f, 0);
		gs_ortho(0.0f, static_cast<float>(width), 0.0f, static_cast<float>(height), -100.0f, 100.0f);
		gs_blend_state_push();
		gs_blend_function_separate(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA, GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
		obs_source_video_render(source);
		gs_blend_state_pop();
		gs_texrender_end(target);
		shot.stage = gs_stagesurface_create(shot.width, shot.height, GS_RGBA);
		if (shot.stage)
			gs_stage_texture(shot.stage, gs_texrender_get_texture(target));
	}
	gs_texrender_destroy(target);
}

void collect(Shot &shot)
{
	uint8_t *data = nullptr;
	uint32_t linesize = 0;
	if (shot.stage && gs_stagesurface_map(shot.stage, &data, &linesize)) {
		shot.image =
			QImage(data, shot.width, shot.height, static_cast<qsizetype>(linesize), QImage::Format_RGBX8888)
				.copy();
		gs_stagesurface_unmap(shot.stage);
	}
	gs_stagesurface_destroy(shot.stage);
	shot.stage = nullptr;
}

} // namespace

void SourcePictures::keep_awake(const std::vector<std::string> &ids)
{
	for (auto it = awake_.begin(); it != awake_.end();) {
		if (std::find(ids.begin(), ids.end(), it->first) != ids.end()) {
			++it;
			continue;
		}
		OBSSourceAutoRelease source = obs_weak_source_get_source(it->second);
		if (source)
			obs_source_dec_showing(source);
		it = awake_.erase(it);
	}
	for (const std::string &id : ids) {
		if (awake_.count(id))
			continue;
		OBSSourceAutoRelease source = obs_get_source_by_uuid(id.c_str());
		if (!source)
			continue;
		obs_source_inc_showing(source);
		awake_[id] = obs_source_get_weak_source(source);
	}
}

void SourcePictures::release()
{
	keep_awake({});
}

std::vector<SourcePicture> SourcePictures::take(const std::vector<std::string> &ids, uint32_t longest, int quality,
						const std::atomic<bool> &cancel)
{
	keep_awake(ids);

	std::vector<Shot> shots;
	for (const std::string &id : ids) {
		OBSSourceAutoRelease source = obs_get_source_by_uuid(id.c_str());
		if (!source || cancel)
			continue;
		Shot shot;
		shot.id = id;
		// One at a time, so OBS can draw its own frames in between.
		obs_enter_graphics();
		draw(source, longest, shot);
		obs_leave_graphics();
		if (shot.stage)
			shots.push_back(std::move(shot));
	}
	// By then the copies are there, and fetching them holds up nobody.
	if (!shots.empty())
		std::this_thread::sleep_for(std::chrono::milliseconds(40));
	obs_enter_graphics();
	for (Shot &shot : shots)
		collect(shot);
	obs_leave_graphics();

	std::vector<SourcePicture> pictures;
	for (const Shot &shot : shots) {
		QByteArray jpeg;
		QBuffer buffer(&jpeg);
		buffer.open(QIODevice::WriteOnly);
		if (shot.image.isNull() || !shot.image.save(&buffer, "JPG", quality)) {
			static std::atomic<bool> told{false};
			if (!shot.image.isNull() && !told.exchange(true))
				obs_log(LOG_WARNING, "This OBS cannot make JPEG pictures");
			continue;
		}
		pictures.push_back({shot.id, shot.width, shot.height, jpeg.toStdString()});
	}
	return pictures;
}
