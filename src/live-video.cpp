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

#include "live-video.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <plugin-support.h>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <rtc/rtc.hpp>

#include <chrono>
#include <cstring>
#include <mutex>
#include <random>
#include <thread>

namespace {

constexpr const char *output_id = "gleem_live_video";
constexpr int payload_type = 96;
constexpr int most_fps = 30;
constexpr int kbps = 8000;
// The stream may need the same connection.
constexpr int kbps_live = 4000;
constexpr size_t packet_size = 1200;
constexpr size_t packets_kept = 4000;
constexpr auto gathering_time = std::chrono::milliseconds(2500);
constexpr auto time_to_connect = std::chrono::seconds(30);

using Clock = std::chrono::steady_clock;

} // namespace

// Shared with the library's threads, which may outlive LiveVideo by a moment.
struct LiveVideo::Inner {
	std::shared_ptr<rtc::PeerConnection> peer;
	std::shared_ptr<rtc::Track> track;
	std::shared_ptr<rtc::DataChannel> channel;
	std::atomic<bool> over{false};
	std::atomic<bool> connected{false};
	std::atomic<bool> encoding_failed{false};
	Clock::time_point offered = Clock::now();

	std::mutex mutex;
	std::string layout;

	OBSSourceAutoRelease mosaic;
	obs_view_t *view = nullptr;
	OBSEncoderAutoRelease encoder;
	OBSOutputAutoRelease output;

	void send_layout()
	{
		std::lock_guard lock(mutex);
		if (!layout.empty() && channel && channel->isOpen())
			channel->send(layout);
	}
};

namespace {

// How OBS hands over the encoded pictures.
struct Output {
	obs_output_t *self;
	std::weak_ptr<LiveVideo::Inner> inner;
	std::atomic<bool> running{false};
};

const char *best_encoder()
{
	// On the graphics card first, so OBS has next to nothing to do.
	for (const char *wanted : {"obs_nvenc_h264_tex", "h264_texture_amf", "obs_qsv11_v2",
				   "com.apple.videotoolbox.videoencoder.ave.avc", "ffmpeg_vaapi_tex", "obs_x264"}) {
		const char *id = nullptr;
		for (size_t i = 0; obs_enum_encoder_types(i, &id); i++)
			if (strcmp(id, wanted) == 0)
				return wanted;
	}
	return nullptr;
}

OBSDataAutoRelease encoder_settings(const char *id, int bitrate)
{
	OBSDataAutoRelease settings = obs_data_create();
	obs_data_set_string(settings, "rate_control", "CBR");
	obs_data_set_int(settings, "bitrate", bitrate);
	// A browser that missed something has a whole picture again soon.
	obs_data_set_int(settings, "keyint_sec", 1);
	obs_data_set_int(settings, "bf", 0);
	obs_data_set_bool(settings, "bframes", false);
	obs_data_set_bool(settings, "repeat_headers", true);
	obs_data_set_string(settings, "profile", "main");
	if (strcmp(id, "obs_x264") == 0) {
		obs_data_set_string(settings, "preset", "ultrafast");
		obs_data_set_string(settings, "tune", "zerolatency");
	} else if (strstr(id, "nvenc")) {
		obs_data_set_string(settings, "preset", "p2");
		obs_data_set_string(settings, "tune", "ull");
		obs_data_set_string(settings, "multipass", "disabled");
		obs_data_set_bool(settings, "lookahead", false);
	} else if (strstr(id, "amf")) {
		obs_data_set_string(settings, "preset", "speed");
	} else if (strstr(id, "qsv")) {
		obs_data_set_string(settings, "target_usage", "TU7");
		obs_data_set_string(settings, "latency", "ultra-low");
	}
	return settings;
}

} // namespace

std::unique_ptr<LiveVideo> LiveVideo::offer(const std::vector<IceServer> &servers, const std::atomic<bool> &cancel,
					    std::string &sdp, std::string &error)
{
	if (!best_encoder()) {
		error = "This OBS has no video encoder for that";
		return nullptr;
	}
	std::unique_ptr<LiveVideo> video(new LiveVideo());
	video->inner_ = std::make_shared<Inner>();
	Inner &in = *video->inner_;
	const std::weak_ptr<Inner> weak = video->inner_;
	try {
		rtc::Configuration config;
		config.disableAutoNegotiation = true;
		config.forceMediaTransport = true;
		for (const IceServer &server : servers) {
			for (const std::string &url : server.urls) {
				rtc::IceServer one(url);
				if (!server.username.empty()) {
					one.username = server.username;
					one.password = server.credential;
				}
				config.iceServers.push_back(std::move(one));
			}
		}
		in.peer = std::make_shared<rtc::PeerConnection>(config);
		in.peer->onStateChange([weak](rtc::PeerConnection::State state) {
			const auto in = weak.lock();
			if (!in)
				return;
			if (state == rtc::PeerConnection::State::Connected)
				in->connected = true;
			else if (state == rtc::PeerConnection::State::Disconnected ||
				 state == rtc::PeerConnection::State::Failed ||
				 state == rtc::PeerConnection::State::Closed)
				in->over = true;
		});

		std::random_device random;
		const uint32_t ssrc = random() | 1u;
		rtc::Description::Video description("video", rtc::Description::Direction::SendOnly);
		description.addH264Codec(payload_type);
		description.addSSRC(ssrc, "gleem", "gleem", "video");
		in.track = in.peer->addTrack(description);
		auto timing = std::make_shared<rtc::RtpPacketizationConfig>(ssrc, "gleem", payload_type,
									    rtc::H264RtpPacketizer::ClockRate);
		auto packetizer = std::make_shared<rtc::H264RtpPacketizer>(rtc::NalUnit::Separator::StartSequence,
									   timing, packet_size);
		packetizer->addToChain(std::make_shared<rtc::RtcpSrReporter>(timing));
		packetizer->addToChain(std::make_shared<rtc::RtcpNackResponder>(packets_kept));
		in.track->setMediaHandler(packetizer);

		in.channel = in.peer->createDataChannel("layout");
		in.channel->onOpen([weak] {
			if (const auto in = weak.lock())
				in->send_layout();
		});
		in.peer->setLocalDescription(rtc::Description::Type::Offer);

		// All ways to reach this computer at once, as there is no quick way
		// to send them later. A server that does not answer is not waited for.
		const auto deadline = Clock::now() + gathering_time;
		while (in.peer->gatheringState() != rtc::PeerConnection::GatheringState::Complete &&
		       Clock::now() < deadline && !cancel)
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		const auto local = in.peer->localDescription();
		if (!local || cancel) {
			error = "Not ready in time";
			return nullptr;
		}
		sdp = std::string(*local);
	} catch (const std::exception &problem) {
		obs_log(LOG_WARNING, "Could not prepare live video: %s", problem.what());
		error = "Could not prepare the connection";
		return nullptr;
	}
	return video;
}

bool LiveVideo::answer(const std::string &sdp)
{
	try {
		inner_->peer->setRemoteDescription(rtc::Description(sdp, rtc::Description::Type::Answer));
		return true;
	} catch (const std::exception &problem) {
		obs_log(LOG_WARNING, "Unexpected answer for live video: %s", problem.what());
		return false;
	}
}

void LiveVideo::show(const std::vector<MosaicCell> &cells)
{
	if (cells == cells_)
		return;
	cells_ = cells;
	QJsonArray list;
	for (const MosaicCell &cell : cells)
		list.append(QJsonObject{{"id", QString::fromStdString(cell.id)},
					{"x", cell.x},
					{"y", cell.y},
					{"width", cell.width},
					{"height", cell.height}});
	{
		std::lock_guard lock(inner_->mutex);
		inner_->layout = QJsonDocument(QJsonObject{{"width", width}, {"height", height}, {"cells", list}})
					 .toJson(QJsonDocument::Compact)
					 .toStdString();
	}
	if (inner_->mosaic)
		set_mosaic_cells(inner_->mosaic, cells);
	inner_->send_layout();
}

bool LiveVideo::tick()
{
	Inner &in = *inner_;
	if (in.over || in.encoding_failed)
		return false;
	if (!in.connected)
		return Clock::now() - in.offered < time_to_connect;
	return in.output || start_encoding();
}

bool LiveVideo::started() const
{
	return inner_->output != nullptr;
}

bool LiveVideo::start_encoding()
{
	Inner &in = *inner_;
	struct obs_video_info video = {};
	if (!obs_get_video_info(&video))
		return false;
	video.base_width = video.output_width = width;
	video.base_height = video.output_height = height;
	video.output_format = VIDEO_FORMAT_NV12;
	video.colorspace = VIDEO_CS_709;
	video.range = VIDEO_RANGE_PARTIAL;

	in.mosaic = create_mosaic(width, height);
	set_mosaic_cells(in.mosaic, cells_);
	in.view = obs_view_create();
	obs_view_set_source(in.view, 0, in.mosaic);
	video_t *mix = obs_view_add2(in.view, &video);

	const char *id = best_encoder();
	const bool live = obs_frontend_streaming_active();
	OBSDataAutoRelease settings = encoder_settings(id, live ? kbps_live : kbps);
	in.encoder = obs_video_encoder_create(id, "Gleem live video", settings, nullptr);
	in.output = obs_output_create(output_id, "Gleem live video", nullptr, nullptr);
	if (!mix || !in.encoder || !in.output)
		return false;
	obs_encoder_set_video(in.encoder, mix);
	const double fps = static_cast<double>(video.fps_num) / std::max(1u, video.fps_den);
	obs_encoder_set_frame_rate_divisor(in.encoder,
					   std::max(1u, static_cast<uint32_t>((fps + most_fps - 1) / most_fps)));
	obs_output_set_video_encoder(in.output, in.encoder);
	static_cast<Output *>(obs_obj_get_data(in.output))->inner = inner_;
	if (!obs_output_start(in.output)) {
		const char *why = obs_output_get_last_error(in.output);
		obs_log(LOG_WARNING, "Could not start live video with %s: %s", id, why ? why : "unknown");
		return false;
	}
	obs_log(LOG_INFO, "Live video to the Overlay Editor started (%s)", id);
	return true;
}

LiveVideo::~LiveVideo()
{
	if (!inner_)
		return;
	Inner &in = *inner_;
	if (in.output) {
		obs_output_force_stop(in.output);
		for (int i = 0; i < 100 && obs_output_active(in.output); i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		obs_log(LOG_INFO, "Live video to the Overlay Editor ended");
	}
	in.output = nullptr;
	in.encoder = nullptr;
	if (in.view) {
		obs_view_set_source(in.view, 0, nullptr);
		obs_view_remove(in.view);
		obs_view_destroy(in.view);
	}
	in.mosaic = nullptr;
	if (in.peer)
		in.peer->close();
}

void LiveVideo::shut_down()
{
	// Its threads run this plugin's code.
	rtc::Cleanup().wait_for(std::chrono::seconds(5));
}

void register_live_output()
{
	struct obs_output_info info = {};
	info.id = output_id;
	info.flags = OBS_OUTPUT_VIDEO | OBS_OUTPUT_ENCODED;
	info.encoded_video_codecs = "h264";
	info.get_name = [](void *) {
		return "Gleem live video";
	};
	info.create = [](obs_data_t *, obs_output_t *output) -> void * {
		auto *o = new Output();
		o->self = output;
		return o;
	};
	info.destroy = [](void *data) {
		delete static_cast<Output *>(data);
	};
	info.start = [](void *data) {
		auto *o = static_cast<Output *>(data);
		if (!obs_output_can_begin_data_capture(o->self, 0) || !obs_output_initialize_encoders(o->self, 0))
			return false;
		o->running = true;
		return obs_output_begin_data_capture(o->self, 0);
	};
	info.stop = [](void *data, uint64_t) {
		auto *o = static_cast<Output *>(data);
		o->running = false;
		obs_output_end_data_capture(o->self);
	};
	info.encoded_packet = [](void *data, struct encoder_packet *packet) {
		auto *o = static_cast<Output *>(data);
		const auto in = o->inner.lock();
		if (!in || !o->running)
			return;
		if (!packet) {
			in->encoding_failed = true;
			return;
		}
		try {
			if (in->track->isOpen())
				in->track->sendFrame(reinterpret_cast<const std::byte *>(packet->data), packet->size,
						     rtc::FrameInfo(std::chrono::duration<double>(
							     static_cast<double>(packet->dts_usec) / 1e6)));
		} catch (const std::exception &) {
			in->over = true;
		}
	};
	obs_register_output(&info);
}
