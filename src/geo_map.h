/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file geo_map.h Making a map of a real place from elevation tiles and lists of towns.
 *
 * Positions are in the Web Mercator projection, with both axes scaled to 0..1 (x to the east, y to the south).
 * The elevation is downloaded as PNG tiles of 256x256 pixels ("terrarium" format) and kept in the personal directory.
 * The result is stored as a heightmap with, next to it, a town data file with the same name.
 */

#ifndef GEO_MAP_H
#define GEO_MAP_H

#include "string_type.h"

#include "tile_type.h"

#include <array>
#include <compare>
#include <memory>
#include <optional>
#include <span>
#include <vector>

struct Window;

/** A position in the Web Mercator projection, scaled to 0..1. */
struct GeoPoint {
	double x = 0; ///< West to east.
	double y = 0; ///< North to south.
};

GeoPoint GeoProject(double latitude, double longitude);
double GeoLatitude(double y);
double GeoLongitude(double x);
double GeoWidthOfKm(double km, double y);

/** Identification of an elevation tile. */
struct GeoTileID {
	uint8_t zoom = 0; ///< Zoom level; there are 2^zoom tiles in both directions.
	uint32_t x = 0; ///< Column, from the west.
	uint32_t y = 0; ///< Row, from the north.

	auto operator<=>(const GeoTileID &) const = default;
};

static constexpr uint GEO_TILE_SIZE = 256; ///< Number of pixels in both directions of a tile.
static constexpr uint GEO_MAX_ZOOM = 13; ///< Most detailed tiles to use.

/** The elevations of a tile. */
struct GeoTile {
	static constexpr int UNITS_PER_METRE = 2; ///< Precision of the elevation.

	std::array<int16_t, GEO_TILE_SIZE * GEO_TILE_SIZE> elevation; ///< Elevation, in units of 1 / UNITS_PER_METRE. Only positive when above the sea.

	float Get(uint x, uint y) const { return static_cast<float>(this->elevation[y * GEO_TILE_SIZE + x]) / UNITS_PER_METRE; }
};

/** State of a tile. */
enum class GeoTileState : uint8_t {
	Missing, ///< Not requested.
	Loading, ///< Being downloaded.
	Ready, ///< Available.
	Failed, ///< Could not be downloaded.
};

std::unique_ptr<GeoTile> DecodeGeoTile(std::span<const uint8_t> png);
void RemoveGeoTileSpikes(GeoTile &tile, double pixel_size);
const GeoTile *GetGeoTile(const GeoTileID &id);
GeoTileState RequestGeoTile(const GeoTileID &id, bool retry = false);
void CancelGeoTileRequests();
void TrimGeoTiles(size_t keep);
uint64_t GetGeoTileGeneration();

/** A place to jump to. */
struct GeoPlace {
	uint8_t level = 0; ///< Indentation in the list.
	std::string name; ///< Name of the place.
	GeoPoint centre; ///< Middle of the place.
	double width_km = 0; ///< Width that shows the place.
};

/** A town in the lists that come with the game. */
struct GeoTown {
	/** When to use a town. */
	enum class Level : uint8_t {
		Always, ///< Always.
		Coarse, ///< Only when the wards of the city are not separate towns.
		Fine, ///< Only when the wards of the city are separate towns.
	};

	Level level = Level::Always; ///< When to use the town.
	std::string name; ///< Name of the town.
	std::string region; ///< Name of the region, to tell apart towns with the same name; may be empty.
	GeoPoint pos; ///< Position of the town.
	uint population = 0; ///< Real population.
};

const std::vector<GeoPlace> &GetGeoPlaces();
const std::vector<GeoTown> &GetGeoTowns();

/** A lake or river in the lists that come with the game. */
struct GeoWater {
	uint importance = 0; ///< Length of a river in km, or size of a lake in 0.01 square km.
	std::vector<GeoPoint> points; ///< The shore of a lake, or the course of a river from the source to the mouth.
	GeoPoint min; ///< North west corner of the smallest rectangle around the points.
	GeoPoint max; ///< South east corner of the smallest rectangle around the points.
};

const std::vector<GeoWater> &GetGeoLakes();
const std::vector<GeoWater> &GetGeoRivers();
const std::vector<GeoWater> &GetGeoRoads();
const std::vector<GeoWater> &GetGeoRailways();

/** What a real factory, power station or mine is. */
enum class GeoIndustryKind : uint8_t {
	PowerStation, ///< Power station with fuel.
	Refinery, ///< Oil refinery or tanks.
	SteelMill, ///< Steel mill.
	PaperMill, ///< Paper mill.
	Sawmill, ///< Sawmill.
	Mine, ///< Mine or quarry.
	Factory, ///< Another factory.
	End, ///< End marker.
};

/** A real factory, power station or mine. */
struct GeoIndustry {
	GeoIndustryKind kind = GeoIndustryKind::Factory; ///< What it is.
	GeoPoint pos; ///< Where it is.
};

const std::vector<GeoIndustry> &GetGeoIndustries();

/** How land is used. */
enum class GeoLandUse : uint8_t {
	Other, ///< Grass, bare land, or unknown.
	Forest, ///< Forest.
	Farmland, ///< Fields.
	Urban, ///< Buildings.
	End, ///< End marker.
};

GeoLandUse GetGeoLandUse(const GeoPoint &pos, double size);

/** How many towns to put on the map. */
enum class GeoTownDensity : uint8_t {
	Few, ///< Only large towns.
	Normal, ///< Normal.
	Many, ///< Also small towns.
	End, ///< End marker.
};

/** How much to exaggerate the height. */
enum class GeoRelief : uint8_t {
	Low, ///< Easy to build on.
	Normal, ///< Normal.
	High, ///< Steep mountains.
	End, ///< End marker.
};

/** Which real roads to build. */
enum class GeoRoads : uint8_t {
	None, ///< No roads.
	Main, ///< Motorways and national roads.
	Many, ///< Also other important roads.
	End, ///< End marker.
};

/** What to make a map of. */
struct GeoMapSettings {
	GeoPoint centre; ///< Middle of the area.
	double width_km = 100; ///< Width, from west to east, at the middle of the area.
	uint rows = 512; ///< Number of map tiles from north to south.
	uint cols = 512; ///< Number of map tiles from west to east.
	GeoRelief relief = GeoRelief::Normal; ///< Exaggeration of the height.
	GeoTownDensity density = GeoTownDensity::Normal; ///< Number of towns.
	uint max_population = 6000; ///< Population of the largest towns in the game.
	uint max_height = 255; ///< Highest allowed height level.
	GeoRoads roads = GeoRoads::Main; ///< The roads to build.
	bool industries = true; ///< Whether industries are close to real ones.
	bool railways = true; ///< Whether to draw the real railways as a plan.

	double GetWidth() const { return GeoWidthOfKm(this->width_km, this->centre.y); }
	double GetHeight() const { return this->GetWidth() * this->rows / this->cols; }
	double GetMetresPerTile() const { return this->width_km * 1000 / this->cols; }
	uint GetZoom() const;
	std::vector<GeoTileID> GetTiles() const;
	void Clamp();
};

/** A town to put on the map. */
struct GeoMapTown {
	std::string name; ///< Name of the town.
	uint population = 0; ///< Population to grow to.
	bool city = false; ///< Whether the town is a city.
	double x = 0; ///< Position from west to east, 0..1.
	double y = 0; ///< Position from north to south, 0..1.
};

/** What water is on a map tile. */
enum class GeoWaterType : uint8_t {
	None, ///< Land or sea.
	Lake, ///< A lake.
	River, ///< A river.
};

/** A railway to draw on the map. */
struct GeoMapRailway {
	bool main = false; ///< Whether it is a main line.
	std::vector<uint32_t> tiles; ///< The corners of the line; row * #GeoMap::cols + column.
};

/** An industry on the map. */
struct GeoMapIndustry {
	GeoIndustryKind kind = GeoIndustryKind::Factory; ///< What it is.
	uint32_t tile = 0; ///< Where it is; row * #GeoMap::cols + column.
};

/** A map of a real place. */
struct GeoMap {
	uint rows = 0; ///< Number of map tiles from north to south.
	uint cols = 0; ///< Number of map tiles from west to east.
	uint height_levels = 1; ///< Height level of the highest place.
	float highest = 0; ///< Real elevation of the highest place in metres.
	std::vector<uint8_t> levels; ///< Height levels, by row; 0 is sea.
	std::vector<uint8_t> water; ///< Lakes and rivers, by row; a #GeoWaterType.
	std::vector<uint8_t> land; ///< Use of the land, by row; a #GeoLandUse.
	std::vector<GeoMapTown> towns; ///< The towns.
	std::vector<std::vector<uint32_t>> roads; ///< The adjacent map tiles of each road; row * cols + column. A road may end at one that comes before it.
	std::vector<GeoMapRailway> railways; ///< The railways.
	std::optional<std::vector<GeoMapIndustry>> industries; ///< The real industries, when industries have to be there.
};

void FillGeoMapPuddles(std::span<uint8_t> levels, uint rows, uint cols, uint max_size);
std::vector<GeoMapTown> SelectGeoMapTowns(const GeoMapSettings &settings, std::span<const GeoTown> towns);
std::optional<GeoMap> BuildGeoMap(const GeoMapSettings &settings);
double GetGeoRiverLength(double metres_per_tile);
void LimitGeoMapSlopes(std::span<uint8_t> levels, uint rows, uint cols);
bool IsGeoRiverSlope(std::span<const uint8_t> levels, uint cols, uint row, uint col);
void AddGeoMapWater(const GeoMapSettings &settings, std::span<const GeoWater> lakes, std::span<const GeoWater> rivers, GeoMap &map);
std::vector<std::vector<uint32_t>> SelectGeoMapRoads(const GeoMapSettings &settings, std::span<const GeoWater> roads, const GeoMap &map);
std::vector<GeoMapRailway> SelectGeoMapRailways(const GeoMapSettings &settings, std::span<const GeoWater> railways);
uint8_t GeoLevelToGrey(uint level, uint height_levels);
std::optional<std::string> SaveGeoMap(const GeoMapSettings &settings, const GeoMap &map);

std::optional<std::string> GetGeoMapTownFile(std::string_view heightmap);
std::optional<std::string> GetGeoMapWaterFile(std::string_view heightmap);
std::optional<std::string> GetGeoMapLandFile(std::string_view heightmap);

/** How a heightmap of a real place has to be loaded, as the towns and the water do not match otherwise. */
struct GeoMapInfo {
	uint rows = 0; ///< Number of map tiles from north to south.
	uint cols = 0; ///< Number of map tiles from west to east.
	uint height_levels = 0; ///< Height level of the highest place.
};

std::optional<GeoMapInfo> GetGeoMapInfo(std::string_view heightmap);
std::vector<TileIndex> LoadGeoMapWater(const std::string &filename);
std::vector<GeoLandUse> LoadGeoMapLandUse(const std::string &filename);

/** What to build on a map of a real place, besides towns and water. */
struct GeoMapFeatures {
	std::vector<std::vector<TileIndex>> roads; ///< See #GeoMap::roads.
	std::array<std::vector<std::vector<TileIndex>>, 2> railways; ///< Lines of the main railways, and of the other ones.
	std::optional<std::array<std::vector<TileIndex>, to_underlying(GeoIndustryKind::End)>> industries; ///< The real industries of each kind, if they have to be used.
};

GeoMapFeatures LoadGeoMapFeatures(std::string_view heightmap);
std::vector<uint32_t> EncodeGeoRuns(std::span<const uint8_t> values);

void ShowGeoMapWindow(Window *parent);

#endif /* GEO_MAP_H */
