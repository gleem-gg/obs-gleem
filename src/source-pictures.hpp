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

#include <atomic>
#include <map>
#include <string>
#include <vector>

struct SourcePicture {
	std::string id;
	int width = 0;
	int height = 0;
	std::string jpeg;
};

/**
 * Small pictures of sources as they look right now, by uuid. A source that is
 * in no visible scene is kept awake meanwhile, or a camera would stay dark.
 * One thread at a time, and not the UI or graphics thread.
 */
class SourcePictures {
public:
	~SourcePictures() { release(); }

	// Sources without a picture, or that are gone, are left out. The first
	// call for a source may be too early for it.
	std::vector<SourcePicture> take(const std::vector<std::string> &ids, uint32_t longest, int quality,
					const std::atomic<bool> &cancel);

	// Let all of them sleep again.
	void release();

private:
	void keep_awake(const std::vector<std::string> &ids);

	std::map<std::string, OBSWeakSourceAutoRelease> awake_;
};
