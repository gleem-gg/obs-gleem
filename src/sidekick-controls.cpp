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

#include "sidekick-controls.hpp"

#include "gleem-account.hpp"

#include <plugin-support.h>

#include <obs-module.h>

#include <QJsonDocument>
#include <QJsonObject>

namespace {

using Phase = ControlState::Phase;

// gleem.gg drops a command nobody ran after a minute; then the device has to
// report once more.
constexpr auto confirm_within = std::chrono::seconds(75);
// An old outcome would soon contradict how the stream is doing.
constexpr auto outcome_shown = std::chrono::seconds(60);

QJsonObject parse(const std::string &body)
{
	return QJsonDocument::fromJson(QByteArray::fromStdString(body)).object();
}

std::string text(const QJsonObject &object, const char *key)
{
	return object.value(QLatin1String(key)).toString().toStdString();
}

const char *control_name(Control control)
{
	switch (control) {
	case Control::Start:
		return "start";
	case Control::Stop:
		return "stop";
	case Control::Restart:
		return "restart";
	default:
		return "bitrate";
	}
}

} // namespace

SidekickControls &SidekickControls::instance()
{
	static SidekickControls controls;
	return controls;
}

void SidekickControls::shutdown()
{
	if (thread_.joinable())
		thread_.join();
}

void SidekickControls::run(const IrlDevice &device, Control control, int min_kbps, int max_kbps)
{
	QJsonObject body;
	switch (control) {
	case Control::Start:
		body["kind"] = "stream.start";
		break;
	case Control::Stop:
		body["kind"] = "stream.stop";
		break;
	case Control::Restart:
		body["kind"] = "restart";
		body["target"] = "stream";
		break;
	case Control::Bitrate:
		body["min_kbps"] = min_kbps;
		body["max_kbps"] = max_kbps;
		break;
	}

	{
		std::lock_guard lock(mutex_);
		if (sending_)
			return;
		sending_ = true;
		Entry &entry = entries_[device.uuid];
		entry = Entry();
		entry.busy_at = std::chrono::steady_clock::now();
		entry.state.control = control;
		if (device.stream) {
			entry.state_before = device.stream->state;
			entry.sid_before = device.stream->sid;
		}
	}
	// The last one is done, or sending_ would be set.
	if (thread_.joinable())
		thread_.join();
	thread_ = std::thread(&SidekickControls::send, this, device.uuid, control,
			      QJsonDocument(body).toJson(QJsonDocument::Compact).toStdString());
}

void SidekickControls::send(const std::string &uuid, Control control, const std::string &body)
{
	const bool bitrate = control == Control::Bitrate;
	const HttpResponse response = GleemAccount::instance().control_device(uuid, bitrate ? "PUT" : "POST",
									      bitrate ? "/bitrate" : "/commands", body);

	const QJsonObject answer = parse(response.body);
	const QJsonObject error = answer.value(QLatin1String("error")).toObject();
	const std::string code = text(error, "code");

	Phase phase = Phase::Failed;
	std::string message = text(error, "message");
	if (response.transport_failed()) {
		phase = Phase::NoReply;
		message = response.error;
	} else if (response.status == 200 || response.status == 202) {
		const std::string status =
			text(bitrate ? answer.value(QLatin1String("command")).toObject() : answer, "status");
		if (status == "failed" || status == "expired")
			phase = Phase::Failed;
		else if (bitrate)
			phase = text(answer, "delivery") == "next_heartbeat" ? Phase::Later : Phase::Worked;
		else
			phase = Phase::Waiting;
	} else if (code == "device_offline") {
		phase = Phase::DeviceOffline;
	} else if (code == "insufficient_scope") {
		phase = Phase::MissingScope;
	} else if (message.empty()) {
		message = "HTTP " + std::to_string(response.status);
	}
	obs_log(LOG_INFO, "IRL Sidekick control '%s': HTTP %ld %s", control_name(control), response.status,
		code.c_str());

	std::lock_guard lock(mutex_);
	sending_ = false;
	Entry &entry = entries_[uuid];
	entry.sent_at = std::chrono::steady_clock::now();
	entry.state.phase = phase;
	entry.state.error = message;
}

bool SidekickControls::sending() const
{
	std::lock_guard lock(mutex_);
	return sending_;
}

bool SidekickControls::waiting() const
{
	std::lock_guard lock(mutex_);
	for (const auto &[uuid, entry] : entries_)
		if (entry.state.busy())
			return true;
	return false;
}

std::optional<ControlState> SidekickControls::state(const std::string &uuid)
{
	std::lock_guard lock(mutex_);
	const auto it = entries_.find(uuid);
	if (it == entries_.end())
		return std::nullopt;
	Entry &entry = it->second;
	if (entry.state.phase == Phase::Waiting)
		observe(entry, uuid);
	const auto now = std::chrono::steady_clock::now();
	if (entry.state.busy()) {
		entry.busy_at = now;
	} else if (now - entry.busy_at > outcome_shown ||
		   // Approved again since.
		   (entry.state.phase == Phase::MissingScope && GleemAccount::instance().controls())) {
		entries_.erase(it);
		return std::nullopt;
	}
	return it->second.state;
}

void SidekickControls::observe(Entry &entry, const std::string &uuid)
{
	const auto deadline = entry.sent_at + confirm_within;
	const std::optional<DevicePoll> poll = GleemAccount::instance().last_poll();
	// An answer from before the command says nothing about it.
	const bool answered = poll && poll->result == FetchResult::Ok && poll->at > entry.sent_at;

	for (const IrlDevice &device : answered ? poll->devices : std::vector<IrlDevice>()) {
		if (device.uuid != uuid || !device.complete || !device.online)
			continue;
		const std::string state = device.stream ? device.stream->state : "";
		// The error may be the old one, until a new session starts.
		const bool new_session = device.stream && device.stream->sid != entry.sid_before;
		bool worked = false;
		switch (entry.state.control) {
		case Control::Stop:
			worked = !device.stream;
			break;
		case Control::Restart:
			worked = new_session && (state == "starting" || state == "live");
			break;
		default:
			worked = state == "starting" || state == "live";
			break;
		}
		if (worked) {
			entry.state.phase = Phase::Worked;
			return;
		}
		if (state == "error" && (entry.state_before != "error" || new_session)) {
			entry.state.phase = Phase::Failed;
			entry.state.error = device.stream->error;
			return;
		}
	}

	// With the dock closed nobody asked meanwhile: wait for one more answer.
	const auto now = std::chrono::steady_clock::now();
	if (now > deadline && ((answered && poll->at > deadline) || now > deadline + std::chrono::seconds(30)))
		entry.state.phase = Phase::NotConfirmed;
}
