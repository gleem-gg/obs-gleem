/*
 * obs-gleem
 * Copyright (C) 2026 Anikeen UG (haftungsbeschränkt) & Co. KG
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

#include <string>

// A pull URL carries its play ticket after ":play:". Anyone holding it can
// watch the stream, and OBS's Media Source logs its input whenever a
// connection fails. An overlay's address is as secret, and OBS's Browser
// Source names it with every error of the page. So every OBS log line passes
// through here first.
std::string redact_secrets(const std::string &text);

void install_log_redaction();
void remove_log_redaction();
