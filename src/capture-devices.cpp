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

#include "capture-devices.hpp"

#include <obs-module.h>

#include <QJsonDocument>
#include <QJsonObject>

#include <cstring>
#include <functional>

namespace {

// Where a kind of source keeps which device it captures.
struct Place {
	const char *kind;
	// The list in its properties; null when it works without a choice.
	const char *property;
	// A setting that goes with it, as JSON.
	const char *with = "{}";
};

std::vector<Place> places(const std::string &slot)
{
	if (slot == "irl")
		return {{"gleem_irl_sidekick", "device_uuid"}};
#if defined(_WIN32)
	if (slot == "camera")
		return {{"dshow_input", "video_device_id"}};
	if (slot == "game")
		return {{"game_capture", nullptr}, {"game_capture", "window", R"({"capture_mode":"window"})"}};
	if (slot == "screen")
		return {{"monitor_capture", "monitor_id"}, {"window_capture", "window"}};
#elif defined(__APPLE__)
	if (slot == "camera")
		return {{"macos-avcapture", "device"}, {"av_capture_input", "device"}};
	if (slot == "game")
		return {{"screen_capture", "window", R"({"type":1})"}};
	if (slot == "screen")
		return {{"screen_capture", "display_uuid", R"({"type":0})"}, {"display_capture", "display_uuid"}};
#else
	if (slot == "camera")
		return {{"v4l2_input", "device_id"}};
	if (slot == "game")
		return {{"xcomposite_input", "capture_window"}};
	if (slot == "screen")
		return {{"xshm_input", "screen"}};
#endif
	return {};
}

// Sources for which the system asks itself, in a window on this computer.
const char *asking_kind(const std::string &slot)
{
#if defined(_WIN32) || defined(__APPLE__)
	UNUSED_PARAMETER(slot);
#else
	if (slot == "game" || slot == "screen")
		for (const char *kind : {"pipewire-screen-capture-source", "pipewire-desktop-capture-source"})
			if (obs_source_get_display_name(obs_get_latest_input_type_id(kind)))
				return kind;
#endif
	return nullptr;
}

std::string token(const Place &place, const QJsonValue &value)
{
	return QJsonDocument(QJsonObject{{"k", QLatin1String(place.kind)},
					 {"p", QLatin1String(place.property ? place.property : "")},
					 {"v", value}})
		.toJson(QJsonDocument::Compact)
		.toStdString();
}

struct Found {
	CaptureDevice device;
	Place place;
	// Only the device itself.
	std::function<void(obs_data_t *)> set;
};

void find_in(const Place &place, std::vector<Found> &found)
{
	const char *id = obs_get_latest_input_type_id(place.kind);
	const char *name = obs_source_get_display_name(id);
	if (!name)
		return;
	if (!place.property) {
		found.push_back({{token(place, QJsonValue()), name}, place, [](obs_data_t *) {
				 }});
		return;
	}
	// Some sources only know their devices once there is one. It captures
	// nothing, as nothing is chosen.
	OBSDataAutoRelease settings = obs_data_create_from_json(place.with);
	OBSSourceAutoRelease source = obs_source_create_private(id, "Gleem", settings);
	obs_properties_t *props = source ? obs_source_properties(source) : nullptr;
	if (!props)
		return;
	obs_property_t *list = obs_properties_get(props, place.property);
	if (list && obs_property_get_type(list) == OBS_PROPERTY_LIST) {
		const enum obs_combo_format format = obs_property_list_format(list);
		for (size_t i = 0; i < obs_property_list_item_count(list); i++) {
			const char *label = obs_property_list_item_name(list, i);
			if (obs_property_list_item_disabled(list, i) || !label || !*label)
				continue;
			const std::string key = place.property;
			if (format == OBS_COMBO_FORMAT_STRING) {
				const char *text = obs_property_list_item_string(list, i);
				if (!text || !*text || strcmp(text, "DUMMY") == 0)
					continue;
				const std::string value = text;
				found.push_back({{token(place, QString::fromStdString(value)), label},
						 place,
						 [key, value](obs_data_t *data) {
							 obs_data_set_string(data, key.c_str(), value.c_str());
						 }});
			} else if (format == OBS_COMBO_FORMAT_INT) {
				const long long value = obs_property_list_item_int(list, i);
				found.push_back({{token(place, static_cast<qint64>(value)), label},
						 place,
						 [key, value](obs_data_t *data) {
							 obs_data_set_int(data, key.c_str(), value);
						 }});
			}
		}
	}
	obs_properties_destroy(props);
}

std::vector<Found> find_all(const std::string &slot)
{
	std::vector<Found> found;
	for (const Place &place : places(slot)) {
		// An older source of the same kind only stands in for the newer.
		const bool stand_in = !found.empty() && place.property && found.front().place.property &&
				      strcmp(found.front().place.property, place.property) == 0;
		if (!stand_in)
			find_in(place, found);
	}
	return found;
}

} // namespace

CaptureDevices list_capture_devices(const std::string &slot)
{
	CaptureDevices result;
	if (asking_kind(slot)) {
		result.on_computer = true;
		result.supported = true;
		return result;
	}
	for (const Place &place : places(slot))
		result.supported = result.supported ||
				   obs_source_get_display_name(obs_get_latest_input_type_id(place.kind));
	for (Found &found : find_all(slot))
		result.devices.push_back(std::move(found.device));
	return result;
}

CaptureChoice capture_choice(const std::string &slot, const std::string &device)
{
	if (device.empty()) {
		const char *kind = asking_kind(slot);
		return {kind ? kind : "", OBSDataAutoRelease(obs_data_create())};
	}
	// Only what the list offers, so no other setting can come in this way.
	for (const Found &found : find_all(slot)) {
		if (found.device.device != device)
			continue;
		OBSDataAutoRelease settings = obs_data_create_from_json(found.place.with);
		found.set(settings);
		return {found.place.kind, std::move(settings)};
	}
	return {};
}
