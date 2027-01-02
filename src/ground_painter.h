/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */
/** @file ground_painter.h Grass, soil, snow, sand, shores and water which are painted instead of drawn with the sprites of the tiles. */

#ifndef GROUND_PAINTER_H
#define GROUND_PAINTER_H

#include "gfx_type.h"
#include "tile_type.h"

#include <array>
#include <vector>

/** What the painter shows on a tile. */
enum class GroundKind : uint8_t {
	Sprites, ///< Nothing; the sprites of the tile are its ground.
	Fields,  ///< Nothing, and the colours of the sprites have to stay as they are.
	Land,    ///< Grass, soil, snow or sand.
	Rocks,   ///< As land, with stones.
	Coast,   ///< A slope from the land into the sea.
	Sea,     ///< Flat water at sea level.
	Reef,    ///< Sea with stones.
	River,   ///< A river or lake, which has banks.
	Canal,   ///< Water up to the edges of the tile.
};

/** Everything which the painter has to know about a tile. */
struct GroundInfo {
	GroundKind kind = GroundKind::Sprites; ///< What to paint.
	uint8_t cover : 4 = 0;                 ///< How much of the tile lies under snow or sand, from 0 to 4.
	uint8_t soil : 4 = 0;                  ///< How much of the soil is visible, from 0 to 4.
	uint8_t height = 0;                    ///< Height of the northern corner.
	uint8_t land = 0;                      ///< Number of tiles which are not water in the 7x7 tiles around this one.

	bool operator==(const GroundInfo &) const = default;
};

/** Is the ground kind painted? */
inline bool IsPaintedGround(GroundKind kind) { return kind >= GroundKind::Land; }

/** Is the ground kind water, all over the tile? */
inline bool IsWaterGround(GroundKind kind) { return kind >= GroundKind::Sea; }

GroundInfo ReadGroundInfo(TileIndex tile);
bool IsGroundCompletelyPainted(TileIndex tile);
bool IsGroundSpriteReplaced(SpriteID image);

bool IsGroundPainterEnabled();
void ResetGroundPainter();
void ClearPaintedGround();
void QueueGroundUpdate(TileIndex tile);
void ProcessGroundUpdates();
bool CheckGroundPainterState();

bool GetPaintedGroundReady();
GroundKind GetPaintedGround(TileIndex tile);
Colour GetGrassColour(int x, int y, ZoomLevel zoom);

/** The painted ground of an area of the map. */
class PaintedGround {
public:
	static constexpr uint8_t ART = 1;       ///< Alpha of pixels which have to keep the colour of the sprites.
	static constexpr uint8_t GLITTER = 254; ///< Alpha of pixels which glitter in the sun.

	void Clear();
	void AddGridTile(int x, int y);
	void AddHiddenTile(int x, int y);

	void Paint(const DrawPixelInfo &dpi);
	bool IsPainted() const { return !this->pixels.empty(); }
	const Colour *GetRow(int y) const { return this->pixels.data() + static_cast<size_t>(y) * this->width; }

private:
	std::vector<Point> grid;    ///< Tiles of which the edges are shown, in view coordinates.
	std::vector<Point> hidden;  ///< Tiles which are not painted after all, in view coordinates.
	std::vector<Colour> pixels; ///< The painted pixels, with alpha 0 where nothing is painted.
	int width = 0;              ///< Width of #pixels.
	int height = 0;             ///< Height of #pixels.
};

#endif /* GROUND_PAINTER_H */
