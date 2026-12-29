/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file view_rotation.h Rotation of the displayed map in steps of 90 degrees.
 *
 * The rotation is a property of the display of this client only. The map array, the vehicles, the savegame and
 * the commands always use "world" coordinates and directions; nothing of the rotation may influence the game state.
 *
 * Drawing code works in "view" coordinates and directions: the world after turning it clockwise by #_view_rotation
 * quarter turns. In view space the usual isometric projection applies, so that sprites, bounding boxes and sprite
 * offsets are chosen exactly as in an unrotated game. TileInfo::x, TileInfo::y and TileInfo::tileh are in view space,
 * TileInfo::tile is the real tile. Everything which is read from the map goes through #ToView before a sprite is
 * chosen, and view directions go through #ToWorld before they are used to look at neighbouring tiles.
 */

#ifndef VIEW_ROTATION_H
#define VIEW_ROTATION_H

#include "core/geometry_type.hpp"
#include "direction_type.h"
#include "map_func.h"
#include "road_type.h"
#include "slope_type.h"
#include "tile_type.h"
#include "track_type.h"

extern uint8_t _view_rotation; ///< Number of clockwise quarter turns of the displayed map, 0 to 3.

/**
 * Whether the axes of the map are swapped in the view.
 * @return True for quarter and three-quarter turns.
 */
inline bool IsViewAxisSwapped()
{
	return (_view_rotation & 1) != 0;
}

/** Temporarily draw with another rotation, e.g. for pictures in windows. */
struct ScopedViewRotation {
	uint8_t old_rotation; ///< Rotation to restore.
	explicit ScopedViewRotation(uint8_t rotation) : old_rotation(_view_rotation) { _view_rotation = rotation; }
	~ScopedViewRotation() { _view_rotation = this->old_rotation; }
	ScopedViewRotation(const ScopedViewRotation &) = delete;
	ScopedViewRotation &operator=(const ScopedViewRotation &) = delete;
};

/** Rotation functions with an explicit number of clockwise quarter turns. */
namespace ViewRotation {
	/** Rotate the lower 4 bits right. */
	inline constexpr uint8_t RotateNibble(uint8_t bits, uint8_t turns)
	{
		return ((bits | (bits << 4)) >> turns) & 0xF;
	}

	inline constexpr Direction Rotate(Direction d, uint8_t turns)
	{
		return to_underlying(d) < 8 ? static_cast<Direction>((to_underlying(d) + 2 * turns) & 7) : d;
	}

	inline constexpr DiagDirection Rotate(DiagDirection d, uint8_t turns)
	{
		return to_underlying(d) < 4 ? static_cast<DiagDirection>((to_underlying(d) + turns) & 3) : d;
	}

	inline constexpr Axis Rotate(Axis a, uint8_t turns)
	{
		return to_underlying(a) < 2 ? static_cast<Axis>(to_underlying(a) ^ (turns & 1)) : a;
	}

	inline constexpr Corner Rotate(Corner c, uint8_t turns)
	{
		return to_underlying(c) < 4 ? static_cast<Corner>((to_underlying(c) - turns) & 3) : c;
	}

	inline constexpr Slope Rotate(Slope s, uint8_t turns)
	{
		uint8_t v = static_cast<uint8_t>(s);
		uint8_t r = RotateNibble(v & 0xF, turns) | (v & SLOPE_STEEP);
		if ((v & SLOPE_HALFTILE) != 0) r |= SLOPE_HALFTILE | ((((v >> 6) - turns) & 3) << 6);
		return static_cast<Slope>(r);
	}

	inline constexpr Foundation Rotate(Foundation f, uint8_t turns)
	{
		uint8_t v = to_underlying(f);
		switch (f) {
			case Foundation::InclinedX:
			case Foundation::InclinedY:
				if ((turns & 1) == 0) return f;
				return f == Foundation::InclinedX ? Foundation::InclinedY : Foundation::InclinedX;

			case Foundation::HalfTileW:
			case Foundation::HalfTileS:
			case Foundation::HalfTileE:
			case Foundation::HalfTileN: {
				const uint8_t base = to_underlying(Foundation::HalfTileW);
				return static_cast<Foundation>(base + ((v - base - turns) & 3));
			}

			case Foundation::RailW:
			case Foundation::RailS:
			case Foundation::RailE:
			case Foundation::RailN: {
				const uint8_t base = to_underlying(Foundation::RailW);
				return static_cast<Foundation>(base + ((v - base - turns) & 3));
			}

			default:
				return f;
		}
	}

	inline constexpr RoadBits Rotate(RoadBits b, uint8_t turns)
	{
		return static_cast<RoadBits>(RotateNibble(b.base() & 0xF, turns));
	}

	inline constexpr Track Rotate(Track t, uint8_t turns)
	{
		if (t < TRACK_UPPER) return static_cast<Track>(t ^ (turns & 1));
		if (t >= TRACK_END) return t;
		/* Clockwise order of the corners: upper, right, lower, left. */
		constexpr uint8_t to_corner[] = {0, 2, 3, 1};
		constexpr Track from_corner[] = {TRACK_UPPER, TRACK_RIGHT, TRACK_LOWER, TRACK_LEFT};
		return from_corner[(to_corner[t - TRACK_UPPER] + turns) & 3];
	}

	inline constexpr TrackBits Rotate(TrackBits bits, uint8_t turns)
	{
		uint8_t r = bits & ~TRACK_BIT_MASK;
		for (uint8_t t = 0; t < TRACK_END; t++) {
			if ((bits & (1U << t)) != 0) r |= 1U << Rotate(static_cast<Track>(t), turns);
		}
		return static_cast<TrackBits>(r);
	}

	inline constexpr Trackdir Rotate(Trackdir td, uint8_t turns)
	{
		if (td >= TRACKDIR_END) return td;
		constexpr uint8_t next[] = {
			TRACKDIR_Y_SE, TRACKDIR_X_SW, TRACKDIR_RIGHT_S, TRACKDIR_LEFT_S, TRACKDIR_UPPER_W, TRACKDIR_LOWER_W, TRACKDIR_RVREV_SE, TRACKDIR_RVREV_SW,
			TRACKDIR_Y_NW, TRACKDIR_X_NE, TRACKDIR_RIGHT_N, TRACKDIR_LEFT_N, TRACKDIR_UPPER_E, TRACKDIR_LOWER_E, TRACKDIR_RVREV_NW, TRACKDIR_RVREV_NE,
		};
		uint8_t r = td;
		for (uint8_t i = turns & 3; i > 0; i--) r = next[r];
		return static_cast<Trackdir>(r);
	}

	inline constexpr TrackdirBits Rotate(TrackdirBits bits, uint8_t turns)
	{
		uint16_t r = 0;
		for (uint8_t td = 0; td < TRACKDIR_END; td++) {
			if ((bits & (1U << td)) != 0) r |= 1U << Rotate(static_cast<Trackdir>(td), turns);
		}
		return static_cast<TrackdirBits>(r);
	}
}

/**
 * Convert a direction, slope, track, ... of the map to how it is seen in the rotated view.
 * @param v World value.
 * @return View value.
 */
template <typename T>
inline T ToView(T v)
{
	return _view_rotation == 0 ? v : ViewRotation::Rotate(v, _view_rotation);
}

/**
 * Convert a direction, slope, track, ... of the rotated view to the map.
 * @param v View value.
 * @return World value.
 */
template <typename T>
inline T ToWorld(T v)
{
	return _view_rotation == 0 ? v : ViewRotation::Rotate(v, static_cast<uint8_t>(4 - _view_rotation));
}

/**
 * Whether the direction towards the south along an axis of the map leads towards the north in the view.
 * @param axis Axis of the map.
 * @return True iff the northern and southern end are swapped.
 */
inline bool IsViewAxisReversed(Axis axis)
{
	return axis == Axis::X ? (_view_rotation == 1 || _view_rotation == 2) : _view_rotation >= 2;
}

/**
 * Convert a direction for 'southbound' and 'northbound' traffic along an axis of the map to the view.
 * @param drd Disallowed directions.
 * @param axis Axis of the road on the map.
 * @return Disallowed directions as seen in the view.
 */
inline DisallowedRoadDirections ToViewDisallowedRoadDirections(DisallowedRoadDirections drd, Axis axis)
{
	if (drd.Count() == 1 && IsViewAxisReversed(axis)) drd.Flip({DisallowedRoadDirection::Southbound, DisallowedRoadDirection::Northbound});
	return drd;
}

/**
 * Convert a point in world pixel coordinates to view coordinates.
 * This maps points, so the corner of a tile becomes another corner of the same tile.
 * @param x X world coordinate.
 * @param y Y world coordinate.
 * @return View coordinates.
 */
inline Point WorldToViewPoint(int x, int y)
{
	const int size_x = Map::SizeX() * TILE_SIZE;
	const int size_y = Map::SizeY() * TILE_SIZE;
	switch (_view_rotation) {
		default: return {x, y};
		case 1: return {y, size_x - x};
		case 2: return {size_x - x, size_y - y};
		case 3: return {size_y - y, x};
	}
}

/**
 * Convert a view coordinate to the world pixel shown there.
 * Whole pixels are mapped, so all pixels of a tile stay within that tile.
 * @param x X view coordinate.
 * @param y Y view coordinate.
 * @return World coordinates.
 */
inline Point ViewToWorldPixel(int x, int y)
{
	const int max_x = Map::SizeX() * TILE_SIZE - 1;
	const int max_y = Map::SizeY() * TILE_SIZE - 1;
	switch (_view_rotation) {
		default: return {x, y};
		case 1: return {max_x - y, x};
		case 2: return {max_x - x, max_y - y};
		case 3: return {y, max_y - x};
	}
}

/**
 * Convert world tile coordinates, also outside of the map, to view tile coordinates.
 * @param x X tile coordinate.
 * @param y Y tile coordinate.
 * @return View tile coordinates.
 */
inline Point WorldToViewTile(int x, int y)
{
	const int max_x = Map::MaxX();
	const int max_y = Map::MaxY();
	switch (_view_rotation) {
		default: return {x, y};
		case 1: return {y, max_x - x};
		case 2: return {max_x - x, max_y - y};
		case 3: return {max_y - y, x};
	}
}

/**
 * Convert view tile coordinates, also outside of the map, to world tile coordinates.
 * @param x X view tile coordinate.
 * @param y Y view tile coordinate.
 * @return World tile coordinates.
 */
inline Point ViewToWorldTile(int x, int y)
{
	const int max_x = Map::MaxX();
	const int max_y = Map::MaxY();
	switch (_view_rotation) {
		default: return {x, y};
		case 1: return {max_x - y, x};
		case 2: return {max_x - x, max_y - y};
		case 3: return {y, max_y - x};
	}
}

/**
 * Get the view coordinates of the corner of a tile which is at the top in the view.
 * @param tile The tile.
 * @return View coordinates, as in TileInfo::x and TileInfo::y.
 */
inline Point GetTileViewOrigin(TileIndex tile)
{
	Point pt = WorldToViewTile(TileX(tile), TileY(tile));
	return {pt.x * (int)TILE_SIZE, pt.y * (int)TILE_SIZE};
}

/**
 * Rotate an offset in world tiles or pixels to the view.
 * @param x X offset.
 * @param y Y offset.
 * @return Offset in the view.
 */
inline Point WorldToViewDelta(int x, int y)
{
	switch (_view_rotation) {
		default: return {x, y};
		case 1: return {y, -x};
		case 2: return {-x, -y};
		case 3: return {-y, x};
	}
}

/**
 * Rotate an offset in view tiles or pixels to the map.
 * @param x X offset in the view.
 * @param y Y offset in the view.
 * @return Offset on the map.
 */
inline Point ViewToWorldDelta(int x, int y)
{
	switch (_view_rotation) {
		default: return {x, y};
		case 1: return {-y, x};
		case 2: return {-x, -y};
		case 3: return {y, -x};
	}
}

/**
 * Get the position within a rectangle of tiles after rotating the rectangle to the view.
 * @param x X position of the tile, 0 <= x < w.
 * @param y Y position of the tile, 0 <= y < h.
 * @param w Width of the rectangle in the X direction of the map.
 * @param h Width of the rectangle in the Y direction of the map.
 * @return Position in the rotated rectangle.
 */
inline Point WorldToViewInRect(int x, int y, int w, int h)
{
	switch (_view_rotation) {
		default: return {x, y};
		case 1: return {y, w - 1 - x};
		case 2: return {w - 1 - x, h - 1 - y};
		case 3: return {h - 1 - y, x};
	}
}

/**
 * Inverse of #WorldToViewInRect.
 * @param x X position in the rotated rectangle.
 * @param y Y position in the rotated rectangle.
 * @param w Width of the rectangle in the X direction of the map.
 * @param h Width of the rectangle in the Y direction of the map.
 * @return Position in the rectangle on the map.
 */
inline Point ViewToWorldInRect(int x, int y, int w, int h)
{
	switch (_view_rotation) {
		default: return {x, y};
		case 1: return {w - 1 - y, x};
		case 2: return {w - 1 - x, h - 1 - y};
		case 3: return {y, h - 1 - x};
	}
}

/**
 * What a tile of a building shows in the rotated view.
 * There is only artwork for one side of buildings, so they always show the same front. To keep the parts of
 * buildings on several tiles together, each tile shows the part which belongs to its position in the view.
 */
struct ViewBuildingPart {
	TileIndex tile; ///< Tile of the same building whose contents are to be drawn.
	bool mirrored;  ///< Whether the sprites are to be mirrored, as the building is not square and its axes are swapped.
};

ViewBuildingPart GetViewBuildingPart(TileIndex tile);
TileIndex GetViewBuildingTile(TileIndex part);

bool AreViewSpritesMirrored();

/** While this is active, sprites are drawn mirrored, with their bounding boxes and offsets. */
struct ScopedMirroredSprites {
	explicit ScopedMirroredSprites(bool mirrored);
	~ScopedMirroredSprites();
	ScopedMirroredSprites(const ScopedMirroredSprites &) = delete;
	ScopedMirroredSprites &operator=(const ScopedMirroredSprites &) = delete;
private:
	bool old_value; ///< Value to restore.
};

extern bool _view_callbacks; ///< Whether NewGRF variables about the surroundings of a tile are rotated to the view.

/**
 * While this is active, NewGRFs see the surroundings of a tile as in the rotated view. It must only be used to choose sprites.
 * @see GetNearbyTile
 */
struct ScopedViewCallbacks {
	explicit ScopedViewCallbacks(bool enable) : old_value(_view_callbacks) { _view_callbacks = enable && _view_rotation != 0; }
	~ScopedViewCallbacks() { _view_callbacks = this->old_value; }
	ScopedViewCallbacks(const ScopedViewCallbacks &) = delete;
	ScopedViewCallbacks &operator=(const ScopedViewCallbacks &) = delete;
private:
	bool old_value; ///< Value to restore.
};

/**
 * Convert a direction, slope, ... of the map to how a NewGRF should see it.
 * @param v World value.
 * @return View value while choosing sprites, otherwise the world value.
 */
template <typename T>
inline T ToCallbackView(T v)
{
	return _view_callbacks ? ToView(v) : v;
}

/**
 * Convert a direction which a NewGRF sees to the map.
 * @param v View value while choosing sprites, otherwise a world value.
 * @return World value.
 */
template <typename T>
inline T FromCallbackView(T v)
{
	return _view_callbacks ? ToWorld(v) : v;
}

/**
 * Convert the layout of a rail station or waypoint tile to the view.
 * @param gfx Layout on the map, the lowest bit is the axis.
 * @return Layout to draw.
 */
inline constexpr uint8_t RotateRailStationGfx(uint8_t gfx, uint8_t turns)
{
	turns &= 3;
	if (gfx >= 4 && gfx < 8) {
		/* Halves of the roof: 4 and 5 are on the far side of the track, 6 and 7 on the near side. */
		const bool near_side = gfx >= 6;
		DiagDirection side = (gfx & 1) == 0 ? (near_side ? DiagDirection::SE : DiagDirection::NW) : (near_side ? DiagDirection::SW : DiagDirection::NE);
		side = ViewRotation::Rotate(side, turns);
		return 4 + (side == DiagDirection::SE || side == DiagDirection::SW ? 2 : 0) + ((gfx ^ turns) & 1);
	}
	return gfx ^ (turns & 1);
}

/** @copydoc RotateRailStationGfx */
inline uint8_t RailStationGfxToView(uint8_t gfx)
{
	return RotateRailStationGfx(gfx, _view_rotation);
}

/**
 * Convert the layout of a road stop or dock to the view.
 * The first four layouts have a direction, the next two an axis.
 * @param gfx Layout on the map.
 * @return Layout to draw.
 */
inline uint8_t RoadStopGfxToView(uint8_t gfx)
{
	return gfx < 4 ? (gfx + _view_rotation) & 3 : gfx ^ (_view_rotation & 1);
}

void SetViewRotation(uint8_t rotation);
void RotateView(bool clockwise);

#endif /* VIEW_ROTATION_H */
