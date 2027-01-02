/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file ground_painter.cpp Tests for what is painted on the tiles of the map. */

#include "../stdafx.h"

#include "../3rdparty/catch2/catch.hpp"

#include "../clear_map.h"
#include "../ground_painter.h"
#include "../settings_type.h"
#include "../table/sprites.h"
#include "../tree_map.h"
#include "../water_map.h"

#include "../safeguards.h"

TEST_CASE("ReadGroundInfo - natural tiles are painted")
{
	AllocateMap(64, 64);
	_settings_game.game_creation.landscape = LandscapeType::Temperate;
	const TileIndex tile = TileXY(10, 10);

	MakeClear(tile, ClearGround::Grass, 3);
	CHECK(ReadGroundInfo(tile) == GroundInfo{GroundKind::Land, 0, 0, 0, 0});
	MakeClear(tile, ClearGround::Grass, 0);
	CHECK(ReadGroundInfo(tile).soil == 3);
	MakeClear(tile, ClearGround::Rocks, 3);
	CHECK(ReadGroundInfo(tile).kind == GroundKind::Rocks);
	MakeTree(tile, TREE_TEMPERATE, 1, TreeGrowthStage::Grown, TreeGround::Grass, 3);
	CHECK(ReadGroundInfo(tile).kind == GroundKind::Land);

	MakeClear(tile, ClearGround::Fields, 3);
	CHECK(ReadGroundInfo(tile).kind == GroundKind::Fields);
	CHECK_FALSE(IsPaintedGround(GroundKind::Fields));
	CHECK_FALSE(IsPaintedGround(GroundKind::Sprites));
	DeallocateMap();
}

TEST_CASE("ReadGroundInfo - kinds of water")
{
	AllocateMap(64, 64);
	_settings_game.game_creation.landscape = LandscapeType::Temperate;
	const TileIndex tile = TileXY(10, 10);

	MakeSea(tile);
	CHECK(ReadGroundInfo(tile).kind == GroundKind::Sea);
	MakeRiver(tile, 0);
	CHECK(ReadGroundInfo(tile).kind == GroundKind::River);
	MakeCanal(tile, OWNER_NONE, 0);
	CHECK(ReadGroundInfo(tile).kind == GroundKind::Canal);

	/* Water above sea level has banks, whatever its class is. */
	MakeSea(tile);
	for (uint y = 10; y <= 11; y++) {
		for (uint x = 10; x <= 11; x++) SetTileHeight(TileXY(x, y), 1);
	}
	CHECK(ReadGroundInfo(tile).kind == GroundKind::River);
	DeallocateMap();
}

TEST_CASE("IsGroundSpriteReplaced - only the ground itself is left out")
{
	CHECK(IsGroundSpriteReplaced(SPR_FLAT_BARE_LAND));
	CHECK(IsGroundSpriteReplaced(SPR_FLAT_GRASS_TILE));
	CHECK(IsGroundSpriteReplaced(SPR_FLAT_WATER_TILE));
	CHECK(IsGroundSpriteReplaced(SPR_FLAT_SNOW_DESERT_TILE + 18));
	CHECK_FALSE(IsGroundSpriteReplaced(SPR_FLAT_SNOW_DESERT_TILE + 19));
	CHECK_FALSE(IsGroundSpriteReplaced(SPR_IMG_BUOY));
	CHECK_FALSE(IsGroundSpriteReplaced(SPR_CANAL_DIKES_BASE));
}
