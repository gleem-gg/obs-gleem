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

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// One layer of a published overlay, in canvas pixels.
struct NativeLayer {
	enum class Type { Picture, Page, Slot, Video };

	Type type = Type::Picture;
	double x = 0.0;
	double y = 0.0;
	double width = 0.0;
	double height = 0.0;

	// Picture and video: where the file is on this computer, empty for a
	// video that is still on its way.
	std::string key;
	std::string file;
	// Page: a secret, empty until gleem.gg answered.
	std::string url;
	// Video
	std::string video_url;
	std::string audio_url;
	bool loop = true;
	bool fill = false;
	// Slot
	std::string id;
	std::string name;
	std::string slot;
	double rotation = 0.0;
	// Slot and video
	double opacity = 1.0;
	bool contain = false;
	double corners[4] = {};
	double border_width = 0.0;
	uint32_t border_color = 0;
};

struct NativeScene {
	uint32_t width = 0;
	uint32_t height = 0;
	std::string name;
	// Changes with everything OBS has to follow, the secrets left out.
	std::string signature;
	// Back to front.
	std::vector<NativeLayer> layers;
};

/**
 * One layout of an overlay, kept up to date from gleem.gg for everything in
 * OBS that shows it. Pictures are on disk before a scene that needs them is
 * handed out, and the last scene is remembered, so OBS starts with it when
 * gleem.gg cannot be reached.
 */
class NativeFeed {
public:
	// The feed for a layout, shared while anyone holds it.
	static std::shared_ptr<NativeFeed> get(const std::string &overlay, const std::string &layout);

	NativeFeed(std::string overlay, std::string layout);
	~NativeFeed();

	NativeFeed(const NativeFeed &) = delete;
	NativeFeed &operator=(const NativeFeed &) = delete;

	const std::string &overlay() const { return overlay_; }
	const std::string &layout() const { return layout_; }

	// The newest complete scene, or null before there was one.
	std::shared_ptr<const NativeScene> scene() const;
	FetchResult result(std::string &error) const;
	bool waiting() const;

	// Called with every new scene, from the feed's thread, and once right
	// away if there is one. No call is under way after unsubscribe.
	using Callback = std::function<void(const std::shared_ptr<const NativeScene> &)>;
	void subscribe(void *owner, Callback callback);
	void unsubscribe(void *owner);

	// Someone watches it: look for changes more often.
	void add_viewer();
	void remove_viewer();
	void check_now();

	// While someone has the Overlay Editor open for this OBS, changes come
	// soon, also to scenes that are not shown.
	static void set_being_edited(bool edited);

	// Called, from a feed's thread, when any feed has news.
	static void set_changed_callback(std::function<void()> callback);

private:
	struct Failure {
		int count = 0;
		std::chrono::steady_clock::time_point retry_at{};
	};

	void run();
	void start_browser();
	bool take(const std::string &json, bool &pending, std::string &error);
	bool download(NativeLayer &layer, std::string &error);
	bool download_video(NativeLayer &layer, std::string &error);
	bool download_pieces(const std::string &url, std::vector<std::string> &pieces, size_t &bytes);
	void publish(std::shared_ptr<const NativeScene> scene);
	void load_saved();
	void save(const std::string &json);
	std::string saved_path() const;

	const std::string overlay_;
	const std::string layout_;

	mutable std::mutex mutex_;
	std::condition_variable wake_;
	std::atomic<bool> stopping_{false};
	bool check_now_ = false;
	int viewers_ = 0;
	bool waiting_ = true;
	FetchResult result_ = FetchResult::Ok;
	std::string error_;
	std::shared_ptr<const NativeScene> scene_;
	// With the page addresses, to notice a new one.
	std::string applied_;
	std::string saved_;
	// Videos that did not load, by key. The feed's thread only.
	std::map<std::string, Failure> failures_;

	std::mutex callbacks_mutex_;
	std::map<void *, Callback> callbacks_;
	std::thread thread_;
};
