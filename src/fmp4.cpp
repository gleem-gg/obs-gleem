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

#include "fmp4.hpp"

#include <algorithm>
#include <cstdint>

namespace {

struct Box {
	std::string type;
	// With its header.
	std::string data;
};

uint32_t read32(const std::string &data, size_t at)
{
	uint32_t value = 0;
	for (size_t i = 0; i < 4; i++)
		value = value << 8 | static_cast<uint8_t>(data[at + i]);
	return value;
}

void write32(std::string &data, size_t at, uint32_t value)
{
	for (size_t i = 0; i < 4; i++)
		data[at + i] = static_cast<char>(value >> (24 - 8 * i) & 0xFF);
}

// The boxes from `at` on; false when they do not add up.
bool read_boxes(const std::string &data, size_t at, std::vector<Box> &boxes)
{
	while (at < data.size()) {
		if (data.size() - at < 8)
			return false;
		// 0 and 1 stand for sizes no piece of a video needs.
		const size_t size = read32(data, at);
		if (size < 8 || size > data.size() - at)
			return false;
		boxes.push_back({data.substr(at + 4, 4), data.substr(at, size)});
		at += size;
	}
	return true;
}

std::string box(const std::string &type, const std::string &content)
{
	std::string data(4, '\0');
	write32(data, 0, static_cast<uint32_t>(content.size() + 8));
	return data + type + content;
}

const Box *find(const std::vector<Box> &boxes, const char *type)
{
	const auto found = std::find_if(boxes.begin(), boxes.end(), [&](const Box &b) { return b.type == type; });
	return found == boxes.end() ? nullptr : &*found;
}

bool set_track(std::string &data, size_t at, uint32_t track)
{
	if (data.size() < at + 4)
		return false;
	write32(data, at, track);
	return true;
}

// A box again with the track number in one kind of box inside it set.
bool renumber(std::string &data, const std::string &inside, uint32_t track)
{
	std::vector<Box> boxes;
	if (!read_boxes(data, 8, boxes))
		return false;
	std::string content;
	for (Box &b : boxes) {
		if (b.type == inside) {
			// The track number sits behind two dates in a track header.
			const bool long_dates = inside == "tkhd" && b.data.size() > 8 && b.data[8] == 1;
			const size_t at = inside != "tkhd" ? 12 : long_dates ? 28 : 20;
			if (!set_track(b.data, at, track))
				return false;
		} else if (b.type == "traf" && !renumber(b.data, inside, track)) {
			return false;
		}
		content += b.data;
	}
	data = box(data.substr(4, 4), content);
	return true;
}

struct Header {
	std::string ftyp;
	std::string mvhd;
	std::string trak;
	std::string trex;
};

// Reads the header of a file with one track, and gives that a number.
bool read_header(const std::string &data, uint32_t track, Header &header)
{
	std::vector<Box> top;
	std::vector<Box> moov;
	std::vector<Box> mvex;
	if (!read_boxes(data, 0, top))
		return false;
	const Box *ftyp_box = find(top, "ftyp");
	const Box *moov_box = find(top, "moov");
	if (!ftyp_box || !moov_box || !read_boxes(moov_box->data, 8, moov))
		return false;
	const Box *mvhd = find(moov, "mvhd");
	const Box *trak = find(moov, "trak");
	const Box *mvex_box = find(moov, "mvex");
	if (!mvhd || !trak || !mvex_box || !read_boxes(mvex_box->data, 8, mvex))
		return false;
	const Box *trex = find(mvex, "trex");
	if (!trex)
		return false;
	header = {ftyp_box->data, mvhd->data, trak->data, trex->data};
	return renumber(header.trak, "tkhd", track) && set_track(header.trex, 12, track);
}

bool add_piece(const std::string &data, uint32_t track, std::string &out)
{
	std::vector<Box> boxes;
	if (!read_boxes(data, 0, boxes))
		return false;
	// The rest only helps a player that streams.
	for (Box &b : boxes) {
		if (b.type == "moof" && !renumber(b.data, "tfhd", track))
			return false;
		if (b.type == "moof" || b.type == "mdat")
			out += b.data;
	}
	return true;
}

} // namespace

std::string join_fmp4(const std::vector<std::string> &picture, const std::vector<std::string> &sound)
{
	constexpr uint32_t picture_track = 1;
	constexpr uint32_t sound_track = 2;
	Header first;
	Header second;
	if (picture.size() < 2 || !read_header(picture[0], picture_track, first))
		return {};
	if (!sound.empty() && !read_header(sound[0], sound_track, second))
		return {};
	// The number the next track would get closes the movie header.
	if (!set_track(first.mvhd, first.mvhd.size() - 4, sound_track + 1))
		return {};

	std::string out =
		first.ftyp + box("moov", first.mvhd + first.trak + second.trak + box("mvex", first.trex + second.trex));
	for (size_t i = 1; i < std::max(picture.size(), sound.size()); i++) {
		if (i < picture.size() && !add_piece(picture[i], picture_track, out))
			return {};
		if (i < sound.size() && !add_piece(sound[i], sound_track, out))
			return {};
	}
	return out;
}
