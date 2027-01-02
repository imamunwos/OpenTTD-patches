/** @file ground_painter.h PROTOTYPE: paints grass, soil, shores and sea instead of the ground sprites. */
#ifndef GROUND_PAINTER_H
#define GROUND_PAINTER_H
#include "gfx_type.h"
#include "tile_type.h"
#include <array>
#include <vector>
struct PaintedTile {
	std::array<Point, 4> corners; ///< N, W, E, S in viewport coordinates.
	int x, y;
	int split; ///< Diagonal N-S or W-E.
	bool rocky = false, reef = false;
	std::array<std::array<float, 4>, 4> height, land, wide, soil; ///< [x][y], of the corners from one before the tile.
};
bool IsGroundPainterEnabled();
bool IsPaintedTile(TileIndex tile);
PaintedTile MakePaintedTile(TileIndex tile);
struct PaintBuffer {
	int width = 0, height = 0;
	std::vector<Colour> pixels; ///< Alpha 0 where nothing was painted.
	void Paint(const DrawPixelInfo &dpi, const std::vector<PaintedTile> &tiles);
};
Colour GetGrassColour(int px, int py, int zoom);
#endif
