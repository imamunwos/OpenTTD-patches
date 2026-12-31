/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file widget_style.cpp Tests for the rounded corners of the flat look. */

#include "../stdafx.h"

#include "../3rdparty/catch2/catch.hpp"

#include "../widget_style.h"

#include "../safeguards.h"

TEST_CASE("RoundedCornerWeights - weights stay in range and are symmetric")
{
	for (int radius = 1; radius <= 16; radius++) {
		for (int border = 1; border <= 4; border++) {
			for (int y = 0; y < radius; y++) {
				for (int x = 0; x < radius; x++) {
					const RoundedCornerWeights w = GetRoundedCornerWeights(x, y, radius, border);
					CHECK(w.outside + w.border <= 256);
					const RoundedCornerWeights m = GetRoundedCornerWeights(y, x, radius, border);
					CHECK(w.outside == m.outside);
					CHECK(w.border == m.border);
				}
			}
		}
	}
}

TEST_CASE("RoundedCornerWeights - from outside via border to inside")
{
	CHECK(GetRoundedCornerWeights(0, 0, 8, 1).outside == 256);
	CHECK(GetRoundedCornerWeights(0, 7, 8, 1).border >= 248);
	const RoundedCornerWeights inside = GetRoundedCornerWeights(7, 7, 8, 1);
	CHECK(inside.outside == 0);
	CHECK(inside.border == 0);
}
