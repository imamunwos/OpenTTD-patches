/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file viewport_shading.h Cast shadows, ground texture and colour grading which are added to the drawn map. */

#ifndef VIEWPORT_SHADING_H
#define VIEWPORT_SHADING_H

#include "core/geometry_type.hpp"
#include "gfx_type.h"
#include "ground_painter.h"
#include "zoom_type.h"

#include <array>
#include <memory>
#include <optional>
#include <vector>

/** The shadow which a sprite casts on flat ground. Positions are in cells, which are the pixels of the zoom level of the shadow. */
struct SpriteShadow {
	int left = 0;               ///< Left edge, relative to the position where the sprite is drawn.
	int top = 0;                ///< Top edge, relative to the position where the sprite is drawn.
	int width = 0;              ///< Width in cells.
	int height = 0;             ///< Height in cells.
	std::vector<uint8_t> cover; ///< How much of the light is taken away in each cell, 255 is all of the sunlight.
};

/** How far to the left of the tile or vehicle which casts it a shadow may reach, in viewport coordinates. */
static constexpr int MAX_SHADOW_LENGTH = 96 * ZOOM_BASE;

/** As #MAX_SHADOW_LENGTH, for vehicles. */
static constexpr int MAX_VEHICLE_SHADOW_LENGTH = 24 * ZOOM_BASE;

SpriteShadow MakeSpriteShadow(const std::vector<bool> &solid, int width, int height, int x_offs, int y_offs, ZoomLevel zoom);
std::shared_ptr<const SpriteShadow> GetSpriteShadow(SpriteID sprite, ZoomLevel zoom);
void ClearSpriteShadows();

std::optional<int> SetShadowGround(std::optional<int> ground);

/** Is the map to be drawn with shadows, ground texture and colour grading? */
bool IsViewportShadingEnabled();

/** The shading of an area of the map which is being drawn. */
class ViewportShading {
public:
	void Clear();
	bool IsActive() const { return this->active; }
	void Start(bool paint_ground)
	{
		this->active = true;
		this->paint_ground = paint_ground;
	}
	bool IsGroundPainted() const { return this->active && this->paint_ground; }

	void AddSprite(const DrawPixelInfo &dpi, SpriteID sprite, int x, int y, int drop);

	PaintedGround painted; ///< Grass, water and so on, which replace the ground sprites.

	void AddRaisedGround(size_t parent, const std::array<Point, 4> &corners);

	void DrawGround(const DrawPixelInfo &dpi);
	void DrawRaisedGround(const DrawPixelInfo &dpi, size_t parent) const;
	void Grade(const DrawPixelInfo &dpi) const;

private:
	/** A shadow at its place on the map. */
	struct PlacedShadow {
		std::shared_ptr<const SpriteShadow> shadow;
		int left; ///< Left edge in cells.
		int top;  ///< Top edge in cells.
	};

	/** The top of a foundation. */
	struct RaisedGround {
		size_t parent;                ///< Index of the parent sprite of the foundation.
		std::array<Point, 4> corners; ///< Corners in viewport coordinates, in the order top, right, bottom, left.
	};

	friend class GroundFilter;

	bool active = false;
	bool paint_ground = false; ///< Whether the ground is painted.
	std::vector<PlacedShadow> shadows;
	std::vector<RaisedGround> raised;
	ZoomLevel cell_zoom = ZoomLevel::Normal; ///< Size of the cells of #cover.
	int cell_left = 0;                       ///< Left edge of #cover in cells.
	int cell_top = 0;                        ///< Top edge of #cover in cells.
	int cell_width = 0;                      ///< Width of #cover.
	int cell_height = 0;                     ///< Height of #cover.
	std::vector<uint8_t> cover;              ///< Shadow on every cell of the area.
};

#endif /* VIEWPORT_SHADING_H */
