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

#include "gleem-account.hpp"

#include <obs.hpp>

#include <functional>
#include <string>
#include <vector>

/**
 * Overlays from gleem.gg as OBS scenes. A Gleem scene is an ordinary scene
 * that remembers its overlay; publishing on gleem.gg updates Gleem's own
 * items in it and leaves everything else alone. All of this runs on the UI
 * thread.
 */
namespace native_scenes {

struct SlotRow {
	// The slot's source and what it shows, by uuid.
	std::string uuid;
	std::string name;
	std::string kind;
	std::string choice;
	// The slot in the overlay.
	std::string id;
};

struct SceneRow {
	std::string uuid;
	std::string name;
	std::string overlay;
	std::string layout;
	bool linked = true;
	// Nothing came from gleem.gg yet.
	bool waiting = false;
	FetchResult result = FetchResult::Ok;
	std::string error;
	std::vector<SlotRow> slots;
};

// Whether a scene collection is open right now; else nothing may be changed.
bool ready();

void start();
void stop();

// Make a scene for an overlay; it fills as soon as gleem.gg has answered.
// Returns its uuid.
std::string add(const std::string &overlay, const std::string &name, const std::string &layout);

std::vector<SceneRow> list();

// Move items along when the overlay changes, or leave them where they are.
void set_linked(const std::string &scene, bool linked);

// Fetch again, and put every Gleem item back in its place.
void update_now(const std::string &scene);

// Called when list() may have changed.
void set_changed_callback(std::function<void()> callback);

} // namespace native_scenes
