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

#include <obs-module.h>

#include <string>
#include <utility>
#include <vector>

inline constexpr const char *slot_source_id = "gleem_slot";

void register_slot_source();

// The sources a slot can show, by uuid and name, as OBS lists them.
std::vector<std::pair<std::string, std::string>> slot_choices(obs_source_t *slot);

// The kind of OBS source a slot is made for on this computer ("camera" gives
// a capture device), or empty when this OBS has none.
std::string slot_source_kind(const std::string &slot);

// What OBS calls a kind of source, or null when this OBS does not have it.
const char *source_kind_name(const char *kind);

// Put an OBS source, by uuid, into a slot; empty takes it out.
void set_slot_choice(obs_source_t *slot, const std::string &uuid);

// Whether a source is what a slot of this kind ("camera", "game", ...) is meant
// for. A slot without a kind takes everything.
bool slot_takes(const std::string &slot, obs_source_t *source);

// What a slot shows right now, by uuid, or empty.
std::string slot_shown(obs_source_t *slot);

// Whether a slot passes the sound of its source on.
void set_slot_sound(obs_source_t *slot, bool on);

// A source made for a slot is in no scene, so it would be gone for good with
// another choice or a deleted slot, also after undoing that. All that slots
// have shown stay until this, before the scene collection closes.
void release_slot_choices();

// Make a new source of the kind the slot is for and put it in. Returns a
// reference, or null when that is not possible.
obs_source_t *create_slot_choice(obs_source_t *slot);

// The same for a given kind of source and its first settings.
obs_source_t *create_slot_choice(obs_source_t *slot, const std::string &kind, obs_data_t *first_settings);

// Whether a slot can show a source: it has a picture and is not Gleem's own.
bool slot_can_show(obs_source_t *source);
