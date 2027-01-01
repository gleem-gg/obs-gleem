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

#include "remote-setup.hpp"

#include "capture-devices.hpp"
#include "gleem-account.hpp"
#include "native-feed.hpp"
#include "native-scenes.hpp"
#include "slot-source.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <obs.hpp>
#include <plugin-support.h>
#include <util/platform.h>

#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSysInfo>
#include <QUuid>

#include <algorithm>
#include <chrono>
#include <memory>

namespace {

constexpr int default_wait = 10;
constexpr int longest_wait = 60;
constexpr size_t answers_kept = 50;

QString from(const std::string &text)
{
	return QString::fromStdString(text);
}

std::string text(const QJsonObject &object, const char *key)
{
	return object.value(QLatin1String(key)).toString().toStdString();
}

QByteArray json(const QJsonObject &object)
{
	return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

// Made once per computer, and says nothing about it.
std::string install_id()
{
	char *dir = obs_module_config_path("");
	char *file = obs_module_config_path("setup.json");
	std::string id;
	if (dir && file) {
		OBSDataAutoRelease data = obs_data_create_from_json_file(file);
		id = data ? obs_data_get_string(data, "install") : "";
		if (id.empty()) {
			id = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
			OBSDataAutoRelease made = obs_data_create();
			obs_data_set_string(made, "install", id.c_str());
			os_mkdirs(dir);
			obs_data_save_json(made, file);
		}
	}
	bfree(dir);
	bfree(file);
	return id;
}

const char *platform()
{
#if defined(_WIN32)
	return "windows";
#elif defined(__APPLE__)
	return "macos";
#else
	return "linux";
#endif
}

bool is_live()
{
	return obs_frontend_streaming_active() || obs_frontend_recording_active();
}

QJsonValue or_null(const std::string &value)
{
	return value.empty() ? QJsonValue() : QJsonValue(from(value));
}

QJsonObject error(const char *code, const char *message)
{
	return {{"ok", false}, {"error", QJsonObject{{"code", code}, {"message", message}}}};
}

QJsonObject done(const QJsonObject &result = {})
{
	return {{"ok", true}, {"result", result}};
}

// Everything the editor shows of this OBS. UI thread.
QJsonObject describe()
{
	QJsonArray scenes;
	const std::vector<native_scenes::SceneRow> ours = native_scenes::list();
	struct obs_frontend_source_list list = {};
	obs_frontend_get_scenes(&list);
	for (size_t i = 0; i < list.sources.num && i < 200; i++) {
		const std::string uuid = obs_source_get_uuid(list.sources.array[i]);
		QJsonValue gleem;
		for (const native_scenes::SceneRow &row : ours) {
			if (row.uuid != uuid)
				continue;
			QJsonArray slots_;
			for (const native_scenes::SlotRow &slot : row.slots)
				slots_.append(QJsonObject{{"id", from(slot.id)},
							  {"name", from(slot.name)},
							  {"kind", from(slot.kind)},
							  {"source_id", or_null(slot.choice)}});
			gleem = QJsonObject{{"overlay_id", from(row.overlay)},
					    {"layout", from(row.layout)},
					    {"slots", slots_}};
		}
		scenes.append(QJsonObject{{"id", from(uuid)},
					  {"name", QString::fromUtf8(obs_source_get_name(list.sources.array[i]))},
					  {"gleem", gleem}});
	}
	obs_frontend_source_list_free(&list);

	QJsonArray sources;
	obs_enum_sources(
		[](void *param, obs_source_t *source) {
			auto *all = static_cast<QJsonArray *>(param);
			if (slot_can_show(source))
				all->append(QJsonObject{{"id", QString::fromUtf8(obs_source_get_uuid(source))},
							{"name", QString::fromUtf8(obs_source_get_name(source))},
							{"kind",
							 QString::fromUtf8(obs_source_get_unversioned_id(source))}});
			return all->size() < 500;
		},
		&sources);

	struct obs_video_info video = {};
	obs_get_video_info(&video);
	OBSSourceAutoRelease program = obs_frontend_get_current_scene();
	char *collection = obs_frontend_get_current_scene_collection();
	QJsonObject state{{"collection", QString::fromUtf8(collection ? collection : "")},
			  {"canvas", QJsonObject{{"width", static_cast<int>(video.base_width)},
						 {"height", static_cast<int>(video.base_height)}}},
			  {"program_scene_id", or_null(program ? obs_source_get_uuid(program) : "")},
			  {"scenes", scenes},
			  {"sources", sources}};
	bfree(collection);
	return state;
}

// The slot's source in one of Gleem's scenes.
OBSSourceAutoRelease find_slot(const QJsonObject &payload, std::string &kind)
{
	for (const native_scenes::SceneRow &row : native_scenes::list()) {
		if (row.uuid != text(payload, "scene_id"))
			continue;
		for (const native_scenes::SlotRow &slot : row.slots) {
			if (slot.id != text(payload, "slot_id"))
				continue;
			kind = slot.kind;
			return obs_get_source_by_uuid(slot.uuid.c_str());
		}
	}
	return nullptr;
}

QJsonObject add_scene(const QJsonObject &payload)
{
	static const QRegularExpression ulid("^[0-9a-zA-Z]{26}$");
	const std::string overlay = text(payload, "overlay_id");
	const std::string layout = text(payload, "layout");
	if (!ulid.match(from(overlay)).hasMatch() || (layout != "landscape" && layout != "vertical"))
		return error("failed", "Unexpected overlay");
	for (const native_scenes::SceneRow &row : native_scenes::list())
		if (row.overlay == overlay && row.layout == layout)
			return done({{"scene_id", from(row.uuid)}, {"scene_name", from(row.name)}, {"existing", true}});

	const std::string uuid = native_scenes::add(
		overlay, payload.value(QLatin1String("name")).toString().trimmed().left(100).toStdString(), layout);
	OBSSourceAutoRelease scene = uuid.empty() ? nullptr : obs_get_source_by_uuid(uuid.c_str());
	if (!scene)
		return error("failed", "OBS could not make the scene");
	return done({{"scene_id", from(uuid)},
		     {"scene_name", QString::fromUtf8(obs_source_get_name(scene))},
		     {"existing", false}});
}

QJsonObject set_slot(const QJsonObject &payload)
{
	std::string kind;
	OBSSourceAutoRelease slot = find_slot(payload, kind);
	if (!slot)
		return error("not_found", "This slot is not in OBS any more");
	const std::string uuid = text(payload, "source_id");
	OBSSourceAutoRelease source = uuid.empty() ? nullptr : obs_get_source_by_uuid(uuid.c_str());
	if (!uuid.empty() && (!source || !slot_can_show(source)))
		return error("not_found", "This source is not in OBS any more");
	set_slot_choice(slot, uuid);
	return done();
}

QJsonObject list_devices(const QJsonObject &payload)
{
	const CaptureDevices found = list_capture_devices(text(payload, "kind"));
	if (!found.supported)
		return error("unsupported", "This OBS has no source for that");
	QJsonArray devices;
	for (const CaptureDevice &device : found.devices)
		if (devices.size() < 200 && device.device.size() <= 1000)
			devices.append(QJsonObject{{"device", from(device.device)}, {"name", from(device.name)}});
	return done({{"devices", devices}, {"on_computer", found.on_computer}});
}

QJsonObject create_source(const QJsonObject &payload)
{
	std::string kind;
	OBSSourceAutoRelease slot = find_slot(payload, kind);
	if (!slot)
		return error("not_found", "This slot is not in OBS any more");
	const std::string device = text(payload, "device");
	const CaptureChoice choice = capture_choice(kind, device);
	if (choice.kind.empty())
		return device.empty() ? error("unsupported", "This OBS has no source for that")
				      : error("not_found", "This device is not there any more");
	OBSSourceAutoRelease made = create_slot_choice(slot, choice.kind, choice.settings);
	if (!made)
		return error("failed", "OBS could not make the source");
	return done({{"source_id", QString::fromUtf8(obs_source_get_uuid(made))},
		     {"source_name", QString::fromUtf8(obs_source_get_name(made))},
		     {"on_computer", device.empty()}});
}

// The one place that says what gleem.gg can do here. UI thread.
QJsonObject run_command(const std::string &kind, const QJsonObject &payload)
{
	if (!native_scenes::ready())
		return error("failed", "OBS is changing its scene collection");
	if (kind == "add_scene")
		return add_scene(payload);
	if (kind == "list_devices")
		return list_devices(payload);
	if (kind != "set_slot" && kind != "create_source")
		return error("unsupported", "This version of the plugin does not know that command");
	// What viewers may see changes only if the creator said so.
	if (is_live() && !payload.value(QLatin1String("while_live")).toBool())
		return error("live", "OBS is streaming or recording");
	return kind == "set_slot" ? set_slot(payload) : create_source(payload);
}

} // namespace

RemoteSetup &RemoteSetup::instance()
{
	static RemoteSetup setup;
	return setup;
}

void RemoteSetup::start()
{
	thread_ = std::thread(&RemoteSetup::run, this);
}

void RemoteSetup::stop()
{
	{
		std::lock_guard lock(mutex_);
		stopping_ = true;
	}
	wake_.notify_all();
	if (thread_.joinable())
		thread_.join();
}

RemoteSetup::State RemoteSetup::state() const
{
	std::lock_guard lock(mutex_);
	return GleemAccount::instance().setup() ? state_ : State::Off;
}

bool RemoteSetup::editor_open() const
{
	std::lock_guard lock(mutex_);
	return want_state_ && state_ == State::Connected && GleemAccount::instance().setup();
}

void RemoteSetup::wake()
{
	{
		std::lock_guard lock(mutex_);
		wake_now_ = true;
	}
	wake_.notify_all();
}

void RemoteSetup::turn_off()
{
	GleemAccount::instance().set_setup(false);
	{
		std::lock_guard lock(mutex_);
		forget_ = true;
	}
	wake();
}

std::optional<QJsonObject> RemoteSetup::on_ui(std::function<QJsonObject()> task)
{
	// Outlives this call when OBS quits before the UI thread gets to it.
	struct Job {
		std::function<QJsonObject()> task;
		std::mutex mutex;
		std::condition_variable finished;
		std::optional<QJsonObject> result;
		bool given_up = false;
	};
	auto job = std::make_shared<Job>();
	job->task = std::move(task);
	obs_queue_task(
		OBS_TASK_UI,
		[](void *param) {
			const std::unique_ptr<std::shared_ptr<Job>> held(static_cast<std::shared_ptr<Job> *>(param));
			Job &job = **held;
			{
				std::lock_guard lock(job.mutex);
				if (job.given_up)
					return;
			}
			QJsonObject result = job.task();
			std::lock_guard lock(job.mutex);
			job.result = std::move(result);
			job.finished.notify_all();
		},
		new std::shared_ptr<Job>(job), false);

	std::unique_lock lock(job->mutex);
	while (!job->result && !stopping_)
		job->finished.wait_for(lock, std::chrono::milliseconds(50));
	job->given_up = !job->result;
	return job->result;
}

void RemoteSetup::run()
{
	while (!stopping_) {
		int wait = longest_wait;
		bool forget_now;
		{
			std::lock_guard lock(mutex_);
			forget_now = std::exchange(forget_, false);
			wake_now_ = false;
		}
		if (forget_now)
			forget();
		if (GleemAccount::instance().setup()) {
			wait = sync();
		} else {
			std::lock_guard lock(mutex_);
			state_ = State::Off;
			want_state_ = false;
			failures_ = 0;
		}
		NativeFeed::set_being_edited(editor_open());
		std::unique_lock lock(mutex_);
		wake_.wait_for(lock, std::chrono::seconds(wait), [this] { return stopping_ || wake_now_; });
	}
}

void RemoteSetup::forget()
{
	const std::string id = install_.empty() ? install_id() : install_;
	GleemAccount::instance().setup_request("DELETE", "/installs/" + id, "", &stopping_);
}

int RemoteSetup::sync()
{
	if (install_.empty())
		install_ = install_id();
	bool want_state;
	{
		std::lock_guard lock(mutex_);
		want_state = want_state_;
		if (state_ == State::Off)
			state_ = State::Connecting;
	}

	const std::optional<QJsonObject> now = on_ui([want_state] {
		return QJsonObject{{"streaming", obs_frontend_streaming_active()},
				   {"recording", obs_frontend_recording_active()},
				   {"state",
				    want_state && native_scenes::ready() ? QJsonValue(describe()) : QJsonValue()}};
	});
	if (!now)
		return default_wait;
	QJsonObject body = *now;
	body.insert("install", from(install_));
	const QString name = QSysInfo::machineHostName().left(60);
	body.insert("name", name.isEmpty() ? QStringLiteral("OBS") : name);
	body.insert("platform", platform());
	body.insert("plugin_version", PLUGIN_VERSION);
	body.insert("obs_version", obs_get_version_string());

	const HttpResponse response =
		GleemAccount::instance().setup_request("POST", "/sync", json(body).toStdString(), &stopping_);
	const QJsonObject data = QJsonDocument::fromJson(QByteArray::fromStdString(response.body))
					 .object()
					 .value(QLatin1String("data"))
					 .toObject();
	if (response.transport_failed() || response.status != 200 || data.isEmpty()) {
		std::lock_guard lock(mutex_);
		if (failures_++ == 0 && !stopping_)
			obs_log(LOG_WARNING, "Could not reach gleem.gg for setting up OBS there: HTTP %ld %s",
				response.status, response.error.c_str());
		state_ = State::Failed;
		want_state_ = false;
		return std::min(default_wait * failures_, longest_wait);
	}

	bool tell;
	{
		std::lock_guard lock(mutex_);
		failures_ = 0;
		state_ = State::Connected;
		tell = data.value(QLatin1String("want_state")).toBool() && !want_state_;
		want_state_ = data.value(QLatin1String("want_state")).toBool();
	}
	if (tell)
		obs_log(LOG_INFO, "The Overlay Editor on gleem.gg is connected to this OBS");
	const QJsonArray commands = data.value(QLatin1String("commands")).toArray();
	bool ran = false;
	for (const QJsonValue command : commands) {
		// Turned off or quit in between: nothing more happens.
		if (stopping_ || !GleemAccount::instance().setup())
			return default_wait;
		ran = answer(command.toObject()) || ran;
	}
	// At once after the first look or a change, so the editor sees it.
	if (tell || ran)
		return 0;
	return std::clamp(data.value(QLatin1String("poll_seconds")).toInt(default_wait), 1, longest_wait);
}

bool RemoteSetup::answer(const QJsonObject &command)
{
	static const QRegularExpression uuid("^[0-9a-fA-F-]{36}$");
	const std::string id = text(command, "id");
	if (!uuid.match(from(id)).hasMatch())
		return false;

	const auto known =
		std::find_if(answered_.begin(), answered_.end(), [&](const auto &one) { return one.first == id; });
	std::string body = known != answered_.end() ? known->second : "";
	const bool is_new = body.empty();
	if (is_new) {
		const std::string kind = text(command, "kind");
		const QJsonObject payload = command.value(QLatin1String("payload")).toObject();
		// Only asked for when something shows them, and nothing may right now.
		if (text(payload, "kind") == "irl" ||
		    text(payload, "device").find("gleem_irl_sidekick") != std::string::npos) {
			std::string problem;
			GleemAccount::instance().refresh_devices(problem);
		}
		std::optional<QJsonObject> result = on_ui([kind, payload] { return run_command(kind, payload); });
		if (!result)
			return false;
		const bool ok = result->value(QLatin1String("ok")).toBool();
		obs_log(LOG_INFO, "From the Overlay Editor: %s%s", kind.c_str(), ok ? "" : " (refused)");
		result->insert("install", from(install_));
		body = json(*result).toStdString();
		answered_.emplace_back(id, body);
		if (answered_.size() > answers_kept)
			answered_.erase(answered_.begin());
	}
	GleemAccount::instance().setup_request("POST", "/commands/" + id + "/result", body, &stopping_);
	return is_new;
}
