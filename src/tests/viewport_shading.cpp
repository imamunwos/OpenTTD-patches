/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file viewport_shading.cpp Tests for the shadows of sprites. */

#include "../stdafx.h"

#include "../3rdparty/catch2/catch.hpp"

#include "../viewport_shading.h"
#include "../zoom_func.h"

#include "../safeguards.h"

/** Get the outline of a box on a square tile of 64 by 32 pixels. */
static std::vector<bool> MakeBox(int box_height)
{
	std::vector<bool> solid(static_cast<size_t>(64) * (32 + box_height));
	for (int x = 0; x < 64; x++) {
		const int half = (x < 32 ? x : 63 - x) / 2;
		for (int y = 15 - half; y <= 16 + half + box_height; y++) solid[static_cast<size_t>(y) * 64 + x] = true;
	}
	return solid;
}

/** Get the leftmost column with a visible shadow, relative to the position of the sprite. */
static int GetLeftEdge(const SpriteShadow &shadow)
{
	int edge = shadow.width;
	for (int y = 0; y < shadow.height; y++) {
		for (int x = 0; x < shadow.width; x++) {
			if (shadow.cover[static_cast<size_t>(y) * shadow.width + x] >= 128) edge = std::min(edge, x);
		}
	}
	return edge + shadow.left;
}

TEST_CASE("MakeSpriteShadow - an empty sprite has no shadow")
{
	CHECK(MakeSpriteShadow(std::vector<bool>(64), 8, 8, 0, 0, ZoomLevel::Normal).width == 0);
}

TEST_CASE("MakeSpriteShadow - something flat only covers the ground below it")
{
	const SpriteShadow shadow = MakeSpriteShadow(MakeBox(0), 64, 32, -32, 0, ZoomLevel::Normal);
	CHECK(GetLeftEdge(shadow) >= -34);
}

TEST_CASE("MakeSpriteShadow - the shadow of a box grows with its height, up to the limit")
{
	const int low = GetLeftEdge(MakeSpriteShadow(MakeBox(20), 64, 52, -32, -20, ZoomLevel::Normal));
	const int high = GetLeftEdge(MakeSpriteShadow(MakeBox(60), 64, 92, -32, -60, ZoomLevel::Normal));
	const int highest = GetLeftEdge(MakeSpriteShadow(MakeBox(400), 64, 432, -32, -400, ZoomLevel::Normal));
	CHECK(low < -36);
	CHECK(high < low - 15);
	CHECK(highest < high);
	CHECK(highest >= -32 - UnScaleByZoom(MAX_SHADOW_LENGTH, ZoomLevel::Normal) - 3);
}
