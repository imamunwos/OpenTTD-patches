/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file geo_map.cpp Tests for making maps of real places. */

#include "../stdafx.h"

#include "../3rdparty/catch2/catch.hpp"

#include "../clear_map.h"
#include "../geo_map.h"
#include "../landscape.h"
#include "../tile_cmd.h"

#ifdef WITH_PNG
#include <png.h>
#endif /* WITH_PNG */

#include "../safeguards.h"

TEST_CASE("GeoMap - projection")
{
	for (double lat : {-60.0, 0.0, 24.3, 35.68, 45.5, 70.0}) {
		for (double lon : {-179.0, 0.0, 139.77}) {
			const GeoPoint pos = GeoProject(lat, lon);
			CHECK(GeoLatitude(pos.y) == Approx(lat).margin(1e-9));
			CHECK(GeoLongitude(pos.x) == Approx(lon).margin(1e-9));
		}
	}
	/* One degree of longitude at 60 degrees is half of that at the equator. */
	CHECK(GeoWidthOfKm(40075.017 / 720, GeoProject(60, 0).y) == Approx(1.0 / 360));
	/* North is at the top. */
	CHECK(GeoProject(45, 0).y < GeoProject(35, 0).y);
}

TEST_CASE("GeoMap - grey values result in the same height level")
{
	bool same = true;
	for (uint levels = 1; levels <= 255; levels++) {
		for (uint level = 0; level <= levels; level++) {
			const uint grey = GeoLevelToGrey(level, levels);
			/* The conversion of GreyscaleToMapHeights. */
			const uint result = grey == 0 ? 0 : 1 + (grey - 1) * levels / 255;
			if (result != level) same = false;
		}
	}
	CHECK(same);
}

TEST_CASE("GeoMap - puddles")
{
	/* A single tile of water, a larger lake, and water at the edge. */
	std::vector<uint8_t> levels = {
		0, 2, 2, 2, 2, 2,
		2, 2, 2, 2, 2, 2,
		2, 0, 2, 0, 0, 2,
		2, 2, 2, 0, 2, 2,
		2, 2, 2, 2, 2, 2,
	};
	FillGeoMapPuddles(levels, 5, 6, 2);
	CHECK(levels[0] == 0);
	CHECK(levels[2 * 6 + 1] == 1);
	CHECK(levels[2 * 6 + 3] == 0);
	CHECK(levels[2 * 6 + 4] == 0);
	CHECK(levels[3 * 6 + 3] == 0);
}

/** Get a town at a distance from the middle of the map. @return The town. */
static GeoTown MakeTown(const GeoMapSettings &settings, std::string name, double x, double y, uint population, GeoTown::Level level = GeoTown::Level::Always, std::string region = {})
{
	return {level, std::move(name), std::move(region), {settings.centre.x + settings.GetWidth() * x, settings.centre.y + settings.GetHeight() * y}, population};
}

TEST_CASE("GeoMap - choosing towns")
{
	GeoMapSettings settings;
	settings.centre = GeoProject(35.6, 139.6);
	settings.width_km = 100;

	const std::vector<GeoTown> towns = {
		MakeTown(settings, "A", 0, 0, 1000000),
		MakeTown(settings, "Near A", 0.01, 0.01, 900000),
		MakeTown(settings, "Outside", 0.6, 0, 800000),
		MakeTown(settings, "Wards", -0.3, 0, 700000, GeoTown::Level::Fine),
		MakeTown(settings, "City", -0.3, 0, 600000, GeoTown::Level::Coarse),
		MakeTown(settings, "B", 0, -0.3, 50000, GeoTown::Level::Always, "North"),
		MakeTown(settings, "B", 0, 0.3, 0, GeoTown::Level::Always, "South"),
		MakeTown(settings, "A", 0.3, 0.3, 0),
	};
	const auto result = SelectGeoMapTowns(settings, towns);
	REQUIRE(result.size() == 4);
	CHECK(result[0].name == "A");
	CHECK(result[0].population == settings.max_population);
	CHECK(result[0].city);
	CHECK(result[0].x == Approx(0.5));
	CHECK(result[0].y == Approx(0.5));
	CHECK(result[1].name == "City");
	CHECK(result[2].name == "B");
	CHECK(result[2].y == Approx(0.2));
	CHECK_FALSE(result[2].city);
	CHECK(result[3].name == "B(South)");
	CHECK(result[3].population > 0);

	/* With a detailed map, the wards are used. */
	settings.width_km = 20;
	const auto fine = SelectGeoMapTowns(settings, std::vector{MakeTown(settings, "Wards", -0.3, 0, 7, GeoTown::Level::Fine), MakeTown(settings, "City", -0.3, 0, 6, GeoTown::Level::Coarse)});
	REQUIRE(fine.size() == 1);
	CHECK(fine[0].name == "Wards");
}

TEST_CASE("GeoMap - elevation tiles of an area")
{
	GeoMapSettings settings;
	settings.centre = GeoProject(35.6, 139.6);
	for (double width : {1.0, 15.0, 130.0, 2000.0, 1e9}) {
		for (uint cols : {64U, 512U, 4096U}) {
			settings.width_km = width;
			settings.cols = cols;
			settings.Clamp();
			const auto tiles = settings.GetTiles();
			CHECK(!tiles.empty());
			CHECK(tiles.size() <= 400);
			CHECK(settings.centre.x - settings.GetWidth() / 2 >= -1e-9);
			CHECK(settings.centre.x + settings.GetWidth() / 2 <= 1 + 1e-9);
		}
	}
	/* Nothing was downloaded. */
	CHECK_FALSE(BuildGeoMap(settings).has_value());
}

#ifdef WITH_PNG
TEST_CASE("GeoMap - decoding an elevation tile")
{
	std::vector<uint8_t> rgb(GEO_TILE_SIZE * GEO_TILE_SIZE * 3);
	auto set = [&](uint pixel, double elevation) {
		const uint value = static_cast<uint>((elevation + 32768) * 256);
		rgb[pixel * 3] = value >> 16;
		rgb[pixel * 3 + 1] = value >> 8 & 0xFF;
		rgb[pixel * 3 + 2] = value & 0xFF;
	};
	for (uint i = 0; i < GEO_TILE_SIZE * GEO_TILE_SIZE; i++) set(i, 0);
	set(1, 3776);
	set(2, 0.25);
	set(GEO_TILE_SIZE, -100);

	png_image image{};
	image.version = PNG_IMAGE_VERSION;
	image.width = GEO_TILE_SIZE;
	image.height = GEO_TILE_SIZE;
	image.format = PNG_FORMAT_RGB;
	std::vector<uint8_t> png(PNG_IMAGE_PNG_SIZE_MAX(image));
	png_alloc_size_t size = png.size();
	REQUIRE(png_image_write_to_memory(&image, png.data(), &size, 0, rgb.data(), 0, nullptr) != 0);

	auto tile = DecodeGeoTile(std::span(png).first(size));
	REQUIRE(tile != nullptr);
	CHECK(tile->Get(0, 0) == 0);
	CHECK(tile->Get(1, 0) == 3776);
	CHECK(tile->Get(2, 0) > 0);
	CHECK(tile->Get(0, 1) == -100);

	/* Incomplete or wrong files are refused. */
	CHECK(DecodeGeoTile(std::span(png).first(size / 2)) == nullptr);
	CHECK(DecodeGeoTile({}) == nullptr);
}
#endif /* WITH_PNG */

TEST_CASE("GeoMap - errors of the elevation")
{
	auto tile = std::make_unique<GeoTile>();
	auto at = [&](uint x, uint y) -> int16_t & { return tile->elevation[y * GEO_TILE_SIZE + x]; };
	/* A steep mountain, 50 metres per pixel of 100 metres, next to the sea. */
	for (int y = 0; y < static_cast<int>(GEO_TILE_SIZE); y++) {
		for (int x = 0; x < static_cast<int>(GEO_TILE_SIZE); x++) at(x, y) = std::max(0, 40 - std::max(std::abs(x - 60), std::abs(y - 60))) * 50 * GeoTile::UNITS_PER_METRE;
	}
	const auto expected = tile->elevation;
	RemoveGeoTileSpikes(*tile, 100);
	CHECK(tile->elevation == expected);

	at(200, 200) = INT16_MAX;
	at(0, 255) = INT16_MAX;
	at(210, 30) = -3600 * GeoTile::UNITS_PER_METRE;
	RemoveGeoTileSpikes(*tile, 100);
	CHECK(tile->elevation == expected);
}

/** Get a lake or river with points in map tiles. @return The lake or river. */
static GeoWater MakeWater(const GeoMapSettings &settings, std::initializer_list<std::pair<double, double>> points)
{
	GeoWater water;
	water.importance = 10000;
	water.min = {1, 1};
	for (auto [col, row] : points) {
		const GeoPoint p{settings.centre.x + settings.GetWidth() * ((col + 0.5) / settings.cols - 0.5), settings.centre.y + settings.GetHeight() * ((row + 0.5) / settings.rows - 0.5)};
		water.points.push_back(p);
		water.min = {std::min(water.min.x, p.x), std::min(water.min.y, p.y)};
		water.max = {std::max(water.max.x, p.x), std::max(water.max.y, p.y)};
	}
	return water;
}

TEST_CASE("GeoMap - limiting slopes")
{
	std::vector<uint8_t> levels(25, 9);
	levels[12] = 2;
	LimitGeoMapSlopes(levels, 5, 5);
	CHECK(levels == std::vector<uint8_t>{6, 5, 4, 5, 6, 5, 4, 3, 4, 5, 4, 3, 2, 3, 4, 5, 4, 3, 4, 5, 6, 5, 4, 5, 6});
}

TEST_CASE("GeoMap - lakes and rivers")
{
	GeoMapSettings settings;
	settings.centre = GeoProject(35.6, 139.6);
	settings.rows = settings.cols = 64;
	settings.width_km = 64;

	GeoMap map;
	map.rows = map.cols = 64;
	map.levels.resize(64 * 64);
	/* Sea in the west, and hills that rise to the east, with bumps. */
	for (uint row = 0; row < 64; row++) {
		for (uint col = 8; col < 64; col++) map.levels[row * 64 + col] = 1 + (col - 8) / 4 + (row * 7 + col * 3) % 5 / 4;
	}
	const std::vector<GeoWater> lakes = {MakeWater(settings, {{40, 20}, {50, 20}, {50, 30}, {40, 30}})};
	/* One river diagonally through the lake to the sea, and one that flows into it. */
	const std::vector<GeoWater> rivers = {MakeWater(settings, {{60, 12}, {45, 25}, {4, 50}}), MakeWater(settings, {{58, 55}, {30, 34.1}})};
	AddGeoMapWater(settings, lakes, rivers, map);

	/* The game does not have to change any slope. */
	auto limited = map.levels;
	LimitGeoMapSlopes(limited, 64, 64);
	CHECK(limited == map.levels);

	uint lake_tiles = 0;
	uint river_tiles = 0;
	uint unusable = 0;
	const uint lake_level = map.levels[25 * 64 + 45];
	bool lake_flat = true;
	for (uint row = 0; row < 63; row++) {
		for (uint col = 0; col < 63; col++) {
			const auto type = static_cast<GeoWaterType>(map.water[row * 64 + col]);
			if (type == GeoWaterType::None) continue;
			if (!IsGeoRiverSlope(map.levels, 64, row, col)) unusable++;
			if (type == GeoWaterType::River) river_tiles++;
			if (type != GeoWaterType::Lake) continue;
			lake_tiles++;
			for (uint pos : {row * 64 + col, row * 64 + col + 1, row * 64 + col + 64, row * 64 + col + 65}) {
				if (map.levels[pos] != lake_level) lake_flat = false;
			}
		}
	}
	CHECK(unusable == 0);
	CHECK(lake_tiles == 100);
	CHECK(lake_flat);
	CHECK(lake_level > 5);
	CHECK(river_tiles > 80);

	/* From the source of the second river, the water reaches the sea without gaps, and never goes up. */
	auto is_water = [&](int row, int col) { return map.water[row * 64 + col] != 0 || map.levels[row * 64 + col] == 0; };
	std::vector<std::pair<int, int>> todo;
	std::vector<bool> seen(64 * 64);
	for (int row = 50; row < 60; row++) {
		for (int col = 54; col < 62; col++) {
			if (todo.empty() && is_water(row, col)) todo.emplace_back(row, col);
		}
	}
	REQUIRE(!todo.empty());
	bool sea = false;
	for (size_t i = 0; i < todo.size(); i++) {
		const auto [row, col] = todo[i];
		if (map.levels[row * 64 + col] == 0) sea = true;
		for (auto [dr, dc] : {std::pair{-1, 0}, {1, 0}, {0, -1}, {0, 1}}) {
			const int r = row + dr;
			const int c = col + dc;
			if (r < 0 || c < 0 || r >= 63 || c >= 63 || seen[r * 64 + c] || !is_water(r, c)) continue;
			seen[r * 64 + c] = true;
			todo.emplace_back(r, c);
		}
	}
	CHECK(sea);
}

TEST_CASE("GeoMap - rivers that end near other ones")
{
	GeoMapSettings settings;
	settings.centre = GeoProject(35.6, 139.6);
	settings.rows = settings.cols = 64;
	settings.width_km = 64;

	GeoMap map;
	map.rows = map.cols = 64;
	map.levels.assign(64 * 64, 3);
	for (uint row = 0; row < 64; row++) {
		for (uint col = 0; col < 8; col++) map.levels[row * 64 + col] = 0;
	}
	/* The first one ends before there is anything to flow into. */
	const std::vector<GeoWater> rivers = {MakeWater(settings, {{40.5, 5}, {40.5, 45}}), MakeWater(settings, {{60, 50.5}, {2, 50.5}})};
	AddGeoMapWater(settings, {}, rivers, map);

	std::vector<std::pair<int, int>> todo{{20, 40}};
	REQUIRE(map.water[20 * 64 + 40] != 0);
	std::vector<bool> seen(64 * 64);
	uint unusable = 0;
	bool other = false;
	for (size_t i = 0; i < todo.size(); i++) {
		const auto [row, col] = todo[i];
		if (!IsGeoRiverSlope(map.levels, 64, row, col)) unusable++;
		if (row == 50) other = true;
		for (auto [dr, dc] : {std::pair{-1, 0}, {1, 0}, {0, -1}, {0, 1}}) {
			const int pos = (row + dr) * 64 + col + dc;
			if (seen[pos] || map.water[pos] == 0) continue;
			seen[pos] = true;
			todo.emplace_back(row + dr, col + dc);
		}
	}
	CHECK(unusable == 0);
	CHECK(other);

	auto limited = map.levels;
	LimitGeoMapSlopes(limited, 64, 64);
	CHECK(limited == map.levels);
}

TEST_CASE("GeoMap - runs of the land use")
{
	CHECK(EncodeGeoRuns({}).empty());
	CHECK(EncodeGeoRuns(std::vector<uint8_t>{2, 2, 2, 0, 1, 1}) == std::vector<uint32_t>{2, 3, 0, 1, 1, 2});
}

TEST_CASE("GeoMap - fields without a farm")
{
	AllocateMap(64, 64);
	const TileIndex normal = TileXY(10, 10);
	const TileIndex permanent = TileXY(20, 20);
	MakeField(normal, 3, IndustryID::Invalid());
	MakeField(permanent, 3, IndustryID::Invalid());
	SetPermanentField(permanent);
	for (uint i = 0; i < 200; i++) {
		for (TileIndex tile : {normal, permanent}) _tile_type_procs[GetTileType(tile)]->tile_loop_proc(tile);
	}
	CHECK_FALSE(IsClearGround(normal, ClearGround::Fields));
	REQUIRE(IsClearGround(permanent, ClearGround::Fields));
	CHECK(IsPermanentField(permanent));
	CHECK(GetFieldType(permanent) <= 8);
	MakeField(permanent, 3, IndustryID::Invalid());
	CHECK_FALSE(IsPermanentField(permanent));
}

TEST_CASE("GeoMap - choosing roads and railways")
{
	GeoMapSettings settings;
	settings.centre = GeoProject(35.6, 139.6);
	settings.rows = settings.cols = 64;
	settings.width_km = 64;

	GeoMap map;
	map.rows = map.cols = 64;
	map.levels.assign(64 * 64, 1);
	map.water.assign(64 * 64, 0);
	auto make = [&](uint importance, std::initializer_list<std::pair<double, double>> points) {
		GeoWater road = MakeWater(settings, points);
		road.importance = importance;
		return road;
	};
	/* The second one is next to the first one, the third one ends at it, and the last one is not important. */
	const std::vector<GeoWater> roads = {make(1, {{5.5, 20.5}, {55.5, 20.5}}), make(1, {{5.5, 22.5}, {55.5, 22.5}}), make(2, {{30.5, 20.5}, {30.5, 50.5}}), make(3, {{45.5, 20.5}, {45.5, 50.5}})};
	settings.roads = GeoRoads::None;
	CHECK(SelectGeoMapRoads(settings, roads, map).empty());
	settings.roads = GeoRoads::Many;
	CHECK(SelectGeoMapRoads(settings, roads, map).size() == 3);
	settings.roads = GeoRoads::Main;
	const auto result = SelectGeoMapRoads(settings, roads, map);
	REQUIRE(result.size() == 2);
	CHECK(result[0].size() == 51);
	CHECK(result[1].front() == 20 * 64 + 30);
	CHECK(result[1].back() == 50 * 64 + 30);
	for (const auto &road : result) {
		for (size_t i = 1; i < road.size(); i++) {
			const uint32_t step = std::max(road[i], road[i - 1]) - std::min(road[i], road[i - 1]);
			CHECK((step == 1 || step == 64));
		}
	}

	/* A railway that leaves the map is split. */
	const std::vector<GeoWater> railways = {make(1, {{20.5, 30.5}, {20.5, -20}, {40.5, -20}, {40.5, 30.5}}), make(2, {{5.5, 5.5}, {5.5, 30.5}})};
	const auto lines = SelectGeoMapRailways(settings, railways);
	REQUIRE(lines.size() == 2);
	CHECK(lines[0].main);
	CHECK(lines[0].tiles.front() == 30 * 64 + 20);
	CHECK(lines[1].tiles.back() == 30 * 64 + 40);
	settings.width_km = 30;
	CHECK(SelectGeoMapRailways(settings, railways).size() >= 1);
}

TEST_CASE("GeoMap - town data of other heightmaps")
{
	CHECK_FALSE(GetGeoMapTownFile("").has_value());
	CHECK_FALSE(GetGeoMapTownFile("/tmp/heightmap/other.png").has_value());
	CHECK_FALSE(GetGeoMapTownFile("/tmp/heightmap/geo_does_not_exist.png").has_value());
}
