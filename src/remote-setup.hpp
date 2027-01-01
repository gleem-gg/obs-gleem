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

#include "live-video.hpp"
#include "source-pictures.hpp"

#include <QJsonObject>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

/**
 * Lets the creator set up this OBS from the Overlay Editor on gleem.gg, once
 * they turned that on. The plugin asks gleem.gg for commands; nothing connects
 * to this computer. There are only the few commands below, and the names of
 * scenes and sources are only sent while the editor looks.
 */
class RemoteSetup {
public:
	enum class State { Off, Connecting, Connected, Failed };

	static RemoteSetup &instance();

	void start();
	void stop();

	State state() const;
	// The editor is open and looks at this OBS right now.
	bool editor_open() const;
	// The account or the switch changed.
	void wake();
	// Turn it off, and take this OBS out of the list on gleem.gg.
	void turn_off();
	// Pictures go to the editor right now.
	bool sending_pictures() const;

private:
	RemoteSetup() = default;

	// What the editor wants to see: the sources of a Gleem scene's slots, or
	// the scene itself.
	struct Wish {
		std::string scene;
		bool whole = false;

		bool operator==(const Wish &other) const { return scene == other.scene && whole == other.whole; }
	};

	void run();
	void run_pictures();
	void send_pictures(const Wish &wish, SourcePictures &pictures);
	void forget();
	// Talk to gleem.gg once. Returns how many seconds to wait.
	int sync();
	// What a scene's live video shows, and where in the picture.
	std::vector<MosaicCell> video_cells(const Wish &wish);
	QJsonObject start_video(const QJsonObject &payload);
	QJsonObject answer_video(const QJsonObject &payload);
	void look_after_video();

	// Whether it was a new one.
	bool answer(const QJsonObject &command);
	// Run something on OBS's UI thread and wait for it, unless OBS quits.
	std::optional<QJsonObject> on_ui(std::function<QJsonObject()> task);

	std::atomic<bool> stopping_{false};
	mutable std::mutex mutex_;
	std::condition_variable wake_;
	bool wake_now_ = false;
	bool forget_ = false;
	State state_ = State::Off;
	bool want_state_ = false;
	int failures_ = 0;
	std::string install_;
	// The last commands and their answers: gleem.gg repeats one until it has
	// its answer, and it must not run twice.
	std::vector<std::pair<std::string, std::string>> answered_;
	std::thread thread_;

	// Only on thread_.
	std::unique_ptr<LiveVideo> video_;
	std::string video_session_;
	Wish video_wish_;
	std::chrono::steady_clock::time_point editor_seen_;
	std::atomic<bool> video_running_{false};

	// Apart from the rest, so a slow upload holds up no command.
	std::optional<Wish> wish_;
	std::condition_variable wished_;
	bool sending_ = false;
	// Lower while the pictures of a round are large.
	int quality_ = 70;
	// What was sent last and when, so nothing is sent while nothing changes.
	std::map<std::string, size_t> sent_;
	std::chrono::steady_clock::time_point sent_at_;
	std::thread pictures_thread_;
};
