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

#include <string>
#include <vector>

// The cameras, games, windows and screens OBS can capture, for choosing one
// without its own windows. UI thread.

struct CaptureDevice {
	// Names the device for make_capture_settings(). Opaque to everyone else.
	std::string device;
	std::string name;
};

struct CaptureDevices {
	std::vector<CaptureDevice> devices;
	// The system asks which one, on this computer.
	bool on_computer = false;
	// This OBS has nothing for that.
	bool supported = false;
};

// What a slot of this kind ("camera", "game", "screen", "irl") can show.
CaptureDevices list_capture_devices(const std::string &slot);

// The kind of source and its settings for a device just listed; empty for one
// that is not in the list now. Without a device: the system asks.
struct CaptureChoice {
	std::string kind;
	OBSDataAutoRelease settings;
};
CaptureChoice capture_choice(const std::string &slot, const std::string &device);
