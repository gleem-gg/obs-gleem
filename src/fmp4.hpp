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

#include <string>
#include <vector>

// gleem.gg keeps a video's picture and sound apart, each as a header and
// pieces (fragmented MP4). Puts them into one MP4 file that plays with both.
// `sound` may be empty. Returns an empty string for anything unexpected.
// The header is the first of each list.
std::string join_fmp4(const std::vector<std::string> &picture, const std::vector<std::string> &sound);
