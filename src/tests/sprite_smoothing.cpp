/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file sprite_smoothing.cpp Tests for enlarging sprites without close-up artwork. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "../sprite_smoothing.h"

#include <vector>

#include "../safeguards.h"

/** Enlarge an image given as a function from pixel position to pixel. */
template <typename F>
static std::vector<SpriteLoader::CommonPixel> Enlarge(uint16_t width, uint16_t height, int16_t x_offs, uint passes, F pixel)
{
	std::vector<SpriteLoader::CommonPixel> source;
	for (int y = 0; y < height; y++) {
		for (int x = 0; x < width; x++) source.push_back(pixel(x, y));
	}
	std::vector<SpriteLoader::CommonPixel> result((static_cast<size_t>(width) << passes) * (height << passes));
	SpriteLoader::Sprite src{}, dest{};
	src.width = width;
	src.height = height;
	src.x_offs = x_offs;
	src.data = source.data();
	dest.width = width << passes;
	dest.height = height << passes;
	dest.data = result.data();
	SmoothEnlargeSprite(src, dest, passes);
	return result;
}

TEST_CASE("SmoothEnlargeSprite - plain areas are unchanged")
{
	const auto result = Enlarge(8, 8, 0, 2, [](int, int) { return SpriteLoader::CommonPixel{10, 200, 30, 255, 0}; });
	for (const auto &pixel : result) {
		CHECK(pixel.r == 10);
		CHECK(pixel.g == 200);
		CHECK(pixel.b == 30);
		CHECK(pixel.a == 255);
		CHECK(pixel.m == 0);
	}
}

TEST_CASE("SmoothEnlargeSprite - outlines are softened and recolourable pixels stay so")
{
	/* A disc of company colour. */
	const auto result = Enlarge(16, 16, 0, 2, [](int x, int y) {
		const int dx = 2 * x - 15, dy = 2 * y - 15;
		return dx * dx + dy * dy < 170 ? SpriteLoader::CommonPixel{0, 0, 0, 255, 0xC8} : SpriteLoader::CommonPixel{};
	});
	bool partial = false;
	for (const auto &pixel : result) {
		CHECK(pixel.m == (pixel.a == 0 ? pixel.m : 0xC8));
		if (pixel.a != 0 && pixel.a != 255) partial = true;
	}
	CHECK(partial);
	CHECK(result[0].a == 0);
	CHECK(result[32 * 64 + 32].a == 255);
}

TEST_CASE("SmoothEnlargeSprite - ground tiles keep their outline so that no gaps open between them")
{
	auto diamond = [](int x, int y) { return (x < 32 ? x : 63 - x) / 2 >= (y < 16 ? 15 - y : y - 15); };
	const auto result = Enlarge(64, 31, -31, 1, [&](int x, int y) {
		return diamond(x, y) ? SpriteLoader::CommonPixel{90, 90, 90, 255, 0} : SpriteLoader::CommonPixel{};
	});
	for (int y = 0; y < 62; y++) {
		for (int x = 0; x < 128; x++) CHECK(result[y * 128 + x].a == (diamond(x / 2, y / 2) ? 255 : 0));
	}
}
