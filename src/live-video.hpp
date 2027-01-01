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

#include "mosaic-source.hpp"

#include <atomic>
#include <memory>
#include <string>
#include <vector>

struct IceServer {
	std::vector<std::string> urls;
	std::string username;
	std::string credential;
};

/**
 * Live video of some sources to one browser, straight to it where the network
 * allows. OBS draws them into one picture and encodes it once, on the graphics
 * card if it can. Separate from the stream and the recording. None of it may be
 * called on the graphics thread, and it blocks for up to a few seconds.
 */
class LiveVideo {
public:
	static constexpr int width = 1920;
	static constexpr int height = 1080;

	~LiveVideo();

	// Get ready and describe the connection, for the browser to answer.
	// Empty with `error` set when it cannot be.
	static std::unique_ptr<LiveVideo> offer(const std::vector<IceServer> &servers, const std::atomic<bool> &cancel,
						std::string &sdp, std::string &error);
	// False for an answer that makes no sense.
	bool answer(const std::string &sdp);

	// What is in the picture, and where. The browser is told.
	void show(const std::vector<MosaicCell> &cells);

	// To be called about once a second: starts once connected. False when it
	// is over, because the browser went away or never came.
	bool tick();
	bool started() const;

	// Once, before the plugin is unloaded.
	static void shut_down();

	struct Inner;

private:
	LiveVideo() = default;

	bool start_encoding();

	std::shared_ptr<Inner> inner_;
	std::vector<MosaicCell> cells_;
};

void register_live_output();
