/*
 * Ken Burns Slideshow for OBS Studio
 * Copyright (C) 2026 jawngee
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

#include "ken-burns-core.hpp"

#include <string>

namespace kb {

/*
 * Reads image dimensions from container headers without decoding pixels.
 * Supports PNG, JPEG, GIF, BMP, WebP, PSD, and TGA. Returns false when the
 * header is malformed or the format is unknown; callers can fall back to libobs.
 */
bool probe_image_dimensions(const std::string &path, Dimensions *dimensions);

} // namespace kb
