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

#include "native-feed.hpp"

#include "fmp4.hpp"
#include "gleem-http.hpp"

#include <obs-module.h>
#include <obs.hpp>
#include <plugin-support.h>
#include <util/platform.h>
#include <util/util.hpp>

#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <sstream>

namespace {

using Clock = std::chrono::steady_clock;

constexpr auto check_watched = std::chrono::seconds(10);
constexpr auto check_hidden = std::chrono::seconds(60);
constexpr auto check_pending = std::chrono::seconds(3);

std::atomic<bool> being_edited{false};
// How long a change waits for its pictures, rather than showing pages in
// between that OBS would only load to throw away.
constexpr auto pending_patience = std::chrono::seconds(30);
// gleem.gg only offers short videos; this is for when it does not.
constexpr size_t max_video_bytes = 200u * 1024u * 1024u;
constexpr long video_timeout_ms = 60000;
constexpr auto video_retry = std::chrono::seconds(10);
constexpr auto keep_unused = std::chrono::hours(24 * 7);

std::mutex feeds_mutex;
std::map<std::string, std::weak_ptr<NativeFeed>> feeds;
std::function<void()> changed_callback;

std::string module_path(const std::string &file)
{
	BPtr<char> path = obs_module_config_path(file.c_str());
	return path ? path.Get() : std::string();
}

bool is_key(const std::string &key)
{
	return key.size() == 40 && key.find_first_not_of("0123456789abcdef") == std::string::npos;
}

bool is_web_address(const std::string &url)
{
	return url.rfind("https://", 0) == 0 || url.rfind("http://", 0) == 0;
}

QJsonObject parse(const std::string &json)
{
	return QJsonDocument::fromJson(QByteArray::fromStdString(json)).object();
}

std::string text_of(const QJsonObject &data, const char *key)
{
	return data[QLatin1String(key)].toString().toStdString();
}

// "#rrggbb" as OBS keeps colors: red in the lowest byte.
uint32_t parse_color(const char *text)
{
	if (!text || *text != '#')
		return 0;
	const unsigned long rgb = strtoul(text + 1, nullptr, 16);
	return static_cast<uint32_t>(((rgb & 0xFF) << 16) | (rgb & 0xFF00) | ((rgb >> 16) & 0xFF));
}

// The looks a slot and a video share, and those as text.
std::string read_look(NativeLayer &layer, const QJsonObject &item)
{
	layer.opacity = item[QLatin1String("opacity")].toDouble(1.0);
	layer.contain = text_of(item, "fit") == "contain";
	const QJsonObject border = item[QLatin1String("border")].toObject();
	layer.border_width = border[QLatin1String("width")].toDouble();
	layer.border_color = parse_color(text_of(border, "color").c_str());
	const QJsonArray corners = item[QLatin1String("corners")].toArray();
	for (int c = 0; c < 4; c++)
		layer.corners[c] = corners.at(c).toDouble();
	char look[240];
	snprintf(look, sizeof(look), " %.3f %d %.2f %.2f %.2f %.2f %.2f %06x ", layer.opacity, layer.contain,
		 layer.corners[0], layer.corners[1], layer.corners[2], layer.corners[3], layer.border_width,
		 layer.border_color);
	return look;
}

// Pictures and videos no remembered scene shows any more, a week after they came.
void prune_pictures()
{
	namespace fs = std::filesystem;
	std::error_code ec;
	std::string known;
	for (const auto &entry : fs::directory_iterator(fs::u8path(module_path("scenes")), ec)) {
		BPtr<char> text = os_quick_read_utf8_file(entry.path().u8string().c_str());
		if (text)
			known += text.Get();
	}
	const auto now = fs::file_time_type::clock::now();
	for (const char *folder : {"pictures", "videos"}) {
		for (const auto &entry : fs::directory_iterator(fs::u8path(module_path(folder)), ec)) {
			const std::string file = entry.path().filename().u8string();
			const auto written = entry.last_write_time(ec);
			if (!ec && now - written > keep_unused &&
			    known.find(file.substr(0, file.find('.'))) == std::string::npos)
				fs::remove(entry.path(), ec);
		}
	}
}

} // namespace

std::shared_ptr<NativeFeed> NativeFeed::get(const std::string &overlay, const std::string &layout)
{
	std::lock_guard lock(feeds_mutex);
	std::weak_ptr<NativeFeed> &known = feeds[overlay + "/" + layout];
	std::shared_ptr<NativeFeed> feed = known.lock();
	if (!feed) {
		feed = std::make_shared<NativeFeed>(overlay, layout);
		known = feed;
	}
	return feed;
}

void NativeFeed::set_changed_callback(std::function<void()> callback)
{
	std::lock_guard lock(feeds_mutex);
	changed_callback = std::move(callback);
}

NativeFeed::NativeFeed(std::string overlay, std::string layout)
	: overlay_(std::move(overlay)),
	  layout_(layout == "vertical" ? "vertical" : "landscape")
{
	thread_ = std::thread(&NativeFeed::run, this);
}

NativeFeed::~NativeFeed()
{
	{
		std::lock_guard lock(mutex_);
		stopping_ = true;
	}
	wake_.notify_all();
	thread_.join();
}

std::shared_ptr<const NativeScene> NativeFeed::scene() const
{
	std::lock_guard lock(mutex_);
	return scene_;
}

FetchResult NativeFeed::result(std::string &error) const
{
	std::lock_guard lock(mutex_);
	error = error_;
	return result_;
}

bool NativeFeed::waiting() const
{
	std::lock_guard lock(mutex_);
	return waiting_;
}

void NativeFeed::subscribe(void *owner, Callback callback)
{
	std::lock_guard lock(callbacks_mutex_);
	if (const std::shared_ptr<const NativeScene> now = scene())
		callback(now);
	callbacks_[owner] = std::move(callback);
}

void NativeFeed::unsubscribe(void *owner)
{
	std::lock_guard lock(callbacks_mutex_);
	callbacks_.erase(owner);
}

void NativeFeed::add_viewer()
{
	{
		std::lock_guard lock(mutex_);
		viewers_++;
	}
	wake_.notify_all();
}

void NativeFeed::remove_viewer()
{
	std::lock_guard lock(mutex_);
	viewers_--;
}

void NativeFeed::set_being_edited(bool edited)
{
	being_edited = edited;
}

void NativeFeed::check_now()
{
	{
		std::lock_guard lock(mutex_);
		check_now_ = true;
	}
	wake_.notify_all();
}

std::string NativeFeed::saved_path() const
{
	// Only letters and digits get into a path; the id is from a file.
	std::string name;
	for (const char c : overlay_)
		if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))
			name += c;
	return module_path("scenes/" + name + "-" + layout_ + ".json");
}

void NativeFeed::save(const std::string &json)
{
	{
		std::lock_guard lock(mutex_);
		if (saved_ == applied_)
			return;
		saved_ = applied_;
	}
	QJsonObject data = parse(json);
	QJsonArray layers;
	// A page's address is a secret that must not be written down.
	for (const QJsonValue value : data[QLatin1String("layers")].toArray()) {
		QJsonObject layer = value.toObject();
		for (const char *secret : {"url", "video_url", "audio_url"})
			layer.remove(QLatin1String(secret));
		layers.append(layer);
	}
	data[QLatin1String("layers")] = layers;
	const QByteArray text = QJsonDocument(data).toJson();
	os_mkdirs(module_path("scenes").c_str());
	os_quick_write_utf8_file_safe(saved_path().c_str(), text.constData(), static_cast<size_t>(text.size()), false,
				      "tmp", nullptr);
	prune_pictures();
}

void NativeFeed::load_saved()
{
	BPtr<char> json = os_quick_read_utf8_file(saved_path().c_str());
	if (!json)
		return;
	bool pending = false;
	std::string error;
	take(json.Get(), pending, error);
}

// The browser behind Browser Sources starts with the first one. On macOS that
// has to happen on the main thread, and a page here is made on a feed's.
void NativeFeed::start_browser()
{
	static std::atomic<bool> asked{false};
	static std::atomic<bool> started{false};
	if (!asked.exchange(true)) {
		obs_queue_task(
			OBS_TASK_UI,
			[](void *) {
				// Not with a source made for this: letting go of one
				// before the browser runs ends OBS.
				obs_module_t *browser = obs_get_module("obs-browser");
				void *lib = browser ? obs_get_module_lib(browser) : nullptr;
				if (auto start =
					    lib ? reinterpret_cast<void (*)()>(os_dlsym(lib, "obs_browser_initialize"))
						: nullptr)
					start();
				started = true;
			},
			nullptr, false);
	}
	while (!started && !stopping_)
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
}

bool NativeFeed::download(NativeLayer &layer, std::string &error)
{
	if (!is_key(layer.key)) {
		error = "Unexpected answer from gleem.gg";
		return false;
	}
	layer.file = module_path("pictures/" + layer.key + ".png");
	if (os_file_exists(layer.file.c_str()))
		return true;

	std::string png;
	if (GleemAccount::instance().overlay_picture(overlay_, layer.key, png, error, &stopping_) != FetchResult::Ok)
		return false;
	if (QImage::fromData(QByteArray::fromStdString(png), "PNG").isNull()) {
		error = "Unexpected answer from gleem.gg";
		return false;
	}
	os_mkdirs(module_path("pictures").c_str());
	if (!os_quick_write_utf8_file_safe(layer.file.c_str(), png.data(), png.size(), false, "tmp", nullptr)) {
		error = "Could not save a picture of the overlay";
		return false;
	}
	return true;
}

// What a playlist lists: a header, then the pieces of a picture or a sound.
bool NativeFeed::download_pieces(const std::string &url, std::vector<std::string> &pieces, size_t &bytes)
{
	auto get = [&](const std::string &address, std::string &body) {
		HttpResponse response = http_request("GET", address, {}, {}, video_timeout_ms, &stopping_);
		body = std::move(response.body);
		bytes += body.size();
		return !response.transport_failed() && response.status == 200 && bytes <= max_video_bytes;
	};
	std::string playlist;
	if (!is_web_address(url) || !get(url, playlist) || playlist.rfind("#EXTM3U", 0) != 0)
		return false;

	const std::string base = url.substr(0, url.rfind('/') + 1);
	std::istringstream lines(playlist);
	for (std::string line; std::getline(lines, line);) {
		if (!line.empty() && line.back() == '\r')
			line.pop_back();
		const size_t uri = line.find("URI=\"");
		if (line.empty() || (line[0] == '#' && uri == std::string::npos))
			continue;
		std::string name = line;
		if (line[0] == '#')
			name = line.substr(uri + 5, line.find('"', uri + 5) - uri - 5);
		std::string piece;
		if (name.find(':') != std::string::npos || !get(base + name, piece))
			return false;
		pieces.push_back(std::move(piece));
	}
	return true;
}

// Makes a video one file on this computer, so that OBS can play it again and
// again, also after its address has run out.
bool NativeFeed::download_video(NativeLayer &layer, std::string &error)
{
	const std::string file = module_path("videos/" + layer.key + ".mp4");
	if (!os_file_exists(file.c_str())) {
		error = "Could not load a video of the overlay";
		std::vector<std::string> picture;
		std::vector<std::string> sound;
		size_t bytes = 0;
		if (!download_pieces(layer.video_url, picture, bytes) ||
		    (!layer.audio_url.empty() && !download_pieces(layer.audio_url, sound, bytes)))
			return false;
		const std::string video = join_fmp4(picture, sound);
		if (video.empty())
			return false;
		os_mkdirs(module_path("videos").c_str());
		if (!os_quick_write_utf8_file_safe(file.c_str(), video.data(), video.size(), false, "tmp", nullptr)) {
			error = "Could not save a video of the overlay";
			return false;
		}
		error.clear();
	}
	layer.file = file;
	return true;
}

// Make a scene from the answer, its pictures included, and hand it out.
bool NativeFeed::take(const std::string &json, bool &pending, std::string &error)
{
	const QJsonObject data = parse(json);
	auto scene = std::make_shared<NativeScene>();
	scene->width = static_cast<uint32_t>(data[QLatin1String("width")].toInt());
	scene->height = static_cast<uint32_t>(data[QLatin1String("height")].toInt());
	scene->name = text_of(data, "name");
	if (!data[QLatin1String("layers")].isArray() || !scene->width || !scene->height || scene->width > 16384 ||
	    scene->height > 16384) {
		error = "Unexpected answer from gleem.gg";
		return false;
	}
	pending = data[QLatin1String("pending")].toBool();

	std::string addresses;
	std::string signature = std::to_string(scene->width) + "x" + std::to_string(scene->height);
	for (const QJsonValue value : data[QLatin1String("layers")].toArray()) {
		const QJsonObject item = value.toObject();
		const std::string type = text_of(item, "type");
		NativeLayer layer;
		layer.x = item[QLatin1String("x")].toDouble();
		layer.y = item[QLatin1String("y")].toDouble();
		layer.width = item[QLatin1String("width")].toDouble();
		layer.height = item[QLatin1String("height")].toDouble();
		char place[160];
		snprintf(place, sizeof(place), "|%s %.2f %.2f %.2f %.2f", type.c_str(), layer.x, layer.y, layer.width,
			 layer.height);
		signature += place;

		if (type == "picture") {
			layer.type = NativeLayer::Type::Picture;
			layer.key = text_of(item, "key");
			signature += layer.key;
		} else if (type == "page") {
			layer.type = NativeLayer::Type::Page;
			layer.url = text_of(item, "url");
			if (!layer.url.empty() && !is_web_address(layer.url)) {
				error = "Unexpected answer from gleem.gg";
				return false;
			}
			addresses += layer.url + "\n";
		} else if (type == "video") {
			layer.type = NativeLayer::Type::Video;
			layer.key = text_of(item, "key");
			if (!is_key(layer.key)) {
				error = "Unexpected answer from gleem.gg";
				return false;
			}
			layer.video_url = text_of(item, "video_url");
			layer.audio_url = text_of(item, "audio_url");
			layer.loop = item[QLatin1String("loop")].toBool();
			layer.fill = text_of(item, "fit") == "fill";
			signature += layer.key + (layer.loop ? " loop" : "") + (layer.fill ? " fill" : "");
			signature += read_look(layer, item);
		} else if (type == "slot") {
			layer.type = NativeLayer::Type::Slot;
			layer.id = text_of(item, "id");
			layer.name = text_of(item, "name");
			layer.slot = text_of(item, "slot");
			layer.rotation = item[QLatin1String("rotation")].toDouble();
			signature += " " + std::to_string(layer.rotation) + read_look(layer, item) + layer.id + "/" +
				     layer.slot + "/" + layer.name;
		} else {
			// A kind this version does not know.
			continue;
		}
		scene->layers.push_back(std::move(layer));
	}
	scene->signature = signature;
	{
		std::lock_guard lock(mutex_);
		if (scene_ && applied_ == signature + "\n" + addresses)
			return true;
	}
	bool pages = false;
	bool videos = false;
	bool complete = true;
	for (NativeLayer &layer : scene->layers) {
		if (layer.type == NativeLayer::Type::Picture && !download(layer, error)) {
			layer.file.clear();
			complete = false;
		}
		pages = pages || (layer.type == NativeLayer::Type::Page && !layer.url.empty());
		videos = videos || layer.type == NativeLayer::Type::Video;
	}
	if (pages)
		start_browser();
	if (stopping_)
		return false;
	// The first time the rest does not wait for a video or a picture that is
	// not to be had; a change does, with the scene before it still on.
	if ((videos || !complete) && !this->scene())
		publish(std::make_shared<NativeScene>(*scene));
	if (!complete)
		return false;
	std::string without;
	for (NativeLayer &layer : scene->layers) {
		if (layer.type != NativeLayer::Type::Video)
			continue;
		// Not again at once, over the connection that streams.
		Failure &failure = failures_[layer.key];
		if (Clock::now() >= failure.retry_at && download_video(layer, error)) {
			failures_.erase(layer.key);
			continue;
		}
		if (stopping_)
			return false;
		if (Clock::now() >= failure.retry_at) {
			failure.count++;
			failure.retry_at = Clock::now() + std::min(video_retry * (1 << std::min(failure.count, 6)),
								   std::chrono::seconds(600));
			obs_log(LOG_WARNING, "Could not load a video of an overlay (attempt %d)", failure.count);
		}
		// A change waits for its videos, but not for one that never comes.
		if (failure.count < 3) {
			if (error.empty())
				error = "Could not load a video of the overlay";
			return false;
		}
		without += "\nwithout " + layer.key;
	}
	error.clear();
	{
		std::lock_guard lock(mutex_);
		const std::string applied = signature + "\n" + addresses + without;
		if (applied_ == applied)
			return true;
		applied_ = applied;
	}
	publish(scene);
	return true;
}

void NativeFeed::publish(std::shared_ptr<const NativeScene> scene)
{
	std::lock_guard callbacks_lock(callbacks_mutex_);
	{
		std::lock_guard lock(mutex_);
		scene_ = scene;
	}
	for (const auto &[owner, callback] : callbacks_)
		callback(scene);
}

void NativeFeed::run()
{
	GleemAccount &account = GleemAccount::instance();
	load_saved();
	Clock::time_point pending_since{};

	while (!stopping_) {
		const uint64_t sign_in = account.sign_in_count();
		std::string json;
		std::string error;
		bool pending = false;
		FetchResult result = account.overlay_scene(overlay_, layout_, json, error, &stopping_);
		if (stopping_)
			return;
		if (result == FetchResult::Ok) {
			pending = parse(json)[QLatin1String("pending")].toBool();
			if (!pending)
				pending_since = {};
			else if (pending_since == Clock::time_point{})
				pending_since = Clock::now();
			const bool wait = pending && scene() && Clock::now() - pending_since < pending_patience;
			if (!wait) {
				if (take(json, pending, error)) {
					if (!pending)
						save(json);
				} else if (!stopping_) {
					result = FetchResult::Failed;
				}
			}
		}

		{
			std::lock_guard lock(mutex_);
			const bool news = waiting_ || result != result_ || error != error_;
			waiting_ = false;
			if (news && result != FetchResult::Ok)
				obs_log(LOG_WARNING, "Could not load the scene of an overlay: %s",
					error.empty() ? "not available" : error.c_str());
			result_ = result;
			error_ = error;
		}
		std::function<void()> changed;
		{
			std::lock_guard lock(feeds_mutex);
			changed = changed_callback;
		}
		if (changed)
			changed();

		const Clock::time_point checked = Clock::now();
		std::unique_lock lock(mutex_);
		while (!stopping_ && !check_now_) {
			const auto interval = pending || being_edited ? check_pending
					      : viewers_ > 0          ? check_watched
								      : check_hidden;
			if (Clock::now() - checked >= interval)
				break;
			// Signing in makes what was refused worth another try.
			if (account.sign_in_count() != sign_in)
				break;
			wake_.wait_for(lock, std::chrono::seconds(1));
		}
		check_now_ = false;
	}
}
