/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file test_view_rotation.cpp Tests for the rotation of the displayed map. */

#include "../stdafx.h"

#include "../3rdparty/catch2/catch.hpp"

#include "../direction_func.h"
#include "../road_func.h"
#include "../slope_func.h"
#include "../track_func.h"
#include "../view_rotation.h"

#include "../safeguards.h"

TEST_CASE("ViewRotation - directions agree with offsets")
{
	for (uint8_t turns = 0; turns < 4; turns++) {
		ScopedViewRotation rotation(turns);
		for (DiagDirection d = DiagDirection::Begin; d < DiagDirection::End; d++) {
			const TileIndexDiffC world = TileIndexDiffCByDiagDir(d);
			const TileIndexDiffC view = TileIndexDiffCByDiagDir(ToView(d));
			const Point delta = WorldToViewDelta(world.x, world.y);
			CHECK(delta.x == view.x);
			CHECK(delta.y == view.y);
			CHECK(ToWorld(ToView(d)) == d);
			CHECK(ToView(DiagDirToAxis(d)) == DiagDirToAxis(ToView(d)));
			CHECK(ToView(DiagDirToRoadBits(d)) == DiagDirToRoadBits(ToView(d)));
			CHECK(ToView(InclinedSlope(d)) == InclinedSlope(ToView(d)));
			CHECK(ToView(DiagDirToDir(d)) == DiagDirToDir(ToView(d)));
		}
	}
}

TEST_CASE("ViewRotation - tracks agree with directions")
{
	for (uint8_t turns = 0; turns < 4; turns++) {
		ScopedViewRotation rotation(turns);
		for (uint8_t i = 0; i < TRACKDIR_END; i++) {
			const Trackdir td = static_cast<Trackdir>(i);
			if (!IsValidTrackdir(td)) continue;
			CHECK(ToWorld(ToView(td)) == td);
			CHECK(TrackdirToExitdir(ToView(td)) == ToView(TrackdirToExitdir(td)));
			CHECK(TrackdirToTrack(ToView(td)) == ToView(TrackdirToTrack(td)));
			CHECK(ReverseTrackdir(ToView(td)) == ToView(ReverseTrackdir(td)));
			CHECK(TrackToTrackBits(ToView(TrackdirToTrack(td))) == ToView(TrackToTrackBits(TrackdirToTrack(td))));
		}
	}
}

TEST_CASE("ViewRotation - slopes agree with corners")
{
	for (uint8_t turns = 0; turns < 4; turns++) {
		ScopedViewRotation rotation(turns);
		for (uint8_t i = 0; i < 4; i++) {
			const Corner c = static_cast<Corner>(i);
			CHECK(ToView(SlopeWithOneCornerRaised(c)) == SlopeWithOneCornerRaised(ToView(c)));
			CHECK(ToView(SteepSlope(c)) == SteepSlope(ToView(c)));
			CHECK(ToView(HalftileFoundation(c)) == HalftileFoundation(ToView(c)));
			CHECK(ToView(SpecialRailFoundation(c)) == SpecialRailFoundation(ToView(c)));
			CHECK(ToView(HalftileSlope(SLOPE_FLAT, c)) == HalftileSlope(SLOPE_FLAT, ToView(c)));
			CHECK(ToWorld(ToView(c)) == c);
		}
	}
}

TEST_CASE("ViewRotation - positions in buildings")
{
	for (uint8_t turns = 0; turns < 4; turns++) {
		ScopedViewRotation rotation(turns);
		for (int x = 0; x < 3; x++) {
			for (int y = 0; y < 2; y++) {
				const Point view = WorldToViewInRect(x, y, 3, 2);
				CHECK((view.x >= 0 && view.x < (IsViewAxisSwapped() ? 2 : 3)));
				CHECK((view.y >= 0 && view.y < (IsViewAxisSwapped() ? 3 : 2)));
				const Point world = ViewToWorldInRect(view.x, view.y, 3, 2);
				CHECK(world.x == x);
				CHECK(world.y == y);
			}
		}
	}
}
