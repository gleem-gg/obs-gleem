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

#include <obs.hpp>

#include <cstdint>
#include <string>
#include <vector>

inline constexpr const char *mosaic_source_id = "gleem_mosaic";

// Where one source is in the picture, in pixels.
struct MosaicCell {
	// The source's uuid.
	std::string id;
	int x = 0;
	int y = 0;
	int width = 0;
	int height = 0;

	bool operator==(const MosaicCell &other) const
	{
		return id == other.id && x == other.x && y == other.y && width == other.width && height == other.height;
	}
};

// A source that is wanted in the picture: how large it is drawn in the end,
// and how much larger it could be before there is no more to see.
struct MosaicWish {
	std::string id;
	double width = 0;
	double height = 0;
	double room = 1;
};

// Several sources side by side in one picture, so they take one encoder. Each
// keeps its shape, and all are as large as fits, up to twice what is needed for
// fine displays and zooming in.
std::vector<MosaicCell> arrange_mosaic(const std::vector<MosaicWish> &wishes, int width, int height);

void register_mosaic_source();

// A private source that shows them. What is in it counts as shown, so a camera
// turns on, but never as on air.
obs_source_t *create_mosaic(int width, int height);
void set_mosaic_cells(obs_source_t *mosaic, const std::vector<MosaicCell> &cells);
