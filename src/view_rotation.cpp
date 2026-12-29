/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file view_rotation.cpp Rotation of the displayed map in steps of 90 degrees. */

#include "stdafx.h"
#include "view_rotation.h"
#include "house.h"
#include "industry.h"
#include "town.h"
#include "town_map.h"

#include "safeguards.h"

bool _view_callbacks = false;

/* Check that the rotations are consistent with each other. */
static_assert(ViewRotation::Rotate(Direction::N, 1) == Direction::E);
static_assert(ViewRotation::Rotate(DiagDirection::NE, 1) == DiagDirection::SE);
static_assert(ViewRotation::Rotate(Corner::N, 1) == Corner::E);
static_assert(ViewRotation::Rotate(SLOPE_NE, 1) == SLOPE_SE);
static_assert(ViewRotation::Rotate(SLOPE_STEEP_N, 1) == SLOPE_STEEP_E);
static_assert(ViewRotation::Rotate(static_cast<Slope>(SLOPE_N | SLOPE_HALFTILE_N), 1) == static_cast<Slope>(SLOPE_E | SLOPE_HALFTILE_E));
static_assert(ViewRotation::Rotate(ROAD_NW, 1) == ROAD_NE);
static_assert(ViewRotation::Rotate(ROAD_SE, 1) == ROAD_SW);
static_assert(ViewRotation::Rotate(TRACK_UPPER, 1) == TRACK_RIGHT);
static_assert(ViewRotation::Rotate(TRACK_LEFT, 3) == TRACK_LOWER);
static_assert(ViewRotation::Rotate(TRACK_BIT_3WAY_NE, 1) == TRACK_BIT_3WAY_SE);
static_assert(ViewRotation::Rotate(TRACKDIR_UPPER_E, 2) == TRACKDIR_LOWER_W);
static_assert(ViewRotation::Rotate(TRACKDIR_X_NE, 4) == TRACKDIR_X_NE);
static_assert(ViewRotation::Rotate(Foundation::RailW, 1) == Foundation::RailN);

/**
 * Get the tiles covered by the building on a tile.
 * @param tile Tile of a house or an industry.
 * @return The covered area, or an area without tiles when there are no parts to exchange.
 */
static TileArea GetBuildingArea(TileIndex tile)
{
	if (IsTileType(tile, TileType::House)) {
		HouseID house = GetHouseType(tile);
		const TileIndex north = tile + GetHouseNorthPart(house); // modifies 'house'
		const BuildingFlags flags = HouseSpec::Get(house)->building_flags;
		if (!flags.Any(BUILDING_HAS_2_TILES)) return {};
		return TileArea(north, flags.Any(BUILDING_2_TILES_X) ? 2 : 1, flags.Any(BUILDING_2_TILES_Y) ? 2 : 1);
	}
	if (IsTileType(tile, TileType::Industry)) return Industry::GetByTile(tile)->location;
	return {};
}

/**
 * Check whether two tiles are part of the same building.
 * @param a Tile with a house or an industry.
 * @param b Any tile within the area of the building.
 * @return True iff both belong to the same building.
 */
static bool IsSameBuilding(TileIndex a, TileIndex b)
{
	if (!IsTileType(b, GetTileType(a))) return false;
	if (IsTileType(a, TileType::Industry)) return GetIndustryIndex(a) == GetIndustryIndex(b);
	return true;
}

/**
 * Get what to draw on a tile of a house or an industry in the rotated view.
 * @param tile Tile to draw.
 * @return The part to draw.
 */
ViewBuildingPart GetViewBuildingPart(TileIndex tile)
{
	if (_view_rotation == 0) return {tile, false};
	const TileArea area = GetBuildingArea(tile);
	if (area.w * area.h <= 1) return {tile, false};

	const bool mirrored = IsViewAxisSwapped() && area.w != area.h;
	Point pos = WorldToViewInRect(TileX(tile) - TileX(area.tile), TileY(tile) - TileY(area.tile), area.w, area.h);
	if (mirrored) std::swap(pos.x, pos.y);
	const TileIndex part = area.tile + TileDiffXY(pos.x, pos.y);
	/* The area of an industry is not necessarily filled. */
	if (!IsSameBuilding(tile, part)) return {tile, false};
	return {part, mirrored};
}

/**
 * Get the tile on which a part of a house or an industry is shown in the rotated view.
 * This is the inverse of #GetViewBuildingPart.
 * @param part Tile of the part.
 * @return Tile where it is drawn.
 */
TileIndex GetViewBuildingTile(TileIndex part)
{
	if (_view_rotation == 0) return part;
	const TileArea area = GetBuildingArea(part);
	if (area.w * area.h <= 1) return part;

	Point pos = {static_cast<int>(TileX(part) - TileX(area.tile)), static_cast<int>(TileY(part) - TileY(area.tile))};
	if (IsViewAxisSwapped() && area.w != area.h) std::swap(pos.x, pos.y);
	pos = ViewToWorldInRect(pos.x, pos.y, area.w, area.h);
	const TileIndex tile = area.tile + TileDiffXY(pos.x, pos.y);
	return IsSameBuilding(part, tile) ? tile : part;
}
