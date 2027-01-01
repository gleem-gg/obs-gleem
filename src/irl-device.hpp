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

#include <optional>
#include <string>
#include <vector>

// One modem or network a Sidekick sends over. Zero where nothing was measured.
struct IrlLink {
	std::string iface;
	bool live = false;
	double rtt_ms = 0;
	double loss_pct = 0;
	double bitrate_bps = 0;
};

struct IrlStream {
	// starting, live, stopping or error.
	std::string state;
	// The ingest session, new for every start.
	std::string sid;
	std::string error;
	// gleem.gg's verdict on the stream. Empty when the answer has none.
	std::optional<bool> healthy;
	bool encoder_connected = false;
	double rtt_ms = 0;
	double bitrate_bps = 0;
	std::vector<IrlLink> links;
};

struct IrlDevice {
	std::string uuid;
	std::string name;
	bool online = false;
	// Ingest is receiving the stream, so there is something to pull.
	bool publishing = false;

	// The answer said whether the device is online and what it streams.
	// Without that, an absent stream does not mean that it stopped.
	bool complete = false;
	// Empty while the device is offline or does not stream.
	std::optional<IrlStream> stream;
	// The bitrate window, zero when there is none.
	int min_kbps = 0;
	int max_kbps = 0;
};

// The devices in an answer of GET /api/v1/irl/devices. False when it is not
// one. Uses Qt's JSON, as obs_data drops nulls and so cannot tell "does not
// stream" from "did not say".
bool parse_irl_devices(const std::string &body, std::vector<IrlDevice> &devices);
