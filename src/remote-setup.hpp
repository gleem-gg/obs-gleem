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

#include <QJsonObject>

#include <atomic>
#include <condition_variable>
#include <functional>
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

private:
	RemoteSetup() = default;

	void run();
	void forget();
	// Talk to gleem.gg once. Returns how many seconds to wait.
	int sync();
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
};
