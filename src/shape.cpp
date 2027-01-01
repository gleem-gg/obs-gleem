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

#include "shape.hpp"

#include <graphics/vec2.h>
#include <graphics/vec4.h>
#include <plugin-support.h>

#include <algorithm>

namespace {

gs_effect_t *effect = nullptr;
int effect_users = 0;

void set_vec2(const char *name, float x, float y)
{
	struct vec2 value;
	vec2_set(&value, x, y);
	gs_effect_set_vec2(gs_effect_get_param_by_name(effect, name), &value);
}

} // namespace

void Shape::fit_corners()
{
	const float w = static_cast<float>(width);
	const float h = static_cast<float>(height);
	float factor = 1.0f;
	auto fit_side = [&](float side, float sum) {
		if (sum > side && sum > 0.0f)
			factor = std::min(factor, side / sum);
	};
	fit_side(w, corners[0] + corners[1]);
	fit_side(w, corners[2] + corners[3]);
	fit_side(h, corners[0] + corners[3]);
	fit_side(h, corners[1] + corners[2]);
	for (float &corner : corners)
		corner *= factor;
}

ShapeEffect::ShapeEffect()
{
	obs_enter_graphics();
	if (effect_users++ == 0) {
		char *file = obs_module_file("shape.effect");
		char *error = nullptr;
		effect = file ? gs_effect_create_from_file(file, &error) : nullptr;
		if (!effect)
			obs_log(LOG_ERROR, "Could not load shape.effect: %s", error ? error : "the file is missing");
		bfree(error);
		bfree(file);
	}
	obs_leave_graphics();
}

ShapeEffect::~ShapeEffect()
{
	obs_enter_graphics();
	if (--effect_users == 0) {
		gs_effect_destroy(effect);
		effect = nullptr;
	}
	obs_leave_graphics();
}

Capture::~Capture()
{
	obs_enter_graphics();
	gs_texrender_destroy(target_);
	obs_leave_graphics();
}

gs_texture_t *Capture::of(obs_source_t *source)
{
	const uint64_t now = obs_get_video_frame_time();
	if (target_ && now == taken_at_ && source == taken_from_)
		return gs_texrender_get_texture(target_);
	const uint32_t width = obs_source_get_width(source);
	const uint32_t height = obs_source_get_height(source);
	if (!width || !height)
		return nullptr;
	if (!target_)
		target_ = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	gs_texrender_reset(target_);
	if (!gs_texrender_begin(target_, width, height))
		return nullptr;
	struct vec4 clear;
	vec4_zero(&clear);
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0.0f, static_cast<float>(width), 0.0f, static_cast<float>(height), -100.0f, 100.0f);
	// As OBS starts out; sources set what they need.
	const bool previous = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	gs_blend_state_push();
	gs_blend_function_separate(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA, GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	obs_source_video_render(source);
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(previous);
	gs_texrender_end(target_);
	taken_from_ = source;
	taken_at_ = now;
	return gs_texrender_get_texture(target_);
}

void draw_shape(const PageBlending &blending, gs_texture_t *texture, const Shape &shape)
{
	if (!effect || !shape.width || !shape.height)
		return;
	const float width = static_cast<float>(shape.width);
	const float height = static_cast<float>(shape.height);
	const float scale_x = width / static_cast<float>(gs_texture_get_width(texture));
	const float scale_y = height / static_cast<float>(gs_texture_get_height(texture));
	float part_x = 1.0f;
	float part_y = 1.0f;
	if (shape.fit != Shape::Fit::Fill) {
		const float scale = shape.fit == Shape::Fit::Contain ? std::min(scale_x, scale_y)
								     : std::max(scale_x, scale_y);
		part_x = scale_x / scale;
		part_y = scale_y / scale;
	}

	struct vec4 corners;
	vec4_set(&corners, shape.corners[0], shape.corners[1], shape.corners[2], shape.corners[3]);
	struct vec4 border_color;
	if (blending.linear())
		vec4_from_rgba_srgb(&border_color, shape.border_color | 0xFF000000u);
	else
		vec4_from_rgba(&border_color, shape.border_color | 0xFF000000u);
	blending.set_texture(gs_effect_get_param_by_name(effect, "image"), texture);
	gs_effect_set_vec4(gs_effect_get_param_by_name(effect, "corners"), &corners);
	gs_effect_set_vec4(gs_effect_get_param_by_name(effect, "border_color"), &border_color);
	gs_effect_set_float(gs_effect_get_param_by_name(effect, "border"), shape.border);
	gs_effect_set_float(gs_effect_get_param_by_name(effect, "opacity"), shape.opacity);
	set_vec2("size", width, height);
	set_vec2("uv_scale", part_x, part_y);
	set_vec2("uv_offset", (1.0f - part_x) / 2.0f, (1.0f - part_y) / 2.0f);
	set_vec2("uv_pixel", part_x / width, part_y / height);

	while (gs_effect_loop(effect, "Draw"))
		gs_draw_sprite(texture, 0, shape.width, shape.height);
}
