/* SPDX-License-Identifier: GPL-2.0-or-later */
/** @file level_links.h Where track and road at different elevations can be joined, and what lies above each other on a tile. */

#ifndef LEVEL_LINKS_H
#define LEVEL_LINKS_H

#include <vector>
#include "direction_type.h"
#include "strings_type.h"
#include "tile_type.h"

/** A side of a tile where laid track or road ends without continuing on the next tile. */
struct LevelLinkEnd {
	TileIndex tile;
	int level; ///< Elevation at that side.
	DiagDirection side;
	bool road;
	uint32_t type; ///< Rail type label or RoadType.

	bool operator==(const LevelLinkEnd &) const = default;
};

/** The places marked in the underground and elevated view. */
struct LevelLinks {
	std::vector<LevelLinkEnd> ends;
	std::vector<TileIndex> joints; ///< Tiles where a single slope joins an end of the selected level with one of the next level.

	bool operator==(const LevelLinks &) const = default;
};
extern LevelLinks _level_links;

void UpdateLevelLinks();

/** What one elevation of a tile holds. */
struct LevelListRow {
	int level;
	StringID content; ///< STR_LEVEL_LIST_EMPTY when there is nothing.

	bool operator==(const LevelListRow &) const = default;
};
std::vector<LevelListRow> GetLevelList(TileIndex tile, size_t count);

#endif /* LEVEL_LINKS_H */
