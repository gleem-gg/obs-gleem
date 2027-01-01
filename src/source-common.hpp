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

#include <obs-module.h>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class GleemAccount;

/**
 * Hands the audio of a wrapped private source to the source that wraps it, so
 * the mixer, filters and monitoring see it there. It goes through a thread of
 * its own: the child calls back while holding its filter and audio locks, and
 * the graphics thread takes the wrapper's filter lock and then the child's
 * (get_width), so outputting from inside the callback deadlocks OBS.
 */
class AudioForwarder {
public:
	AudioForwarder(obs_source_t *child, obs_source_t *target);
	~AudioForwarder();

	AudioForwarder(const AudioForwarder &) = delete;
	AudioForwarder &operator=(const AudioForwarder &) = delete;

private:
	struct Chunk {
		std::vector<float> planes[MAX_AUDIO_CHANNELS];
		uint32_t frames = 0;
		uint64_t timestamp = 0;
	};

	static void receive(void *param, obs_source_t *, const struct audio_data *data, bool muted);
	void run();

	obs_source_t *child_;
	obs_source_t *target_;
	std::mutex mutex_;
	std::condition_variable wake_;
	std::deque<Chunk> queue_;
	bool stopping_ = false;
	std::thread thread_;
};

// A read-only row in a source's properties: `label` on the left, `value` beside it.
obs_property_t *add_info(obs_properties_t *props, const char *name, const char *label, const std::string &value,
			 enum obs_text_info_type type = OBS_TEXT_INFO_NORMAL);

// Who is signed in, and the button to sign in or manage the account.
obs_properties_t *account_group(GleemAccount &account);

// Let an open properties window of this source show its new state. Safe from
// any thread.
void refresh_source_properties(obs_source_t *source);

// The same for every Gleem source, e.g. after signing in or when a list from
// gleem.gg changed. Safe from any thread.
void refresh_gleem_properties();

/**
 * Draws premultiplied colors the way a web page mixes them, in plain sRGB, so
 * see-through parts of an overlay look as they do in the editor; OBS would
 * mix them in linear light. On an HDR canvas there is no such way, and it is
 * OBS's mixing after all. Graphics thread.
 */
class PageBlending {
public:
	PageBlending();
	~PageBlending();
	PageBlending(const PageBlending &) = delete;
	PageBlending &operator=(const PageBlending &) = delete;

	bool linear() const { return linear_; }
	void set_texture(gs_eparam_t *image, gs_texture_t *texture) const;

private:
	bool linear_;
	bool previous_;
};
