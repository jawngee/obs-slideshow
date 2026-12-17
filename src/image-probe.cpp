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

#include "image-probe.hpp"

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>

namespace kb {

namespace {

constexpr uint32_t kMaxProbeDimension = 32768;

bool has_extension(const std::string &path, const char *extension)
{
	const size_t dot = path.find_last_of('.');
	const size_t slash = path.find_last_of("/\\");
	if (dot == std::string::npos || (slash != std::string::npos && dot < slash))
		return false;
	const std::string ext = path.substr(dot);
	const size_t n = std::strlen(extension);
	if (ext.size() != n)
		return false;
	for (size_t i = 0; i < n; ++i) {
		if (std::tolower(static_cast<unsigned char>(ext[i])) !=
		    std::tolower(static_cast<unsigned char>(extension[i])))
			return false;
	}
	return true;
}

uint16_t u16_le(const uint8_t *p)
{
	return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint16_t u16_be(const uint8_t *p)
{
	return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t u24_le(const uint8_t *p)
{
	return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
	       (static_cast<uint32_t>(p[2]) << 16);
}

uint32_t u32_le(const uint8_t *p)
{
	return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
	       (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

uint32_t u32_be(const uint8_t *p)
{
	return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
	       (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

bool valid(uint32_t width, uint32_t height, Dimensions *out)
{
	if (width == 0 || height == 0 || width > kMaxProbeDimension || height > kMaxProbeDimension)
		return false;
	out->width = width;
	out->height = height;
	return true;
}

bool read_at(std::ifstream &file, std::streamoff offset, uint8_t *data, size_t size)
{
	file.clear();
	file.seekg(offset, std::ios::beg);
	if (!file)
		return false;
	file.read(reinterpret_cast<char *>(data), static_cast<std::streamsize>(size));
	return file.gcount() == static_cast<std::streamsize>(size);
}

bool probe_png(std::ifstream &file, Dimensions *out)
{
	uint8_t h[24];
	if (!read_at(file, 0, h, sizeof(h)))
		return false;
	static const uint8_t sig[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
	if (std::memcmp(h, sig, sizeof(sig)) != 0 || std::memcmp(h + 12, "IHDR", 4) != 0)
		return false;
	return valid(u32_be(h + 16), u32_be(h + 20), out);
}

bool probe_gif(std::ifstream &file, Dimensions *out)
{
	uint8_t h[10];
	if (!read_at(file, 0, h, sizeof(h)))
		return false;
	if (std::memcmp(h, "GIF87a", 6) != 0 && std::memcmp(h, "GIF89a", 6) != 0)
		return false;
	return valid(u16_le(h + 6), u16_le(h + 8), out);
}

bool probe_bmp(std::ifstream &file, Dimensions *out)
{
	uint8_t h[26];
	if (!read_at(file, 0, h, sizeof(h)) || h[0] != 'B' || h[1] != 'M')
		return false;
	const uint32_t header_size = u32_le(h + 14);
	if (header_size == 12) {
		return valid(u16_le(h + 18), u16_le(h + 20), out);
	}
	if (header_size < 40)
		return false;
	const int32_t width = static_cast<int32_t>(u32_le(h + 18));
	const int32_t height = static_cast<int32_t>(u32_le(h + 22));
	if (width <= 0 || height == 0 || height == std::numeric_limits<int32_t>::min())
		return false;
	return valid(static_cast<uint32_t>(width), static_cast<uint32_t>(std::abs(height)), out);
}

bool probe_webp(std::ifstream &file, Dimensions *out)
{
	uint8_t h[30] = {};
	file.clear();
	file.seekg(0, std::ios::beg);
	if (!file)
		return false;
	file.read(reinterpret_cast<char *>(h), sizeof(h));
	const std::streamsize got = file.gcount();
	if (got < 16 || std::memcmp(h, "RIFF", 4) != 0 || std::memcmp(h + 8, "WEBP", 4) != 0)
		return false;
	if (std::memcmp(h + 12, "VP8X", 4) == 0) {
		if (got < 30)
			return false;
		return valid(u24_le(h + 24) + 1, u24_le(h + 27) + 1, out);
	}
	if (std::memcmp(h + 12, "VP8 ", 4) == 0) {
		if (got < 30 || h[23] != 0x9D || h[24] != 0x01 || h[25] != 0x2A)
			return false;
		return valid(u16_le(h + 26) & 0x3FFFu, u16_le(h + 28) & 0x3FFFu, out);
	}
	if (std::memcmp(h + 12, "VP8L", 4) == 0) {
		if (got < 25 || h[20] != 0x2F)
			return false;
		const uint32_t bits = u32_le(h + 21);
		return valid((bits & 0x3FFFu) + 1, ((bits >> 14) & 0x3FFFu) + 1, out);
	}
	return false;
}

bool probe_psd(std::ifstream &file, Dimensions *out)
{
	uint8_t h[26];
	if (!read_at(file, 0, h, sizeof(h)) || std::memcmp(h, "8BPS", 4) != 0)
		return false;
	if (u16_be(h + 4) != 1)
		return false;
	return valid(u32_be(h + 18), u32_be(h + 14), out);
}

bool probe_tga(std::ifstream &file, Dimensions *out)
{
	uint8_t h[18];
	if (!read_at(file, 0, h, sizeof(h)))
		return false;
	const uint8_t color_map_type = h[1];
	const uint8_t image_type = h[2];
	const bool is_color_mapped = image_type == 1 || image_type == 9;
	const bool is_true_color = image_type == 2 || image_type == 10;
	const bool is_gray = image_type == 3 || image_type == 11;
	if (!is_color_mapped && !is_true_color && !is_gray)
		return false;
	if (color_map_type > 1 || (is_color_mapped && color_map_type != 1))
		return false;
	const uint8_t depth = h[16];
	if (is_true_color && depth != 15 && depth != 16 && depth != 24 && depth != 32)
		return false;
	if (is_color_mapped && depth != 8)
		return false;
	if (is_gray && depth != 8)
		return false;
	return valid(u16_le(h + 12), u16_le(h + 14), out);
}

bool is_sof_marker(uint8_t marker)
{
	switch (marker) {
	case 0xC0:
	case 0xC1:
	case 0xC2:
	case 0xC3:
	case 0xC5:
	case 0xC6:
	case 0xC7:
	case 0xC9:
	case 0xCA:
	case 0xCB:
	case 0xCD:
	case 0xCE:
	case 0xCF:
		return true;
	default:
		return false;
	}
}

bool probe_jpeg(std::ifstream &file, Dimensions *out)
{
	uint8_t soi[2];
	if (!read_at(file, 0, soi, sizeof(soi)) || soi[0] != 0xFF || soi[1] != 0xD8)
		return false;

	file.clear();
	file.seekg(0, std::ios::end);
	const std::streamoff file_size = file.tellg();
	file.seekg(2, std::ios::beg);

	auto next_byte = [&](uint8_t *value) -> bool {
		char c;
		if (!file.get(c))
			return false;
		*value = static_cast<uint8_t>(c);
		return true;
	};

	for (int segments = 0; segments < 4096; ++segments) {
		uint8_t byte = 0;
		/* Scan to the next 0xFF marker introducer. */
		for (;;) {
			if (!next_byte(&byte))
				return false;
			if (byte == 0xFF)
				break;
		}
		uint8_t marker = 0;
		do {
			if (!next_byte(&marker))
				return false;
		} while (marker == 0xFF);
		if (marker == 0x00)
			continue;
		if (marker == 0xD8 || marker == 0x01 || (marker >= 0xD1 && marker <= 0xD7))
			continue;
		if (marker == 0xD9 || marker == 0xDA)
			return false;

		uint8_t length_bytes[2];
		if (!next_byte(&length_bytes[0]) || !next_byte(&length_bytes[1]))
			return false;
		const uint16_t length = u16_be(length_bytes);
		if (length < 2)
			return false;

		if (is_sof_marker(marker)) {
			uint8_t sof[5];
			if (!next_byte(&sof[0]) || !next_byte(&sof[1]) || !next_byte(&sof[2]) ||
			    !next_byte(&sof[3]) || !next_byte(&sof[4]))
				return false;
			const uint32_t height = u16_be(sof + 1);
			const uint32_t width = u16_be(sof + 3);
			return valid(width, height, out);
		}

		const std::streamoff position = file.tellg();
		if (position < 0)
			return false;
		const std::streamoff next = position + static_cast<std::streamoff>(length) - 2;
		if (next >= file_size)
			return false;
		file.seekg(next, std::ios::beg);
		if (!file)
			return false;
	}
	return false;
}

} // namespace

bool probe_image_dimensions(const std::string &path, Dimensions *dimensions)
{
	if (!dimensions)
		return false;
	std::ifstream file(path, std::ios::binary);
	if (!file)
		return false;

	if (has_extension(path, ".png"))
		return probe_png(file, dimensions);
	if (has_extension(path, ".jpg") || has_extension(path, ".jpeg"))
		return probe_jpeg(file, dimensions);
	if (has_extension(path, ".gif"))
		return probe_gif(file, dimensions);
	if (has_extension(path, ".bmp"))
		return probe_bmp(file, dimensions);
	if (has_extension(path, ".webp"))
		return probe_webp(file, dimensions);
	if (has_extension(path, ".psd"))
		return probe_psd(file, dimensions);
	if (has_extension(path, ".tga"))
		return probe_tga(file, dimensions);
	return false;
}

} // namespace kb
