/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file ground_painter.cpp Grass, soil, snow, sand, shores and water which are painted instead of drawn with the sprites of the tiles. */

#include "stdafx.h"
#include "ground_painter.h"
#include "clear_map.h"
#include "core/math_func.hpp"
#include "genworld.h"
#include "landscape.h"
#include "object_map.h"
#include "settings_type.h"
#include "station_map.h"
#include "table/sprites.h"
#include "tree_map.h"
#include "view_rotation.h"
#include "viewport_func.h"
#include "viewport_shading.h"
#include "water_map.h"
#include "zoom_func.h"

#include <cmath>
#include <memory>
#include <mutex>
#include <tuple>

#include "3rdparty/robin_hood/robin_hood.h"

#include "safeguards.h"

/** A colour while calculating, each channel is from 0 to 255. */
struct GroundColour {
	float r, g, b;
};

static GroundColour operator*(GroundColour a, float f) { return {a.r * f, a.g * f, a.b * f}; }

static GroundColour Mix(GroundColour a, GroundColour b, float share)
{
	share = Clamp(share, 0.0f, 1.0f);
	return {a.r + (b.r - a.r) * share, a.g + (b.g - a.g) * share, a.b + (b.b - a.b) * share};
}

/** A smooth change from 0 at \a from to 1 at \a to. */
static float Step(float from, float to, float value)
{
	value = Clamp((value - from) / (to - from), 0.0f, 1.0f);
	return value * value * (3 - 2 * value);
}

static Colour ToColour(GroundColour c, uint8_t alpha = 255)
{
	return Colour(ClampTo<uint8_t>(static_cast<int>(c.r)), ClampTo<uint8_t>(static_cast<int>(c.g)), ClampTo<uint8_t>(static_cast<int>(c.b)), alpha);
}

static uint32_t Hash(int x, int y, uint32_t seed)
{
	uint32_t hash = static_cast<uint32_t>(x) * 0x9E3779B1U ^ static_cast<uint32_t>(y) * 0xC2B2AE3DU ^ seed * 0x27D4EB2FU;
	hash = (hash ^ (hash >> 15)) * 0x85EBCA77U;
	hash = (hash ^ (hash >> 13)) * 0xC2B2AE3DU;
	return hash ^ (hash >> 16);
}

/** A fixed random value from 0 to 1. */
static float FixedRandom(int x, int y, uint32_t seed) { return (Hash(x, y, seed) & 0xFFFF) / 65535.0f; }

/** Smooth noise from -1 to 1, which repeats after \a nx and \a ny cells when these are not 0. */
static float Noise(float x, float y, uint32_t seed, int nx = 0, int ny = 0)
{
	const float base_x = std::floor(x), base_y = std::floor(y);
	const int cx = static_cast<int>(base_x), cy = static_cast<int>(base_y);
	float fx = x - base_x, fy = y - base_y;
	fx = fx * fx * (3 - 2 * fx);
	fy = fy * fy * (3 - 2 * fy);
	auto random = [=](int a, int b) { return FixedRandom(nx == 0 ? a : ((a % nx) + nx) % nx, ny == 0 ? b : ((b % ny) + ny) % ny, seed); };
	return ((random(cx, cy) * (1 - fx) + random(cx + 1, cy) * fx) * (1 - fy) + (random(cx, cy + 1) * (1 - fx) + random(cx + 1, cy + 1) * fx) * fy) * 2 - 1;
}

/** Three layers of #Noise, each with half the size of the one before. */
static float Fractal(float x, float y, uint32_t seed, int nx = 0, int ny = 0)
{
	return Noise(x, y, seed, nx, ny) * 0.5f + Noise(x * 2, y * 2, seed + 1, nx * 2, ny * 2) * 0.3f + Noise(x * 4, y * 4, seed + 2, nx * 4, ny * 4) * 0.2f;
}

/** A repeating picture in all zoom levels which are painted. */
template <typename T>
struct Texture {
	static constexpr int SIZE = 1024; ///< Width and height in the closest zoom level.
	static constexpr int LEVELS = to_underlying(ZoomLevel::Out8x) + 1;
	std::array<std::vector<T>, LEVELS> level;

	Texture() { this->level[0].resize(SIZE * SIZE); }

	T &At(int x, int y) { return this->level[0][(y & (SIZE - 1)) * SIZE + (x & (SIZE - 1))]; }

	const T &Get(int x, int y, ZoomLevel zoom) const
	{
		const int size = SIZE >> to_underlying(zoom);
		return this->level[to_underlying(zoom)][(y & (size - 1)) * size + (x & (size - 1))];
	}

	/** Fill the other zoom levels. */
	void Shrink()
	{
		for (int z = 1; z < LEVELS; z++) {
			const int size = SIZE >> z;
			const std::vector<T> &from = this->level[z - 1];
			this->level[z].resize(static_cast<size_t>(size) * size);
			for (int y = 0; y < size; y++) {
				for (int x = 0; x < size; x++) {
					const size_t i = static_cast<size_t>(y) * 2 * size * 2 + x * 2;
					this->level[z][static_cast<size_t>(y) * size + x] = Average(from[i], from[i + 1], from[i + size * 2], from[i + size * 2 + 1]);
				}
			}
		}
	}

private:
	static float Average(float a, float b, float c, float d) { return (a + b + c + d) / 4; }
	static GroundColour Average(GroundColour a, GroundColour b, GroundColour c, GroundColour d) { return {Average(a.r, b.r, c.r, d.r), Average(a.g, b.g, c.g, d.g), Average(a.b, b.b, c.b, d.b)}; }
};

static Texture<GroundColour> MakeGrass()
{
	Texture<GroundColour> t;
	constexpr int SIZE = Texture<GroundColour>::SIZE;
	std::ranges::fill(t.level[0], GroundColour{46, 62, 20});
	/* Blades from the back to the front, each with a dark base and a light tip. The first ones once more, to hide where the picture repeats. */
	constexpr int COUNT = 150000;
	for (int n = 0; n < COUNT + COUNT / 32; n++) {
		const int i = n % COUNT;
		const int y = static_cast<int>(static_cast<int64_t>(i) * SIZE / COUNT);
		const int x = Hash(i, 0, 11) & (SIZE - 1);
		const float clump = Fractal(x / 32.0f, y / 16.0f, 12, 32, 64);
		const int length = 4 + static_cast<int>(FixedRandom(i, 1, 11) * 6 + clump * 3);
		const float lean = (FixedRandom(i, 2, 11) - 0.5f) * 1.1f;
		const float tone = FixedRandom(i, 3, 11);
		GroundColour tip = Mix(GroundColour{78, 116, 34}, GroundColour{148, 176, 62}, tone * tone + clump * 0.45f);
		if (FixedRandom(i, 4, 11) > 0.96f) tip = GroundColour{176, 176, 92};
		for (int j = 0; j < length; j++) t.At(x + static_cast<int>(std::floor(lean * j)), y - j) = Mix(GroundColour{46, 72, 22}, tip, (j + 1.0f) / length);
	}
	t.Shrink();
	return t;
}

/** Loose ground with pebbles. */
static Texture<GroundColour> MakePebbles(GroundColour ground, GroundColour dark, GroundColour light, int count, uint32_t seed)
{
	Texture<GroundColour> t;
	constexpr int SIZE = Texture<GroundColour>::SIZE;
	for (int y = 0; y < SIZE; y++) {
		for (int x = 0; x < SIZE; x++) {
			t.At(x, y) = ground * (1 + Fractal(x / 32.0f, y / 16.0f, seed, 32, 64) * 0.28f + (FixedRandom(x / 2, y / 2, seed + 3) - 0.5f) * 0.28f);
		}
	}
	for (int i = 0; i < count; i++) {
		const int y = i * SIZE / count, x = Hash(i, 0, seed + 4) & (SIZE - 1);
		const float size = 1.5f + std::pow(FixedRandom(i, 1, seed + 4), 5.0f) * 8;
		const GroundColour base = Mix(dark, light, FixedRandom(i, 2, seed + 4));
		for (int dy = -9; dy <= 9; dy++) {
			for (int dx = -14; dx <= 10; dx++) {
				const float u = dx / size, v = dy / (size * 0.7f);
				if (u * u + v * v <= 1) {
					t.At(x + dx, y + dy) = base * (0.72f + 0.38f * (u * 0.6f - v * 0.7f) + 0.1f * FixedRandom(x + dx, y + dy, seed + 5));
				} else if ((u + 0.5f) * (u + 0.5f) + (v - 0.4f) * (v - 0.4f) < 1.1f) {
					t.At(x + dx, y + dy) = t.At(x + dx, y + dy) * 0.72f;
				}
			}
		}
	}
	t.Shrink();
	return t;
}

static Texture<GroundColour> MakeSnow()
{
	Texture<GroundColour> t;
	constexpr int SIZE = Texture<GroundColour>::SIZE;
	for (int y = 0; y < SIZE; y++) {
		for (int x = 0; x < SIZE; x++) {
			const float drift = Fractal(x / 64.0f, y / 32.0f, 26, 16, 32);
			t.At(x, y) = Mix(GroundColour{206, 218, 234}, GroundColour{242, 246, 250}, 0.55f + drift * 0.8f) * (0.985f + 0.03f * FixedRandom(x, y, 29));
		}
	}
	t.Shrink();
	return t;
}

/** The pictures which the ground is made of. */
struct GroundTextures {
	static constexpr int TONE_SHIFT = 2;  ///< The changes in tone are stored for blocks of this many pixels, as a power of two.
	static constexpr int BARE_CELLS = 32; ///< Values of #bare along the edge of a tile.

	Texture<GroundColour> grass = MakeGrass();
	Texture<GroundColour> soil = MakePebbles({126, 90, 62}, {150, 118, 90}, {168, 158, 142}, 9000, 21);
	Texture<GroundColour> sand = MakePebbles({198, 164, 104}, {186, 150, 98}, {214, 186, 134}, 2500, 41);
	Texture<GroundColour> snow = MakeSnow();
	Texture<float> swell; ///< Waves, from about -1 to 1.
	Texture<float> tone;  ///< Brightness of the grass over some distance. Only the first level.
	Texture<float> dry;   ///< How yellow the grass is, over some distance. Only the first level.
	Texture<float> bare;  ///< Where the soil is visible, in tiles. Only the first level.

	GroundTextures()
	{
		constexpr int SIZE = Texture<float>::SIZE;
		for (int y = 0; y < SIZE; y++) {
			for (int x = 0; x < SIZE; x++) {
				const float u = static_cast<float>(x) / SIZE, v = static_cast<float>(y) / SIZE;
				this->swell.At(x, y) = Noise((u + v) * 5, v * 22, 51, 5, 22) * 0.5f + Noise((u - v) * 14, v * 60, 52, 14, 60) * 0.35f + Noise((u + v) * 40, v * 146, 53, 40, 146) * 0.3f;
				this->tone.At(x, y) = Noise(u * 5, v * 9, 31, 5, 9) * 0.6f + Noise(u * 16, v * 32, 32, 16, 32) * 0.45f + Noise(u * 68, v * 136, 35, 68, 136) * 0.45f;
				this->dry.At(x, y) = Noise(u * 7, v * 13, 33, 7, 13) * 0.6f + Noise(u * 27, v * 54, 34, 27, 54) * 0.4f;
				this->bare.At(x, y) = Noise(u * 42, v * 42, 62, 42, 42) * 0.5f + Fractal(u * 160, v * 160, 63, 160, 160) * 0.3f;
			}
		}
		this->swell.Shrink();
	}

	/** Get a value of #bare, blended from the four nearest. */
	float GetBare(float x, float y) const
	{
		x *= BARE_CELLS;
		y *= BARE_CELLS;
		const float base_x = std::floor(x), base_y = std::floor(y);
		const int cx = static_cast<int>(base_x), cy = static_cast<int>(base_y);
		const float fx = x - base_x, fy = y - base_y;
		auto get = [this](int a, int b) { return this->bare.Get(a, b, ZoomLevel::Min); };
		return (get(cx, cy) * (1 - fx) + get(cx + 1, cy) * fx) * (1 - fy) + (get(cx, cy + 1) * (1 - fx) + get(cx + 1, cy + 1) * fx) * fy;
	}
};

static const GroundTextures &GetGroundTextures()
{
	static const std::unique_ptr<const GroundTextures> textures = std::make_unique<GroundTextures>();
	return *textures;
}

/** Get the grass at a place on the map, in pixels of the zoom level. */
static GroundColour GetGrass(const GroundTextures &textures, int x, int y, ZoomLevel zoom)
{
	const int shift = GroundTextures::TONE_SHIFT - to_underlying(zoom);
	const int tx = shift >= 0 ? x >> shift : x << -shift, ty = shift >= 0 ? y >> shift : y << -shift;
	const float tone = textures.tone.Get(tx, ty, ZoomLevel::Min), dry = textures.dry.Get(tx, ty, ZoomLevel::Min);
	const GroundColour c = textures.grass.Get(x, y, zoom) * (1.04f + tone * 0.2f);
	return {c.r * (1 + dry * 0.13f), c.g, c.b * (1 - dry * 0.1f)};
}

/**
 * Get the colour of painted grass, for grass which is part of other sprites.
 * @param x Horizontal position on the map, in pixels of the zoom level.
 * @param y Vertical position on the map, in pixels of the zoom level.
 * @param zoom The zoom level.
 * @return The colour.
 */
Colour GetGrassColour(int x, int y, ZoomLevel zoom)
{
	return ToColour(GetGrass(GetGroundTextures(), x, y, zoom));
}

/* ------------------------------ What is where on the map ------------------------------ */

static std::vector<GroundInfo> _ground_info;      ///< What to paint on each tile of the map.
static std::vector<TileIndex> _ground_updates;    ///< Tiles which may have changed.
static bool _ground_reset = true;                 ///< Whether everything has to be read from the map again.
static constexpr size_t MAX_GROUND_UPDATES = 1 << 16; ///< With more changes than this, read the whole map.

/** Is the ground to be painted? */
bool IsGroundPainterEnabled()
{
	return _settings_client.gui.paint_ground && _settings_game.game_creation.landscape != LandscapeType::Toyland && IsViewportShadingEnabled();
}

/** Read what to paint on a tile from the map, except for GroundInfo::land. */
GroundInfo ReadGroundInfo(TileIndex tile)
{
	GroundInfo info;
	info.height = TileHeight(tile);

	/* For tiles which are not painted, this blends the ground around them. */
	switch (_settings_game.game_creation.landscape) {
		case LandscapeType::Arctic: info.cover = GetTileZ(tile) > GetSnowLine() ? 4 : 0; break;
		case LandscapeType::Tropic: info.cover = GetTropicZone(tile) == TropicZone::Desert ? 4 : 0; break;
		default: break;
	}

	const bool sea_level = info.height == 0 && IsTileFlat(tile);
	auto water = [&](GroundKind sea) {
		switch (GetWaterClass(tile)) {
			case WaterClass::Sea: return sea_level ? sea : GroundKind::River;
			case WaterClass::Canal: return GroundKind::Canal;
			case WaterClass::River: return GroundKind::River;
			default: return GroundKind::Sprites;
		}
	};

	switch (GetTileType(tile)) {
		case TileType::Clear:
			info.kind = GroundKind::Land;
			if (IsSnowTile(tile)) {
				info.cover = GetClearDensity(tile) + 1;
				if (GetClearGround(tile) == ClearGround::Rocks) info.kind = GroundKind::Rocks;
				break;
			}
			switch (GetClearGround(tile)) {
				case ClearGround::Grass:
					info.cover = 0;
					info.soil = 3 - GetClearDensity(tile);
					break;
				case ClearGround::Rough: info.cover = 0; break;
				case ClearGround::Rocks:
					if (_settings_game.game_creation.landscape != LandscapeType::Tropic) info.cover = 0;
					info.kind = GroundKind::Rocks;
					info.soil = 4;
					break;
				case ClearGround::Desert: info.cover = GetClearDensity(tile) + 1; break;
				default: info.kind = GroundKind::Fields; break;
			}
			break;

		case TileType::Trees:
			info.kind = GroundKind::Land;
			switch (GetTreeGround(tile)) {
				case TreeGround::Shore:
					info.kind = GroundKind::Coast;
					info.cover = 0;
					break;
				case TreeGround::SnowOrDesert:
				case TreeGround::RoughSnow: info.cover = GetTreeDensity(tile) + 1; break;
				default: info.cover = 0; break;
			}
			break;

		case TileType::Water:
			switch (GetWaterTileType(tile)) {
				case WaterTileType::Coast:
				case WaterTileType::CoastRocks: info.kind = GroundKind::Coast; break;
				case WaterTileType::ClearRocks: info.kind = water(GroundKind::Reef); break;
				case WaterTileType::Clear:
				case WaterTileType::Depot: info.kind = water(GroundKind::Sea); break;
				default: break;
			}
			break;

		case TileType::Station:
			if ((IsBuoy(tile) || IsOilRig(tile) || IsDock(tile)) && IsTileFlat(tile)) info.kind = water(GroundKind::Sea);
			break;

		case TileType::Industry:
			if (GetWaterClass(tile) != WaterClass::Invalid) {
				info.kind = water(GroundKind::Sea);
			} else {
				info.soil = 4;
			}
			break;

		case TileType::Object:
			if (GetWaterClass(tile) != WaterClass::Invalid) {
				info.kind = water(GroundKind::Sea);
			} else if (IsTileFlat(tile) && (IsObjectType(tile, OBJECT_TRANSMITTER) || IsObjectType(tile, OBJECT_LIGHTHOUSE))) {
				info.kind = GroundKind::Land;
				info.cover = 0;
				info.soil = 1;
			}
			break;

		default: break;
	}
	return info;
}

/** Is all of the ground of a tile painted, so that none of its ground sprites is needed? */
bool IsGroundCompletelyPainted(TileIndex tile)
{
	switch (GetTileType(tile)) {
		case TileType::Clear:
		case TileType::Trees: return true;
		case TileType::Water: return GetWaterTileType(tile) != WaterTileType::Depot && _ground_info[tile.base()].kind != GroundKind::Canal;
		default: return false;
	}
}

/** Is a ground sprite not needed when the tile is painted? All others are drawn on top of the painted ground. */
bool IsGroundSpriteReplaced(SpriteID image)
{
	image &= SPRITE_MASK;
	return IsInsideMM(image, SPR_FLAT_BARE_LAND, SPR_FLAT_WATER_TILE + 1) || IsInsideBS(image, SPR_FLAT_1_QUART_SNOW_DESERT_TILE, 4 * 19) ||
			IsInsideMM(image, SPR_SHORE_BASE, SPR_SHORE_BASE + SHORE_SPRITE_COUNT);
}

/** Count the tiles which are not water around a tile. */
static uint8_t CountLand(TileIndex tile)
{
	const int tx = TileX(tile), ty = TileY(tile);
	uint8_t land = 0;
	for (int y = ty - 3; y <= ty + 3; y++) {
		for (int x = tx - 3; x <= tx + 3; x++) {
			land += !IsWaterGround(_ground_info[TileXY(Clamp(x, 0, Map::MaxX()), Clamp(y, 0, Map::MaxY())).base()].kind);
		}
	}
	return land;
}

/* ------------------------------ The store of painted blocks ------------------------------ */

static constexpr int BLOCK_SIZE = 128;                   ///< Width and height in pixels of the blocks which are painted at once.
static constexpr size_t MAX_BLOCKS = (size_t{128} << 20) / (BLOCK_SIZE * BLOCK_SIZE * sizeof(Colour)); ///< Number of blocks to keep, 128 MB.

using Block = std::vector<Colour>;

struct StoredBlock {
	std::shared_ptr<const Block> block;
	uint64_t used; ///< When the block was used last.
};

static std::mutex _block_mutex; ///< Protects the variables below; the blocks are painted in worker threads.
static robin_hood::unordered_map<uint64_t, StoredBlock> _blocks;
static uint64_t _block_clock = 0;

static uint64_t GetBlockKey(int x, int y, ZoomLevel zoom)
{
	return static_cast<uint64_t>(to_underlying(zoom)) << 60 | static_cast<uint64_t>(static_cast<uint32_t>(x) & 0x3FFFFFFF) << 30 | (static_cast<uint32_t>(y) & 0x3FFFFFFF);
}

/** Forget the painted ground, because all of it will look different. */
void ClearPaintedGround()
{
	std::lock_guard lock(_block_mutex);
	_blocks.clear();
}

/** Read everything from the map again, because this is another map. */
void ResetGroundPainter()
{
	_ground_reset = true;
	_ground_info.clear();
	_ground_updates.clear();
	ClearPaintedGround();
}

/** A tile may have changed. */
void QueueGroundUpdate(TileIndex tile)
{
	if (_ground_reset) return;
	if (!_ground_updates.empty() && _ground_updates.back() == tile) return;
	if (_ground_updates.size() >= MAX_GROUND_UPDATES) {
		ResetGroundPainter();
		return;
	}
	_ground_updates.push_back(tile);
}

/** Paint the ground around a tile again. */
static void RepaintAround(TileIndex tile, int radius)
{
	const Point view = WorldToViewTile(TileX(tile), TileY(tile));
	const int z = TileHeight(tile) * TILE_HEIGHT;
	/* Neighbouring corners differ by at most one level, and stones are a little higher. The old height may have been another one. */
	const int slack = (radius + 2) * TILE_HEIGHT * ZOOM_BASE + 64;
	const int left = RemapViewCoords((view.x + radius + 1) * TILE_SIZE, (view.y - radius) * TILE_SIZE, z).x - 64;
	const int right = RemapViewCoords((view.x - radius) * TILE_SIZE, (view.y + radius + 1) * TILE_SIZE, z).x + 64;
	const int top = RemapViewCoords((view.x - radius) * TILE_SIZE, (view.y - radius) * TILE_SIZE, z).y - slack;
	const int bottom = RemapViewCoords((view.x + radius + 1) * TILE_SIZE, (view.y + radius + 1) * TILE_SIZE, z).y + slack;

	{
		std::lock_guard lock(_block_mutex);
		for (ZoomLevel zoom = ZoomLevel::Min; zoom <= ZoomLevel::Out8x && !_blocks.empty(); ++zoom) {
			const int size = BLOCK_SIZE << to_underlying(zoom);
			for (int y = DivTowardsNegativeInf(top, size); y <= DivTowardsNegativeInf(bottom, size); y++) {
				for (int x = DivTowardsNegativeInf(left, size); x <= DivTowardsNegativeInf(right, size); x++) _blocks.erase(GetBlockKey(x, y, zoom));
			}
		}
	}
	MarkAllViewportsDirty(left, top, right, bottom);
}

/** Take over the changes of the map. Only for use in the main thread, while nothing is being drawn. */
void ProcessGroundUpdates()
{
	if (_generating_world) return;
	if (!IsGroundPainterEnabled()) {
		if (!_ground_reset) ResetGroundPainter();
		return;
	}

	if (_ground_reset || _ground_info.size() != Map::Size()) {
		ResetGroundPainter();
		_ground_info.resize(Map::Size());
		for (TileIndex tile(0); tile < Map::Size(); ++tile) _ground_info[tile.base()] = ReadGroundInfo(tile);

		/* Count the land in the rows first, and then in the columns. */
		std::vector<uint8_t> rows(Map::Size());
		for (int y = 0; y < static_cast<int>(Map::SizeY()); y++) {
			auto is_land = [y](int x) { return !IsWaterGround(_ground_info[TileXY(Clamp(x, 0, Map::MaxX()), y).base()].kind); };
			int land = 0;
			for (int x = -4; x < 3; x++) land += is_land(x);
			for (int x = 0; x < static_cast<int>(Map::SizeX()); x++) {
				land += is_land(x + 3) - is_land(x - 4);
				rows[TileXY(x, y).base()] = land;
			}
		}
		for (int x = 0; x < static_cast<int>(Map::SizeX()); x++) {
			auto in_row = [&rows, x](int y) { return rows[TileXY(x, Clamp(y, 0, Map::MaxY())).base()]; };
			int land = 0;
			for (int y = -4; y < 3; y++) land += in_row(y);
			for (int y = 0; y < static_cast<int>(Map::SizeY()); y++) {
				land += in_row(y + 3) - in_row(y - 4);
				_ground_info[TileXY(x, y).base()].land = land;
			}
		}
		_ground_reset = false;
		return;
	}

	/* Marking an area dirty does not add updates, so the list does not change while it is used. */
	std::vector<std::pair<TileIndex, int>> changed;
	for (TileIndex tile : _ground_updates) {
		GroundInfo info = ReadGroundInfo(tile);
		GroundInfo &old = _ground_info[tile.base()];
		info.land = old.land;
		if (info == old) continue;
		/* The colour of the water depends on the distance to the shore. */
		changed.emplace_back(tile, IsWaterGround(info.kind) != IsWaterGround(old.kind) ? 5 : 2);
		old = info;
	}
	_ground_updates.clear();
	for (const auto &[tile, radius] : changed) {
		if (radius > 2) {
			const int tx = TileX(tile), ty = TileY(tile);
			/* Tiles outside of the map count as the ones on its edge, so these may be counted more than once. */
			for (int y = std::max(ty - 3, 0); y <= std::min<int>(ty + 3, Map::MaxY()); y++) {
				for (int x = std::max(tx - 3, 0); x <= std::min<int>(tx + 3, Map::MaxX()); x++) _ground_info[TileXY(x, y).base()].land = CountLand(TileXY(x, y));
			}
		}
		RepaintAround(tile, radius);
	}
}

/** Check that no change of the map has been missed. For tests. */
bool CheckGroundPainterState()
{
	for (TileIndex tile(0); tile < _ground_info.size(); ++tile) {
		GroundInfo info = ReadGroundInfo(tile);
		info.land = CountLand(tile);
		if (info != _ground_info[tile.base()]) return false;
	}
	return true;
}

/** Is it known what to paint? This is not so until #ProcessGroundUpdates has been called for a new map. */
bool GetPaintedGroundReady()
{
	return _ground_info.size() == Map::Size();
}

/** Get what is painted on a tile, or GroundKind::Sprites when nothing is painted at all. */
GroundKind GetPaintedGround(TileIndex tile)
{
	return tile.base() < _ground_info.size() ? _ground_info[tile.base()].kind : GroundKind::Sprites;
}

/** Get what to paint on a tile in view coordinates, which may be outside of the map. */
static GroundInfo GetViewGround(int x, int y)
{
	const Point world = ViewToWorldTile(x, y);
	if (IsInsideBS(world.x, 0, Map::SizeX()) && IsInsideBS(world.y, 0, Map::SizeY())) {
		const GroundInfo &info = _ground_info[TileXY(world.x, world.y).base()];
		if (info.kind != GroundKind::Sprites || GetTileType(TileXY(world.x, world.y)) != TileType::Void) return info;
	}
	GroundInfo info;
	if (_settings_game.construction.map_edge_mode == MapEdgeMode::InfiniteWater) info.kind = GroundKind::Sea;
	return info;
}

/** Get the height of a corner in view coordinates. */
static int GetViewHeight(int x, int y)
{
	Point world;
	switch (_view_rotation) {
		default: world = {x, y}; break;
		case 1: world = {static_cast<int>(Map::SizeX()) - y, x}; break;
		case 2: world = {static_cast<int>(Map::SizeX()) - x, static_cast<int>(Map::SizeY()) - y}; break;
		case 3: world = {y, static_cast<int>(Map::SizeY()) - x}; break;
	}
	return _ground_info[TileXY(Clamp(world.x, 0, Map::MaxX()), Clamp(world.y, 0, Map::MaxY())).base()].height;
}

/* ------------------------------ Painting ------------------------------ */

using Weights3 = std::array<float, 3>;
using Weights4 = std::array<float, 4>;
using Field3 = std::array<std::array<float, 3>, 3>;
using Field4 = std::array<std::array<float, 4>, 4>;

/** Shares of the tile and its neighbours on both sides in a smooth field, at a position in the tile from 0 to 1. */
static Weights3 GetTileWeights(float t) { return {(1 - t) * (1 - t) / 2, 0.5f + t - t * t, t * t / 2}; }

/** Shares of the two corners of the tile and the ones next to them in a smooth field. */
static Weights4 GetCornerWeights(float t)
{
	const float s = 1 - t;
	return {s * s * s / 6, (3 * t * t * t - 6 * t * t + 4) / 6, (3 * s * s * s - 6 * s * s + 4) / 6, t * t * t / 6};
}

/** How fast the field of #GetCornerWeights changes. */
static Weights4 GetCornerSlopes(float t)
{
	const float s = 1 - t;
	return {-s * s / 2, (3 * t * t - 4 * t) / 2, -(3 * s * s - 4 * s) / 2, t * t / 2};
}

template <size_t N>
static float GetField(const std::array<std::array<float, N>, N> &field, const std::array<float, N> &u, const std::array<float, N> &v)
{
	float sum = 0;
	for (size_t i = 0; i < N; i++) {
		for (size_t j = 0; j < N; j++) sum += field[i][j] * u[i] * v[j];
	}
	return sum;
}

/** A tile with everything around it which changes its look. */
class TilePainter {
public:
	std::array<Point, 4> corners; ///< Top, left, right and bottom corner in viewport coordinates.
	bool split_top;               ///< Whether the tile is folded from the top to the bottom corner, or from left to right.
	GroundInfo info;

	TilePainter(int x, int y, const std::array<Point, 4> &corners, const std::array<int, 4> &heights) :
		corners(corners), split_top(heights[0] == heights[3]), info(GetViewGround(x, y)), x(x), y(y)
	{
		if (!IsPaintedGround(this->info.kind)) return;

		std::array<std::array<GroundInfo, 5>, 5> around;
		for (int i = 0; i < 5; i++) {
			for (int j = 0; j < 5; j++) around[i][j] = GetViewGround(x + i - 2, y + j - 2);
		}
		const bool is_water = IsWaterGround(this->info.kind);
		for (int i = 0; i < 3; i++) {
			for (int j = 0; j < 3; j++) {
				const GroundInfo &tile = around[i + 1][j + 1];
				/* Canals have walls instead of banks, but no wall towards other water. */
				const bool water = tile.kind == GroundKind::Canal ? is_water : IsWaterGround(tile.kind);
				this->river[i][j] = water ? 0 : 1;
				this->wide[i][j] = tile.land / 49.0f;
				this->soil[i][j] = tile.soil / 4.0f;
				this->cover[i][j] = tile.cover / 4.0f;
				this->has_river |= tile.kind == GroundKind::River;
				this->has_soil |= tile.soil != 0;
				this->has_cover |= tile.cover != 0;
			}
		}
		for (int i = 0; i < 4; i++) {
			for (int j = 0; j < 4; j++) {
				const int height = GetViewHeight(x + i - 1, y + j - 1);
				this->height[i][j] = height;
				this->has_slope |= height != heights[0];
				/* Flat land may be as low as the sea. */
				bool land = height > 0;
				for (int k = 0; k < 4 && !land; k++) {
					const GroundKind kind = around[i + k / 2][j + k % 2].kind;
					land = !IsWaterGround(kind) && kind != GroundKind::Coast && GetViewHeight(x + i - 2 + k / 2, y + j - 2 + k % 2) == 0 &&
							GetViewHeight(x + i - 1 + k / 2, y + j - 2 + k % 2) == 0 && GetViewHeight(x + i - 2 + k / 2, y + j - 1 + k % 2) == 0 &&
							GetViewHeight(x + i - 1 + k / 2, y + j - 1 + k % 2) == 0;
				}
				this->land[i][j] = land ? 1 : 0;
				this->has_sea |= !land;
			}
		}
		if (!this->has_sea) return;
		switch (this->info.kind) {
			case GroundKind::Coast:
			case GroundKind::Sea:
			case GroundKind::Reef: break;
			case GroundKind::Land:
			case GroundKind::Rocks: {
				/* New land becomes coast only after a while. Until then, show it as coast when it is next to the sea. */
				const bool flat = std::ranges::all_of(heights, [&](int height) { return height == heights[0]; });
				bool next_to_sea = false;
				for (int i = 1; i <= 3; i++) {
					for (int j = 1; j <= 3; j++) next_to_sea |= around[i][j].kind == GroundKind::Sea || around[i][j].kind == GroundKind::Reef;
				}
				if (flat || !next_to_sea) this->has_sea = false;
				break;
			}
			default: this->has_sea = false; break;
		}
	}

	/** Above 0 on land, and below 0 in the water. */
	float GetShore(float u, float v) const
	{
		if (this->info.kind == GroundKind::Canal) return -1;
		float shore = 1;
		const float wx = this->x + u, wy = this->y + v;
		if (this->has_sea) {
			shore = GetField(this->land, GetCornerWeights(u), GetCornerWeights(v)) - 0.42f;
			if (shore > -0.419f && shore < 0.579f) shore += 0.17f * Noise(wx * 1.7f, wy * 1.7f, 41) + 0.05f * Noise(wx * 6, wy * 6, 42);
		}
		if (this->has_river) {
			float river = GetField(this->river, GetTileWeights(u), GetTileWeights(v)) - 0.48f;
			if (river > -0.479f && river < 0.519f) river += 0.07f * Noise(wx * 1.7f, wy * 1.7f, 43) + 0.05f * Noise(wx * 6, wy * 6, 42);
			shore = std::min(shore, river);
		}
		return shore;
	}

	/** Can there be a shore on this tile? */
	bool HasShore() const
	{
		return this->info.kind != GroundKind::Canal && (this->has_river || (this->has_sea && GetField(this->land, GetCornerWeights(0.5f), GetCornerWeights(0.5f)) > 0));
	}

	/** Get the position in viewport coordinates of a place on the tile. */
	std::pair<float, float> GetPosition(float u, float v) const
	{
		auto get = [&](auto member) {
			const float top = this->corners[0].*member, left = this->corners[1].*member, right = this->corners[2].*member, bottom = this->corners[3].*member;
			if (this->split_top) return u >= v ? top + (left - top) * u + (bottom - left) * v : top + (right - top) * v + (bottom - right) * u;
			return u + v <= 1 ? top + (left - top) * u + (right - top) * v : bottom + (left - bottom) * (1 - v) + (right - bottom) * (1 - u);
		};
		return {get(&Point::x), get(&Point::y)};
	}

	/**
	 * Get the colour of a pixel.
	 * @param u Position along the X axis of the tile, from 0 to 1.
	 * @param v Position along the Y axis of the tile, from 0 to 1.
	 * @param px Horizontal position on the map, in pixels of the zoom level.
	 * @param py Vertical position on the map, in pixels of the zoom level.
	 */
	Colour GetColour(const GroundTextures &textures, float u, float v, int px, int py, ZoomLevel zoom) const
	{
		const float shore = this->has_sea || this->has_river || this->info.kind == GroundKind::Canal ? this->GetShore(u, v) : 1.0f;
		const float wx = this->x + u, wy = this->y + v;
		if (shore < 0) return this->GetWater(textures, u, v, shore, px, py, zoom);

		const Weights3 tu = GetTileWeights(u), tv = GetTileWeights(v);
		const float patches = textures.GetBare(wx, wy);
		float soil = patches + (this->has_soil ? GetField(this->soil, tu, tv) * 0.9f : 0.0f);
		soil = Step(0.5f, 0.72f, soil);
		if (shore < 0.5f) soil = std::max(soil, 1 - Step(0.16f, 0.30f, shore + patches * 0.25f));

		float cover = 0;
		if (this->has_cover) cover = Step(0.36f, 0.56f, GetField(this->cover, tu, tv) + patches * 0.4f);

		GroundColour c{};
		if (soil < 1) c = GetGrass(textures, px, py, zoom);
		if (soil > 0) c = Mix(c, textures.soil.Get(px, py, zoom), soil);
		if (cover > 0) {
			const bool sand = _settings_game.game_creation.landscape == LandscapeType::Tropic;
			/* Some of the soil still shows through. */
			c = Mix(c, (sand ? textures.sand : textures.snow).Get(px, py, zoom), cover * (1 - soil * (sand ? 0.3f : 0.45f)));
		}
		if (shore < 0.1f) c = c * (0.62f + 3.8f * shore); // Wet.
		if (this->has_slope) c = c * this->GetLight(u, v);
		return ToColour(c);
	}

private:
	int x, y;             ///< View coordinates of the tile.
	Field4 height;        ///< Height of the corners.
	Field4 land;          ///< Corners which are not in the sea.
	Field3 river;         ///< Tiles which are not water.
	Field3 wide;          ///< Share of land in the area around the tiles.
	Field3 soil;          ///< Visible soil.
	Field3 cover;         ///< Snow or sand.
	bool has_sea = false;
	bool has_river = false;
	bool has_soil = false;
	bool has_cover = false;
	bool has_slope = false;

	/** Brightness of a slope. The sun is on the right. */
	float GetLight(float u, float v) const
	{
		const float du = GetField(this->height, GetCornerSlopes(u), GetCornerWeights(v)), dv = GetField(this->height, GetCornerWeights(u), GetCornerSlopes(v));
		const float light = (du - dv) * 0.5f + (dv + du) * 0.12f;
		return 1 + light / (1 + std::abs(light) * (light < 0 ? 1.2f : 0.6f));
	}

	Colour GetWater(const GroundTextures &textures, float u, float v, float shore, int px, int py, ZoomLevel zoom) const
	{
		const float wx = this->x + u, wy = this->y + v;
		const float wide = GetField(this->wide, GetTileWeights(u), GetTileWeights(v));
		/* Two sizes of the same waves, so that it does not show where the picture repeats. */
		const float swell = (textures.swell.Get(px, py, zoom) + textures.swell.Get((px * 3) >> 2, (py * 3) >> 2, zoom)) * 0.72f;
		GroundColour c = Mix(GroundColour{11, 37, 66}, GroundColour{24, 80, 104}, wide * 1.5f);
		if (shore > -0.34f) c = Mix(c, GroundColour{62, 120, 118}, Step(-0.34f, 0.0f, shore) * 0.75f);
		c = c * (1 + swell * 0.3f);
		const float glint = swell > 0.6f ? Step(0.6f, 0.9f, swell) * Step(-0.2f, 0.4f, Noise(wx * 0.45f, wy * 0.45f, 57)) : 0.0f;
		c = Mix(c, GroundColour{120, 160, 180}, glint * 0.5f);

		const bool rapids = this->info.kind == GroundKind::River && (this->corners[0].y * 2 != this->corners[1].y + this->corners[2].y - static_cast<int>(TILE_PIXELS * ZOOM_BASE) || this->corners[1].y != this->corners[2].y);
		if (rapids) c = Mix(c, GroundColour{222, 232, 232}, Step(-0.05f, 0.5f, Fractal(wx * 7, wy * 7, 56)) * 0.8f);
		/* Foam along the shore, broken into pieces. */
		if (shore > -0.3f) {
			const float pieces = Fractal(wx * 9, wy * 9, 54);
			const float edge = Step(-0.085f - pieces * 0.07f, -0.015f, shore);
			const float line = Step(0.03f, 0.0f, std::abs(shore + 0.15f + pieces * 0.05f)) * Step(-0.05f, 0.25f, pieces);
			/* The water of rivers and lakes is calm. */
			const float strength = this->has_sea || rapids ? 1.0f : 0.35f;
			c = Mix(c, GroundColour{226, 234, 232}, strength * std::max(edge * (0.55f + 0.45f * Noise(wx * 40, wy * 40, 55)), line * 0.55f));
		}
		return ToColour(c, glint > 0.35f ? PaintedGround::GLITTER : 255);
	}
};

/** A stone on a shore or field. */
struct Stone {
	float x, y; ///< Position in viewport coordinates.
	float size; ///< Radius in viewport coordinates.
	uint32_t seed;
	float wet;  ///< How much foam is around it, from 0 to 1.
};

/** Add the stones of a tile. */
static void AddStones(std::vector<Stone> &stones, const TilePainter &tile, int x, int y)
{
	const bool reef = tile.info.kind == GroundKind::Reef;
	const bool rocks = reef || tile.info.kind == GroundKind::Rocks;
	if (!rocks && !tile.HasShore()) return;

	constexpr int CELLS = 9;
	for (int i = 0; i < CELLS; i++) {
		for (int j = 0; j < CELLS; j++) {
			const int cx = x * CELLS + i, cy = y * CELLS + j;
			const float u = (i + FixedRandom(cx, cy, 71)) / CELLS, v = (j + FixedRandom(cx, cy, 72)) / CELLS;
			const float shore = tile.GetShore(u, v);
			const float cluster = Noise((x + u) * 2.3f, (y + v) * 2.3f, 73);
			const float chance = FixedRandom(cx, cy, 74);
			const bool sea = tile.info.height == 0 && tile.info.kind != GroundKind::River;
			const bool on_shore = shore > -0.07f && shore < 0.13f && chance < (sea ? 0.72f : 0.3f) + cluster * 0.45f;
			const bool on_field = rocks && chance < (reef ? std::max(0.0f, cluster) * 0.9f : 0.25f);
			if (!on_shore && !on_field) continue;
			const float size = FixedRandom(cx, cy, 75);
			const auto [sx, sy] = tile.GetPosition(u, v);
			stones.push_back({sx, sy, (sea || on_field ? 6 : 4) + 13 * size * size + (on_field ? 4 : 0), Hash(cx, cy, 76), 1 - Step(-0.03f, 0.02f, shore)});
		}
	}
}

/** Paint a stone on the ground which has been painted already. */
static void PaintStone(Block &block, const Stone &stone, int left, int top, float scale)
{
	const float cx = stone.x * scale - left, cy = stone.y * scale - top, size = stone.size * scale;
	const int seed = stone.seed & 0xFFFF;
	const float flat = 0.68f + 0.2f * FixedRandom(seed, 1, 81), turn_a = FixedRandom(seed, 2, 81) * 6.28f, turn_b = FixedRandom(seed, 3, 81) * 6.28f;
	const GroundColour base = Mix(Mix(GroundColour{150, 132, 112}, GroundColour{176, 168, 154}, FixedRandom(seed, 4, 81)), GroundColour{104, 92, 80}, FixedRandom(seed, 5, 81) * 0.5f);
	const int first_x = std::max(0, static_cast<int>(cx - size * 2.2f)), last_x = std::min(BLOCK_SIZE - 1, static_cast<int>(cx + size * 1.5f));
	const int first_y = std::max(0, static_cast<int>(cy - size * 1.6f)), last_y = std::min(BLOCK_SIZE - 1, static_cast<int>(cy + size * 1.2f));

	for (const bool shadow : {true, false}) {
		for (int y = first_y; y <= last_y; y++) {
			for (int x = first_x; x <= last_x; x++) {
				Colour &dst = block[static_cast<size_t>(y) * BLOCK_SIZE + x];
				if (dst.a <= PaintedGround::ART) continue;
				const GroundColour ground{static_cast<float>(dst.r), static_cast<float>(dst.g), static_cast<float>(dst.b)};
				const float u = (x + 0.5f - cx) / size;
				float v = (y + 0.5f - cy) / size;
				if (shadow) {
					const float distance = std::hypot((u + 0.55f) / 1.25f, (v - 0.22f) / 0.6f);
					if (distance < 1) dst = ToColour(ground * (1 - 0.5f * Step(1.0f, 0.5f, distance)));
					continue;
				}
				v = (v + 0.3f) / flat;
				const float angle = std::atan2(v, u);
				const float distance = std::hypot(u, v) / (1 + 0.10f * std::sin(angle * 3 + turn_a) + 0.07f * std::sin(angle * 5 + turn_b));
				if (distance >= 1) continue;
				/* Broken stones have planes, so the direction of the surface is partly rounded. */
				auto facet = [](float n) { return std::round(n * 2.2f) / 2.2f * 0.6f + n * 0.4f; };
				const float nx = facet(u + 0.38f * Noise(u * 1.9f + seed % 97, v * 1.9f, 82)), ny = facet(v + 0.38f * Noise(u * 1.9f, v * 1.9f + seed % 89, 83));
				const float nz = std::sqrt(std::max(0.05f, 1 - nx * nx - ny * ny));
				float light = 0.34f + 0.74f * std::max(0.0f, nx * 0.52f - ny * 0.58f + nz * 0.52f);
				light *= 1 + 0.16f * Noise(u * 9, v * 9 + seed % 83, 84);
				if (v > 0.55f) light *= 1 - (v - 0.55f) * 0.9f;
				GroundColour c = base * light;
				if (stone.wet > 0 && v > 0.45f) c = Mix(c, GroundColour{222, 230, 228}, stone.wet * Step(0.5f, 0.95f, v) * 0.8f);
				dst = ToColour(Mix(ground, c, Step(1.0f, 1.0f - 1.3f / std::max(size, 1.3f), distance)));
			}
		}
	}
}

/** Get the corners of a tile in viewport coordinates, in the order top, left, right, bottom. */
static std::array<Point, 4> GetTileCorners(int x, int y, const std::array<int, 4> &heights)
{
	std::array<Point, 4> corners;
	for (int i = 0; i < 4; i++) corners[i] = RemapViewCoords((x + i % 2) * TILE_SIZE, (y + i / 2) * TILE_SIZE, heights[i] * TILE_HEIGHT);
	return corners;
}

static std::array<int, 4> GetTileHeights(int x, int y)
{
	return {GetViewHeight(x, y), GetViewHeight(x + 1, y), GetViewHeight(x, y + 1), GetViewHeight(x + 1, y + 1)};
}

/**
 * Call a function for every pixel of a tile.
 * @param corners Corners of the tile in viewport coordinates.
 * @param split_top Whether the tile is folded from the top to the bottom corner.
 * @param left Left edge of the area in pixels of the map.
 * @param top Top edge of the area in pixels of the map.
 * @param func Called with the position in the area, and the position in the tile from 0 to 1.
 */
template <typename F>
static void ForEachTilePixel(const std::array<Point, 4> &corners, bool split_top, int left, int top, int width, int height, float scale, F func)
{
	static constexpr std::array<std::array<std::array<uint8_t, 3>, 2>, 2> TRIANGLES{{{{{0, 1, 2}, {3, 2, 1}}}, {{{0, 1, 3}, {0, 3, 2}}}}};
	std::array<float, 4> x, y;
	for (int i = 0; i < 4; i++) {
		x[i] = corners[i].x * scale - left;
		y[i] = corners[i].y * scale - top;
	}
	for (const auto &[a, b, c] : TRIANGLES[split_top]) {
		const float bx = x[b] - x[a], by = y[b] - y[a], cx = x[c] - x[a], cy = y[c] - y[a];
		const float size = bx * cy - cx * by;
		if (std::abs(size) < 0.01f) continue;
		const int first_y = std::max(0, static_cast<int>(std::floor(std::min({y[a], y[b], y[c]})))), last_y = std::min(height - 1, static_cast<int>(std::ceil(std::max({y[a], y[b], y[c]}))));
		const int first_x = std::max(0, static_cast<int>(std::floor(std::min({x[a], x[b], x[c]})))), last_x = std::min(width - 1, static_cast<int>(std::ceil(std::max({x[a], x[b], x[c]}))));
		for (int py = first_y; py <= last_y; py++) {
			for (int px = first_x; px <= last_x; px++) {
				const float dx = px + 0.5f - x[a], dy = py + 0.5f - y[a];
				const float p = (dx * cy - cx * dy) / size, q = (bx * dy - dx * by) / size;
				/* Pixels on an edge belong to both sides, so that there are no gaps. */
				if (p < -0.0005f || q < -0.0005f || p + q > 1.0005f) continue;
				const float u = (a & 1) + ((b & 1) - (a & 1)) * p + ((c & 1) - (a & 1)) * q, v = (a >> 1) + ((b >> 1) - (a >> 1)) * p + ((c >> 1) - (a >> 1)) * q;
				func(px, py, Clamp(u, 0.0f, 1.0f), Clamp(v, 0.0f, 1.0f));
			}
		}
	}
}

/** Paint a block of the map. */
static Block PaintBlock(int block_x, int block_y, ZoomLevel zoom)
{
	Block block(BLOCK_SIZE * BLOCK_SIZE, Colour(0, 0, 0, 0));
	const GroundTextures &textures = GetGroundTextures();
	const float scale = 1.0f / (1 << to_underlying(zoom));
	const int left = block_x * BLOCK_SIZE, top = block_y * BLOCK_SIZE;

	/* Stones of tiles next to the block may reach into it. */
	static constexpr int MARGIN = 64;
	const int view_left = ScaleByZoom(left, zoom) - MARGIN, view_right = ScaleByZoom(left + BLOCK_SIZE, zoom) + MARGIN;
	const int view_top = ScaleByZoom(top, zoom) - MARGIN, view_bottom = ScaleByZoom(top + BLOCK_SIZE, zoom) + MARGIN;

	/* Columns and rows as in ViewportAddLandscape. A tile may be drawn higher than its row, as far as the map is high. */
	constexpr int HALF_WIDTH = TILE_PIXELS * ZOOM_BASE, HALF_HEIGHT = TILE_PIXELS / 2 * ZOOM_BASE;
	const int first_column = DivTowardsNegativeInf(view_left, HALF_WIDTH) - 1, last_column = DivTowardsPositiveInf(view_right, HALF_WIDTH) + 1;
	const int first_row = DivTowardsNegativeInf(view_top, HALF_HEIGHT) - 2;
	const int last_row = DivTowardsPositiveInf(view_bottom + static_cast<int>((_settings_game.construction.map_height_limit + 1) * TILE_HEIGHT * ZOOM_BASE), HALF_HEIGHT);

	std::vector<Stone> stones;
	for (int row = first_row; row <= last_row; row++) {
		for (int column = first_column; column <= last_column; column++) {
			if ((row + column) % 2 != 0) continue;
			const int x = (row - column) / 2, y = (row + column) / 2;
			const std::array<int, 4> heights = GetTileHeights(x, y);
			const std::array<Point, 4> corners = GetTileCorners(x, y, heights);
			if (std::max({corners[0].y, corners[1].y, corners[2].y, corners[3].y}) < view_top || std::min({corners[0].y, corners[1].y, corners[2].y, corners[3].y}) > view_bottom) continue;

			const TilePainter tile(x, y, corners, heights);
			if (tile.info.kind == GroundKind::Sprites) continue;
			ForEachTilePixel(corners, tile.split_top, left, top, BLOCK_SIZE, BLOCK_SIZE, scale, [&](int px, int py, float u, float v) {
				Colour &dst = block[static_cast<size_t>(py) * BLOCK_SIZE + px];
				if (tile.info.kind == GroundKind::Fields) {
					if (dst.a == 0) dst = Colour(0, 0, 0, PaintedGround::ART);
				} else {
					dst = tile.GetColour(textures, u, v, left + px, top + py, zoom);
				}
			});
			AddStones(stones, tile, x, y);
		}
	}

	std::ranges::sort(stones, [](const Stone &a, const Stone &b) { return std::tie(a.y, a.x, a.seed) < std::tie(b.y, b.x, b.seed); });
	for (const Stone &stone : stones) PaintStone(block, stone, left, top, scale);
	return block;
}

/** Get a block of the map, which is painted when it is not in the store. */
static std::shared_ptr<const Block> GetBlock(int x, int y, ZoomLevel zoom)
{
	const uint64_t key = GetBlockKey(x, y, zoom);
	{
		std::lock_guard lock(_block_mutex);
		if (auto it = _blocks.find(key); it != _blocks.end()) {
			it->second.used = ++_block_clock;
			return it->second.block;
		}
	}
	auto block = std::make_shared<const Block>(PaintBlock(x, y, zoom));

	std::lock_guard lock(_block_mutex);
	if (_blocks.size() >= MAX_BLOCKS) {
		/* Remove the half which has not been used for the longest time. */
		std::vector<uint64_t> used;
		used.reserve(_blocks.size());
		for (const auto &it : _blocks) used.push_back(it.second.used);
		std::ranges::nth_element(used, used.begin() + used.size() / 2);
		const uint64_t limit = used[used.size() / 2];
		for (auto it = _blocks.begin(); it != _blocks.end();) {
			if (it->second.used < limit) {
				it = _blocks.erase(it);
			} else {
				++it;
			}
		}
	}
	_blocks[key] = {block, ++_block_clock};
	return block;
}

/** Prepare for another area, but keep the allocated memory. */
void PaintedGround::Clear()
{
	this->grid.clear();
	this->hidden.clear();
	this->pixels.clear();
}

/** Show the edges of a tile, in view coordinates. */
void PaintedGround::AddGridTile(int x, int y) { this->grid.emplace_back(x, y); }

/** Do not paint a tile, in view coordinates. */
void PaintedGround::AddHiddenTile(int x, int y) { this->hidden.emplace_back(x, y); }

/** Paint the ground of an area. */
void PaintedGround::Paint(const DrawPixelInfo &dpi)
{
	this->pixels.clear();
	if (dpi.zoom > ZoomLevel::Out8x || _ground_info.empty()) return;

	const int left = UnScaleByZoomLower(dpi.left, dpi.zoom), top = UnScaleByZoomLower(dpi.top, dpi.zoom);
	this->width = UnScaleByZoom(dpi.width, dpi.zoom);
	this->height = UnScaleByZoom(dpi.height, dpi.zoom);
	this->pixels.resize(static_cast<size_t>(this->width) * this->height);

	for (int by = DivTowardsNegativeInf(top, BLOCK_SIZE); by * BLOCK_SIZE < top + this->height; by++) {
		for (int bx = DivTowardsNegativeInf(left, BLOCK_SIZE); bx * BLOCK_SIZE < left + this->width; bx++) {
			const auto block = GetBlock(bx, by, dpi.zoom);
			const int first_x = std::max(bx * BLOCK_SIZE, left), last_x = std::min((bx + 1) * BLOCK_SIZE, left + this->width);
			for (int y = std::max(by * BLOCK_SIZE, top); y < std::min((by + 1) * BLOCK_SIZE, top + this->height); y++) {
				std::copy_n(block->data() + (y - by * BLOCK_SIZE) * BLOCK_SIZE + first_x - bx * BLOCK_SIZE, last_x - first_x, this->pixels.data() + static_cast<size_t>(y - top) * this->width + first_x - left);
			}
		}
	}

	const float scale = 1.0f / (1 << to_underlying(dpi.zoom));
	for (const Point &tile : this->hidden) {
		const std::array<int, 4> heights = GetTileHeights(tile.x, tile.y);
		ForEachTilePixel(GetTileCorners(tile.x, tile.y, heights), heights[0] == heights[3], left, top, this->width, this->height, scale, [&](int x, int y, float, float) {
			this->pixels[static_cast<size_t>(y) * this->width + x] = Colour(0, 0, 0, 0);
		});
	}

	/* The two upper edges of each tile; the others belong to its neighbours. */
	const int thickness = dpi.zoom == ZoomLevel::Min ? 2 : 1;
	for (const Point &tile : this->grid) {
		const std::array<Point, 4> corners = GetTileCorners(tile.x, tile.y, GetTileHeights(tile.x, tile.y));
		for (int side : {1, 2}) {
			const float x0 = corners[0].x * scale - left, y0 = corners[0].y * scale - top;
			const float x1 = corners[side].x * scale - left, y1 = corners[side].y * scale - top;
			const int steps = std::max(1, static_cast<int>(std::abs(x1 - x0)));
			for (int i = 0; i < steps; i++) {
				const int x = static_cast<int>(std::floor(x0 + (x1 - x0) * (i + 0.5f) / steps)), y = static_cast<int>(std::floor(y0 + (y1 - y0) * (i + 0.5f) / steps));
				for (int j = 0; j < thickness; j++) {
					if (!IsInsideBS(x, 0, this->width) || !IsInsideBS(y + j, 0, this->height)) continue;
					Colour &c = this->pixels[static_cast<size_t>(y + j) * this->width + x];
					if (c.a > ART) c = Colour(c.r * 5 / 8, c.g * 5 / 8, c.b * 5 / 8, 255);
				}
			}
		}
	}
}
