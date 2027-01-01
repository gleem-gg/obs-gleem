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

#include "source-common.hpp"

#include <obs-module.h>

// How a slot or a video looks in its place: what part of the picture shows,
// and the edge around it.
struct Shape {
	enum class Fit { Cover, Contain, Fill };

	uint32_t width = 0;
	uint32_t height = 0;
	Fit fit = Fit::Cover;
	// Top left, top right, bottom right, bottom left.
	float corners[4] = {};
	float border = 0.0f;
	uint32_t border_color = 0;
	float opacity = 1.0f;

	// As in CSS: corners that do not fit next to each other shrink together.
	void fit_corners();
};

// Keeps the shader loaded.
class ShapeEffect {
public:
	ShapeEffect();
	~ShapeEffect();
	ShapeEffect(const ShapeEffect &) = delete;
	ShapeEffect &operator=(const ShapeEffect &) = delete;
};

// A source's picture on its own, to be drawn with something else than OBS's
// shaders. Taken once per frame, however often it is shown in one.
class Capture {
public:
	Capture() = default;
	~Capture();
	Capture(const Capture &) = delete;
	Capture &operator=(const Capture &) = delete;

	// Null while the source has no picture. Graphics thread.
	gs_texture_t *of(obs_source_t *source);

private:
	gs_texrender_t *target_ = nullptr;
	obs_source_t *taken_from_ = nullptr;
	uint64_t taken_at_ = 0;
};

// Draws a texture in a shape. Graphics thread, with a ShapeEffect around.
void draw_shape(const PageBlending &blending, gs_texture_t *texture, const Shape &shape);
