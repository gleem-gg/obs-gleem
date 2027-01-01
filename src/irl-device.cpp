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

#include "irl-device.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

namespace {

std::string text(const QJsonObject &object, const char *key)
{
	return object.value(QLatin1String(key)).toString().toStdString();
}

double number(const QJsonObject &object, const char *key)
{
	return object.value(QLatin1String(key)).toDouble();
}

bool flag(const QJsonObject &object, const char *key)
{
	return object.value(QLatin1String(key)).toBool();
}

IrlStream parse_stream(const QJsonObject &object)
{
	IrlStream stream;
	stream.state = text(object, "state");
	stream.sid = text(object, "sid");
	stream.error = text(object, "error");
	const QJsonValue healthy = object.value(QLatin1String("healthy"));
	if (healthy.isBool())
		stream.healthy = healthy.toBool();
	stream.encoder_connected = flag(object, "encoder_connected");
	stream.rtt_ms = number(object, "rtt_ms");
	stream.bitrate_bps = number(object, "bitrate_bps");
	for (const QJsonValue &value : object.value(QLatin1String("links")).toArray()) {
		const QJsonObject item = value.toObject();
		IrlLink link;
		link.iface = text(item, "iface");
		link.live = text(item, "state") == "live";
		link.rtt_ms = number(item, "rtt_ms");
		link.loss_pct = number(item, "loss_pct");
		link.bitrate_bps = number(item, "tx_bps");
		stream.links.push_back(std::move(link));
	}
	return stream;
}

} // namespace

bool parse_irl_devices(const std::string &body, std::vector<IrlDevice> &devices)
{
	const QJsonObject root = QJsonDocument::fromJson(QByteArray::fromStdString(body)).object();
	const QJsonValue list = root.value(QLatin1String("data"));
	if (!list.isArray())
		return false;

	for (const QJsonValue &value : list.toArray()) {
		const QJsonObject item = value.toObject();
		IrlDevice device;
		device.uuid = text(item, "uuid");
		if (device.uuid.empty())
			continue;
		device.name = text(item, "name");
		device.online = flag(item, "online");
		device.publishing = flag(item.value(QLatin1String("ingest")).toObject(), "publishing");

		const QJsonValue stream = item.value(QLatin1String("stream"));
		device.complete = item.value(QLatin1String("online")).isBool() &&
				  (stream.isObject() || stream.isNull());
		if (stream.isObject())
			device.stream = parse_stream(stream.toObject());

		const QJsonObject bitrate = item.value(QLatin1String("bitrate")).toObject();
		device.min_kbps = bitrate.value(QLatin1String("min_kbps")).toInt();
		device.max_kbps = bitrate.value(QLatin1String("max_kbps")).toInt();
		devices.push_back(std::move(device));
	}
	return true;
}
