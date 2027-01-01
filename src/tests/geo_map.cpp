/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file geo_map.cpp Tests for making maps of real places. */

#include "../stdafx.h"

#include "../3rdparty/catch2/catch.hpp"

#include "../geo_map.h"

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

TEST_CASE("GeoMap - town data of other heightmaps")
{
	CHECK_FALSE(GetGeoMapTownFile("").has_value());
	CHECK_FALSE(GetGeoMapTownFile("/tmp/heightmap/other.png").has_value());
	CHECK_FALSE(GetGeoMapTownFile("/tmp/heightmap/geo_does_not_exist.png").has_value());
}
