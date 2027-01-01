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

#include "irl-device.hpp"

#include <chrono>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

enum class Control { Start, Stop, Restart, Bitrate };

// The last thing someone asked of an IRL Sidekick, and what became of it.
struct ControlState {
	enum class Phase {
		Sending,
		// Accepted by gleem.gg; the IRL Sidekick has not shown it yet.
		Waiting,
		Worked,
		// A bitrate for a device that is offline: applied once it is back.
		Later,
		Failed,
		DeviceOffline,
		MissingScope,
		// The request broke off, so it may have arrived.
		NoReply,
		// Accepted, but the IRL Sidekick never showed it.
		NotConfirmed,
	};

	Control control = Control::Start;
	Phase phase = Phase::Sending;
	std::string error;

	bool busy() const { return phase == Phase::Sending || phase == Phase::Waiting; }
};

/**
 * Starts, stops and restarts an IRL Sidekick's stream and moves its bitrate
 * window. gleem.gg only says that it passed a command on and has no way to ask
 * for the outcome, so that is read from what the device reports afterwards.
 *
 * For the UI thread; the requests run on their own.
 */
class SidekickControls {
public:
	static SidekickControls &instance();
	// After the account's shutdown, which ends a request on its way.
	void shutdown();

	// One request at a time; ignored while another is being sent.
	void run(const IrlDevice &device, Control control, int min_kbps = 0, int max_kbps = 0);
	bool sending() const;
	// Whether any device still has to show a command's effect.
	bool waiting() const;
	// Looks at the latest answer first. Empty again a while after the outcome.
	std::optional<ControlState> state(const std::string &uuid);

private:
	struct Entry {
		ControlState state;
		// How the stream was before.
		std::string state_before;
		std::string sid_before;
		std::chrono::steady_clock::time_point sent_at;
		// When it last was not decided yet.
		std::chrono::steady_clock::time_point busy_at;
	};

	SidekickControls() = default;
	void send(const std::string &uuid, Control control, const std::string &body);
	static void observe(Entry &entry, const std::string &uuid);

	mutable std::mutex mutex_;
	std::map<std::string, Entry> entries_;
	bool sending_ = false;
	std::thread thread_;
};
