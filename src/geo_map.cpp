/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file geo_map.cpp Making a map of a real place from elevation tiles and lists of towns. */

#include "stdafx.h"
#include "geo_map.h"
#include "core/math_func.hpp"
#include "debug.h"
#include "map_func.h"
#include "fileio_func.h"
#include "network/core/http.h"
#include "network/network.h"
#include "string_func.h"
#include "town_type.h"
#include "3rdparty/nlohmann/json.hpp"

#include <cmath>
#include <map>
#include <numbers>
#include <optional>
#include <ranges>
#include <set>
#include <unordered_set>

#ifdef WITH_PNG
#include <png.h>
#endif /* WITH_PNG */

#include "safeguards.h"

static constexpr double EARTH_CIRCUMFERENCE_KM = 40075.017; ///< Length of the equator.
static constexpr uint GEO_LOWLAND_ZOOM = 10; ///< Zoom level of the pixels in the list of land below the sea level.
static constexpr uint GEO_MAX_MAP_TILES = 300; ///< Maximum number of elevation tiles to download for a map.
static constexpr uint GEO_MAX_REQUESTS = 8; ///< Maximum number of simultaneous downloads.
static constexpr double GEO_FINE_METRES_PER_TILE = 60; ///< Scale from which the wards of large cities are separate towns.
static const std::string_view GEO_TILE_URL = "https://s3.amazonaws.com/elevation-tiles-prod/terrarium/"; ///< Where to get the elevation from.
static const std::string GEO_WATER_EXTENSION = ".water"; ///< Extension of the lakes and rivers of a heightmap.
static const std::string GEO_LAND_EXTENSION = ".land"; ///< Extension of the land use of a heightmap.
static const std::string GEO_FEATURES_EXTENSION = ".features"; ///< Extension of the roads, railways and industries of a heightmap.
static const std::string_view GEO_MAP_PREFIX = "geo_"; ///< Start of the name of the heightmaps made here.

/**
 * Get the position of a place.
 * @param latitude Latitude in degrees.
 * @param longitude Longitude in degrees.
 * @return The position.
 */
GeoPoint GeoProject(double latitude, double longitude)
{
	double lat = Clamp(latitude, -85.0, 85.0) * std::numbers::pi / 180;
	return {(longitude + 180) / 360, (1 - std::asinh(std::tan(lat)) / std::numbers::pi) / 2};
}

/** Get the latitude in degrees of a position. @param y Position from north to south. @return The latitude. */
double GeoLatitude(double y)
{
	return std::atan(std::sinh(std::numbers::pi * (1 - 2 * y))) * 180 / std::numbers::pi;
}

/** Get the longitude in degrees of a position. @param x Position from west to east. @return The longitude. */
double GeoLongitude(double x)
{
	return x * 360 - 180;
}

/** Get the width in the projection of a distance. @param km The distance. @param y Position from north to south. @return The width. */
double GeoWidthOfKm(double km, double y)
{
	return km / (EARTH_CIRCUMFERENCE_KM * std::cos(GeoLatitude(y) * std::numbers::pi / 180));
}

/* Elevation tiles. */

/** A tile, or the attempt to get it. */
struct GeoTileEntry {
	GeoTileState state = GeoTileState::Missing; ///< State of the tile.
	std::unique_ptr<GeoTile> tile; ///< The elevations, when available.
	uint64_t last_use = 0; ///< When the tile was last used.
};

static std::map<GeoTileID, GeoTileEntry> _geo_tiles; ///< The tiles in memory.
static uint64_t _geo_tile_use = 0; ///< Counter for GeoTileEntry::last_use.
static uint64_t _geo_tile_generation = 0; ///< Changes whenever a tile arrived or failed.
static uint _geo_requests = 0; ///< Number of downloads in progress.
static uint _geo_request_batch = 0; ///< Downloads of an earlier batch are cancelled.

/**
 * Decode an elevation tile.
 * @param png The content of the PNG file.
 * @return The tile, or \c nullptr when it is not valid.
 */
std::unique_ptr<GeoTile> DecodeGeoTile([[maybe_unused]] std::span<const uint8_t> png)
{
#ifdef WITH_PNG
	png_image image{};
	image.version = PNG_IMAGE_VERSION;
	if (png_image_begin_read_from_memory(&image, png.data(), png.size()) == 0) return nullptr;
	if (image.width != GEO_TILE_SIZE || image.height != GEO_TILE_SIZE) {
		png_image_free(&image);
		return nullptr;
	}
	image.format = PNG_FORMAT_RGB;
	std::vector<uint8_t> rgb(PNG_IMAGE_SIZE(image));
	if (png_image_finish_read(&image, nullptr, rgb.data(), 0, nullptr) == 0) {
		png_image_free(&image);
		return nullptr;
	}

	auto tile = std::make_unique<GeoTile>();
	for (size_t i = 0; i < tile->elevation.size(); i++) {
		/* The elevation is (red * 256 + green + blue / 256) - 32768 metres. Rounding away from zero keeps land and sea apart. */
		int value = (rgb[i * 3] << 16 | rgb[i * 3 + 1] << 8 | rgb[i * 3 + 2]) - (32768 << 8);
		static constexpr int DIVISOR = 256 / GeoTile::UNITS_PER_METRE;
		int units = value >= 0 ? (value + DIVISOR - 1) / DIVISOR : -((-value + DIVISOR - 1) / DIVISOR);
		tile->elevation[i] = static_cast<int16_t>(Clamp<int>(units, INT16_MIN, INT16_MAX));
	}
	return tile;
#else
	return nullptr;
#endif /* WITH_PNG */
}

/**
 * Remove errors of the elevation data: single pixels that are kilometres higher or lower than everything around them.
 * These exist for example at the coast of Toyama and Nagasaki, and would determine the highest place of the map.
 * @param tile The tile to change.
 * @param pixel_size Width of a pixel in metres.
 */
void RemoveGeoTileSpikes(GeoTile &tile, double pixel_size)
{
	static constexpr int SIZE = GEO_TILE_SIZE;
	static constexpr int RADIUS = 2; ///< Distance of the pixels to compare with.
	const int limit = static_cast<int>(std::min(100 + pixel_size * (RADIUS + 0.5), 10000.0)) * GeoTile::UNITS_PER_METRE;

	const auto original = tile.elevation;
	std::vector<int16_t> around;
	for (int y = 0; y < SIZE; y++) {
		for (int x = 0; x < SIZE; x++) {
			const int value = original[y * SIZE + x];
			/* Nearly all pixels are fine, which is quick to see. */
			auto differs = [&](int dx, int dy) { return std::abs(value - original[Clamp(y + dy, 0, SIZE - 1) * SIZE + Clamp(x + dx, 0, SIZE - 1)]) > limit; };
			if (differs(-RADIUS, 0) + differs(RADIUS, 0) + differs(0, -RADIUS) + differs(0, RADIUS) < 2) continue;

			around.clear();
			for (int ny = std::max(0, y - RADIUS); ny <= std::min(SIZE - 1, y + RADIUS); ny++) {
				for (int nx = std::max(0, x - RADIUS); nx <= std::min(SIZE - 1, x + RADIUS); nx++) around.push_back(original[ny * SIZE + nx]);
			}
			auto middle = around.begin() + around.size() / 2;
			std::ranges::nth_element(around, middle);
			if (std::abs(value - *middle) > limit) tile.elevation[y * SIZE + x] = *middle;
		}
	}
}

/**
 * Decode an elevation tile, and remove errors.
 * @param id The tile.
 * @param png The content of the PNG file.
 * @return The tile, or \c nullptr when it is not valid.
 */
static std::unique_ptr<GeoTile> LoadGeoTile(const GeoTileID &id, std::span<const uint8_t> png)
{
	auto tile = DecodeGeoTile(png);
	if (tile == nullptr) return tile;
	const double count = static_cast<double>(1U << id.zoom);
	RemoveGeoTileSpikes(*tile, 1000 / (GeoWidthOfKm(1, (id.y + 0.5) / count) * count * GEO_TILE_SIZE));
	return tile;
}

/** Get the name of the file to keep a tile in. @param id The tile. @return Full path of the file. */
static std::string GetGeoTileFilename(const GeoTileID &id)
{
	return fmt::format("{}geodata_cache" PATHSEP "{}_{}_{}.png", _personal_dir, id.zoom, id.x, id.y);
}

/** Read a whole file. @param filename Full path of the file. @return The content; empty when it could not be read. */
static std::vector<uint8_t> ReadGeoFile(const std::string &filename, Subdirectory subdir)
{
	size_t size = 0;
	auto f = FioFOpenFile(filename, "rb", subdir, &size);
	if (!f.has_value() || size == 0) return {};
	std::vector<uint8_t> data(size);
	if (fread(data.data(), 1, size, *f) != size) return {};
	return data;
}

/** Write a whole file, such that there is never a partial file. @return Whether that worked. */
static bool WriteGeoFile(const std::string &filename, std::span<const uint8_t> data)
{
	const std::string temp = filename + ".tmp";
	{
		auto f = FioFOpenFile(temp, "wb", Subdirectory::None);
		if (!f.has_value()) return false;
		if (fwrite(data.data(), 1, data.size(), *f) != data.size() || fflush(*f) != 0) {
			f.reset();
			FioRemove(temp);
			return false;
		}
	}
	if (FileExists(filename)) FioRemove(filename);
	return FioRenameFile(temp, filename);
}

/** Download of an elevation tile. */
struct GeoTileRequest : HTTPCallback {
	GeoTileID id; ///< The tile.
	uint batch; ///< The batch this download belongs to.
	std::vector<uint8_t> data; ///< What we got so far.
	bool done = false; ///< Whether the download has ended.

	GeoTileRequest(const GeoTileID &id) : id(id), batch(_geo_request_batch) { _geo_requests++; }

	/** Store the result. @param tile The tile, or \c nullptr upon failure. */
	void Finish(std::unique_ptr<GeoTile> tile)
	{
		if (this->done) return;
		this->done = true;
		_geo_requests--;
		_geo_tile_generation++;

		GeoTileEntry &entry = _geo_tiles[this->id];
		if (entry.state == GeoTileState::Ready) return;
		if (tile == nullptr) {
			entry.state = this->batch == _geo_request_batch ? GeoTileState::Failed : GeoTileState::Missing;
			return;
		}
		entry.state = GeoTileState::Ready;
		entry.tile = std::move(tile);
		entry.last_use = ++_geo_tile_use;
	}

	void OnFailure() override
	{
		Debug(net, 1, "Could not download elevation tile {}/{}/{}", this->id.zoom, this->id.x, this->id.y);
		this->Finish(nullptr);
	}

	void OnReceiveData(UniqueBuffer<char> buffer) override
	{
		if (buffer.size() != 0) {
			this->data.insert(this->data.end(), buffer.get(), buffer.get() + buffer.size());
			return;
		}

		auto tile = LoadGeoTile(this->id, this->data);
		if (tile != nullptr) {
			FioCreateDirectory(_personal_dir + "geodata_cache");
			WriteGeoFile(GetGeoTileFilename(this->id), this->data);
		}
		this->Finish(std::move(tile));
	}

	bool IsCancelled() const override { return this->batch != _geo_request_batch; }
};

/** Get a tile, when it is in memory. @param id The tile. @return The tile or \c nullptr. */
const GeoTile *GetGeoTile(const GeoTileID &id)
{
	auto it = _geo_tiles.find(id);
	if (it == _geo_tiles.end() || it->second.state != GeoTileState::Ready) return nullptr;
	it->second.last_use = ++_geo_tile_use;
	return it->second.tile.get();
}

/**
 * Ask for a tile. It may be necessary to ask again later, as the number of simultaneous downloads is limited.
 * @param id The tile.
 * @param retry Whether to try again when the download failed before.
 * @return State of the tile.
 */
GeoTileState RequestGeoTile(const GeoTileID &id, bool retry)
{
	GeoTileEntry &entry = _geo_tiles[id];
	if (entry.state == GeoTileState::Failed && retry) entry.state = GeoTileState::Missing;
	if (entry.state != GeoTileState::Missing) return entry.state;

	const std::string filename = GetGeoTileFilename(id);
	if (FileExists(filename)) {
		entry.tile = LoadGeoTile(id, ReadGeoFile(filename, Subdirectory::None));
		if (entry.tile != nullptr) {
			entry.state = GeoTileState::Ready;
			entry.last_use = ++_geo_tile_use;
			_geo_tile_generation++;
			return entry.state;
		}
	}

	if (!_network_available) {
		entry.state = GeoTileState::Failed;
		_geo_tile_generation++;
		return entry.state;
	}

	if (_geo_requests >= GEO_MAX_REQUESTS) return entry.state;
	entry.state = GeoTileState::Loading;
	NetworkHTTPSocketHandler::Connect(fmt::format("{}{}/{}/{}.png", GEO_TILE_URL, id.zoom, id.x, id.y), std::make_shared<GeoTileRequest>(id));
	return entry.state;
}

/** Stop all downloads, and forget which ones failed, so they can be tried again. */
void CancelGeoTileRequests()
{
	_geo_request_batch++;
	for (auto &[id, entry] : _geo_tiles) {
		if (entry.state == GeoTileState::Failed) entry.state = GeoTileState::Missing;
	}
}

/** Forget the tiles that were not used for the longest time. @param keep Number of tiles to keep. */
void TrimGeoTiles(size_t keep)
{
	while (_geo_tiles.size() > keep) {
		auto oldest = _geo_tiles.end();
		for (auto it = _geo_tiles.begin(); it != _geo_tiles.end(); ++it) {
			if (it->second.state == GeoTileState::Loading) continue;
			if (oldest == _geo_tiles.end() || it->second.last_use < oldest->second.last_use) oldest = it;
		}
		if (oldest == _geo_tiles.end()) break;
		_geo_tiles.erase(oldest);
	}
}

/** Get a number that changes whenever the state of a tile changed. @return The number. */
uint64_t GetGeoTileGeneration()
{
	return _geo_tile_generation;
}

/* Lists that come with the game. */

/**
 * Call a function for every line of a tab separated file.
 * @param filename Name of the file in the geodata directory.
 * @param columns Number of columns.
 * @param func Function to call with the columns.
 */
template <typename F>
static void ReadGeoTable(const std::string &filename, size_t columns, F func)
{
	std::vector<uint8_t> data = ReadGeoFile(filename, Subdirectory::Geodata);
	if (data.empty()) Debug(misc, 0, "Could not read {}", filename);

	std::string_view text(reinterpret_cast<const char *>(data.data()), data.size());
	std::vector<std::string_view> fields;
	while (!text.empty()) {
		std::string_view line = text.substr(0, text.find('\n'));
		text.remove_prefix(std::min(text.size(), line.size() + 1));
		if (line.ends_with('\r')) line.remove_suffix(1);
		if (line.empty() || line[0] == '#') continue;

		fields.clear();
		for (;;) {
			size_t pos = line.find('\t');
			fields.push_back(line.substr(0, pos));
			if (pos == std::string_view::npos) break;
			line.remove_prefix(pos + 1);
		}
		if (fields.size() == columns) func(fields);
	}
}

/** Parse a decimal number, independent of the locale. @param text The text. @return The number, 0 when it is not valid. */
static double ParseGeoNumber(std::string_view text)
{
	bool negative = text.starts_with('-');
	if (negative) text.remove_prefix(1);
	double value = 0;
	double scale = 0;
	for (char c : text) {
		if (c == '.' && scale == 0) {
			scale = 1;
		} else if (c >= '0' && c <= '9') {
			value = value * 10 + (c - '0');
			scale *= 10;
		} else {
			return 0;
		}
	}
	if (scale > 1) value /= scale;
	return negative ? -value : value;
}

/** Get the places to jump to. @return The places, in the order to show them. */
const std::vector<GeoPlace> &GetGeoPlaces()
{
	static const std::vector<GeoPlace> places = []() {
		std::vector<GeoPlace> result;
		ReadGeoTable("places.tsv", 5, [&](std::span<const std::string_view> f) {
			result.push_back({static_cast<uint8_t>(ParseGeoNumber(f[0])), std::string{f[1]}, GeoProject(ParseGeoNumber(f[2]), ParseGeoNumber(f[3])), ParseGeoNumber(f[4])});
		});
		return result;
	}();
	return places;
}

/** Get all known towns. @return The towns, the largest first. */
const std::vector<GeoTown> &GetGeoTowns()
{
	static const std::vector<GeoTown> towns = []() {
		std::vector<GeoTown> result;
		ReadGeoTable("japan_towns.tsv", 6, [&](std::span<const std::string_view> f) {
			result.push_back({static_cast<GeoTown::Level>(Clamp<int>(static_cast<int>(ParseGeoNumber(f[0])), 0, 2)), std::string{f[1]}, std::string{f[2]},
				GeoProject(ParseGeoNumber(f[3]), ParseGeoNumber(f[4])), static_cast<uint>(ParseGeoNumber(f[5]))});
		});
		ReadGeoTable("world_towns.tsv", 4, [&](std::span<const std::string_view> f) {
			result.push_back({GeoTown::Level::Always, std::string{f[0]}, {}, GeoProject(ParseGeoNumber(f[1]), ParseGeoNumber(f[2])), static_cast<uint>(ParseGeoNumber(f[3]))});
		});
		std::ranges::stable_sort(result, std::greater{}, &GeoTown::population);
		return result;
	}();
	return towns;
}

/**
 * Read a list of lakes or rivers. See utils/geodata/make_water.py for the format.
 * @param filename Name of the file in the geodata directory.
 * @return The lakes or rivers, the most important first.
 */
static std::vector<GeoWater> ReadGeoWater(const std::string &filename)
{
	static constexpr double UNITS = 1 << 21; ///< Size of the projection in the file.

	std::vector<GeoWater> result;
	const std::vector<uint8_t> data = ReadGeoFile(filename, Subdirectory::Geodata);
	if (data.empty()) Debug(misc, 0, "Could not read {}", filename);

	size_t pos = 0;
	auto read = [&]() {
		uint32_t value = 0;
		for (uint shift = 0; pos < data.size() && shift < 32; shift += 7) {
			const uint8_t byte = data[pos++];
			value |= static_cast<uint32_t>(byte & 0x7F) << shift;
			if (byte < 0x80) break;
		}
		return value;
	};
	auto read_signed = [&]() {
		const uint32_t value = read();
		return (value & 1) != 0 ? -static_cast<int32_t>(value >> 1) - 1 : static_cast<int32_t>(value >> 1);
	};
	while (pos < data.size()) {
		GeoWater &water = result.emplace_back();
		water.importance = read();
		const uint count = read();
		int32_t x = 0;
		int32_t y = 0;
		water.min = {1, 1};
		for (uint i = 0; i < count && pos < data.size(); i++) {
			x += read_signed();
			y += read_signed();
			const GeoPoint &point = water.points.emplace_back(GeoPoint{x / UNITS, y / UNITS});
			water.min = {std::min(water.min.x, point.x), std::min(water.min.y, point.y)};
			water.max = {std::max(water.max.x, point.x), std::max(water.max.y, point.y)};
		}
	}
	return result;
}

/** Get all known lakes. @return The lakes, the largest first. */
const std::vector<GeoWater> &GetGeoLakes()
{
	static const std::vector<GeoWater> lakes = ReadGeoWater("lakes.dat");
	return lakes;
}

/** Get all known rivers. @return The rivers, the longest first. */
const std::vector<GeoWater> &GetGeoRivers()
{
	static const std::vector<GeoWater> rivers = ReadGeoWater("rivers.dat");
	return rivers;
}

/** Get all known roads. @return The roads, the most important first; the importance is 1 for motorways, 2 for national roads and 3 for others. */
const std::vector<GeoWater> &GetGeoRoads()
{
	static const std::vector<GeoWater> roads = ReadGeoWater("roads.dat");
	return roads;
}

/** Get all known railways. @return The railways, the most important first; the importance is 1 for main lines and 2 for others. */
const std::vector<GeoWater> &GetGeoRailways()
{
	static const std::vector<GeoWater> railways = ReadGeoWater("railways.dat");
	return railways;
}

/** Get all known industries. @return The industries, the largest of each kind first. */
const std::vector<GeoIndustry> &GetGeoIndustries()
{
	static const std::vector<GeoIndustry> industries = []() {
		std::vector<GeoIndustry> result;
		ReadGeoTable("industries.tsv", 3, [&](std::span<const std::string_view> f) {
			const uint kind = static_cast<uint>(ParseGeoNumber(f[0]));
			if (kind >= to_underlying(GeoIndustryKind::End)) return;
			result.push_back({static_cast<GeoIndustryKind>(kind), GeoProject(ParseGeoNumber(f[1]), ParseGeoNumber(f[2]))});
		});
		return result;
	}();
	return industries;
}

/** The land use that comes with the game. See utils/geodata/make_landuse.py for the format. */
class GeoLandUseData {
	static constexpr uint BLOCK_SIZE = 256; ///< Number of pixels in both directions of a block.
	static constexpr size_t HEADER_SIZE = 9; ///< Number of bytes before the image of a block.
	static constexpr size_t MAX_DECODED = 256; ///< Number of decoded blocks to keep.

	std::vector<uint8_t> data; ///< The file.
	std::map<GeoTileID, std::span<const uint8_t>> blocks; ///< The image of each block.
	std::map<GeoTileID, std::vector<uint8_t>> decoded; ///< The pixels of the blocks that were used last.

	/** Decode a block. @param png The image. @return The pixels; empty when the image is not valid. */
	static std::vector<uint8_t> Decode([[maybe_unused]] std::span<const uint8_t> png)
	{
#ifdef WITH_PNG
		png_image image{};
		image.version = PNG_IMAGE_VERSION;
		if (png_image_begin_read_from_memory(&image, png.data(), png.size()) == 0) return {};
		std::vector<uint8_t> pixels(BLOCK_SIZE * BLOCK_SIZE);
		image.format = PNG_FORMAT_GRAY;
		if (image.width != BLOCK_SIZE || image.height != BLOCK_SIZE || png_image_finish_read(&image, nullptr, pixels.data(), 0, nullptr) == 0) {
			png_image_free(&image);
			return {};
		}
		/* The image has 2 bits for each pixel. */
		for (uint8_t &pixel : pixels) pixel /= 85;
		return pixels;
#else
		return {};
#endif /* WITH_PNG */
	}

public:
	static constexpr std::array<uint8_t, 2> ZOOMS = {18, 15}; ///< log2 of the number of pixels around the earth: Japan, and the world.

	GeoLandUseData() : data(ReadGeoFile("landuse.dat", Subdirectory::Geodata))
	{
		if (this->data.empty()) Debug(misc, 0, "Could not read landuse.dat");
		auto read = [&](size_t pos, uint bytes) {
			uint32_t value = 0;
			for (uint i = 0; i < bytes; i++) value |= static_cast<uint32_t>(this->data[pos + i]) << (8 * i);
			return value;
		};
		for (size_t pos = 0; pos + HEADER_SIZE <= this->data.size();) {
			const size_t length = read(pos + 5, 4);
			if (length > this->data.size() - pos - HEADER_SIZE) break;
			this->blocks[{this->data[pos], read(pos + 1, 2), read(pos + 3, 2)}] = std::span(this->data).subspan(pos + HEADER_SIZE, length);
			pos += HEADER_SIZE + length;
		}
	}

	/**
	 * Get the use of a pixel.
	 * @param pos Position of the pixel.
	 * @param zoom One of #ZOOMS.
	 * @return The use, or \c std::nullopt when it is not known.
	 */
	std::optional<GeoLandUse> Get(const GeoPoint &pos, uint8_t zoom)
	{
		if (pos.x < 0 || pos.y < 0 || pos.x >= 1 || pos.y >= 1) return std::nullopt;
		const uint32_t x = static_cast<uint32_t>(pos.x * (1U << zoom));
		const uint32_t y = static_cast<uint32_t>(pos.y * (1U << zoom));
		const GeoTileID id{zoom, x / BLOCK_SIZE, y / BLOCK_SIZE};
		auto it = this->decoded.find(id);
		if (it == this->decoded.end()) {
			auto block = this->blocks.find(id);
			if (block == this->blocks.end()) return std::nullopt;
			if (this->decoded.size() >= MAX_DECODED) this->decoded.clear();
			it = this->decoded.emplace(id, Decode(block->second)).first;
		}
		if (it->second.empty()) return std::nullopt;
		return static_cast<GeoLandUse>(it->second[y % BLOCK_SIZE * BLOCK_SIZE + x % BLOCK_SIZE]);
	}
};

/**
 * Get how the land is used in most of a square.
 * @param pos The north west corner of the square.
 * @param size The width of the square.
 * @return The use.
 */
GeoLandUse GetGeoLandUse(const GeoPoint &pos, double size)
{
	static constexpr uint MAX_SAMPLES = 5; ///< Most samples in both directions.
	static GeoLandUseData data;

	const GeoPoint middle{pos.x + size / 2, pos.y + size / 2};
	for (uint8_t zoom : GeoLandUseData::ZOOMS) {
		if (!data.Get(middle, zoom).has_value()) continue;
		const uint samples = Clamp<uint>(static_cast<uint>(std::ceil(size * (1U << zoom))), 1, MAX_SAMPLES);
		std::array<uint, to_underlying(GeoLandUse::End)> counts{};
		for (uint i = 0; i < samples * samples; i++) {
			auto use = data.Get({pos.x + size * (i % samples + 0.5) / samples, pos.y + size * (i / samples + 0.5) / samples}, zoom);
			if (use.has_value()) counts[to_underlying(*use)]++;
		}
		return static_cast<GeoLandUse>(std::ranges::max_element(counts) - counts.begin());
	}
	return GeoLandUse::Other;
}

/** A row of adjacent pixels that are land, though the elevation is not above the sea. */
struct GeoLowlandRun {
	uint32_t y; ///< Row of the pixels.
	uint32_t x; ///< First pixel.
	uint32_t length; ///< Number of pixels.
};

/** Get the land below the sea level. @return The pixels, sorted by position. */
static const std::vector<GeoLowlandRun> &GetGeoLowland()
{
	static const std::vector<GeoLowlandRun> lowland = []() {
		std::vector<GeoLowlandRun> result;
		std::vector<uint8_t> data = ReadGeoFile("japan_lowland.dat", Subdirectory::Geodata);
		auto read = [&](size_t pos, uint bytes) {
			uint32_t value = 0;
			for (uint i = 0; i < bytes; i++) value |= static_cast<uint32_t>(data[pos + i]) << (8 * i);
			return value;
		};
		for (size_t pos = 0; pos + 10 <= data.size(); pos += 10) {
			result.push_back({read(pos, 4), read(pos + 4, 4), read(pos + 8, 2)});
		}
		return result;
	}();
	return lowland;
}

/** Check whether a position is land below the sea level. @param pos The position. @return True iff it is. */
static bool IsGeoLowland(const GeoPoint &pos)
{
	static constexpr double SIZE = GEO_TILE_SIZE << GEO_LOWLAND_ZOOM;
	const uint32_t x = static_cast<uint32_t>(pos.x * SIZE);
	const uint32_t y = static_cast<uint32_t>(pos.y * SIZE);
	const auto &lowland = GetGeoLowland();
	auto it = std::ranges::upper_bound(lowland, std::pair{y, x}, {}, [](const GeoLowlandRun &run) { return std::pair{run.y, run.x}; });
	if (it == lowland.begin()) return false;
	--it;
	return it->y == y && x - it->x < it->length;
}

/* Making the map. */

/** Get the zoom level of the elevation tiles to use. @return The zoom level. */
uint GeoMapSettings::GetZoom() const
{
	const double width = this->GetWidth();
	uint zoom = 0;
	while (zoom < GEO_MAX_ZOOM && width * (GEO_TILE_SIZE << zoom) < this->cols) zoom++;
	while (zoom > 0 && (width * (1 << zoom) + 1) * (this->GetHeight() * (1 << zoom) + 1) > GEO_MAX_MAP_TILES) zoom--;
	return zoom;
}

/** Get the elevation tiles that are needed to make the map. @return The tiles. */
std::vector<GeoTileID> GeoMapSettings::GetTiles() const
{
	const uint zoom = this->GetZoom();
	const int count = 1 << zoom;
	auto index = [&](double pos) { return ::Clamp<int>(static_cast<int>(std::floor(pos * count)), 0, count - 1); };
	/* Interpolation needs half a pixel around the area. */
	const double margin = 1.0 / (static_cast<double>(GEO_TILE_SIZE) * count);
	const double width = this->GetWidth() / 2 + margin;
	const double height = this->GetHeight() / 2 + margin;

	std::vector<GeoTileID> tiles;
	for (int y = index(this->centre.y - height); y <= index(this->centre.y + height); y++) {
		for (int x = index(this->centre.x - width); x <= index(this->centre.x + width); x++) {
			tiles.push_back({static_cast<uint8_t>(zoom), static_cast<uint32_t>(x), static_cast<uint32_t>(y)});
		}
	}
	return tiles;
}

/** Make sure that the area is on the earth, and that the scale is usable. */
void GeoMapSettings::Clamp()
{
	static constexpr double MAX_SIZE = 0.9; ///< Largest part of the projection to use.
	this->centre.y = ::Clamp(this->centre.y, 0.08, 0.92);
	const double per_km = GeoWidthOfKm(1, this->centre.y);
	const double largest = MAX_SIZE / per_km * std::min(1.0, static_cast<double>(this->cols) / this->rows);
	this->width_km = ::Clamp(this->width_km, this->cols * 0.02, largest);
	const double width = this->GetWidth() / 2;
	const double height = this->GetHeight() / 2;
	this->centre.x = ::Clamp(this->centre.x, width, 1 - width);
	this->centre.y = ::Clamp(this->centre.y, height, 1 - height);
}

/**
 * Turn small puddles, that are caused by inaccuracies of the elevation, into land.
 * @param levels The height levels.
 * @param rows Number of rows.
 * @param cols Number of columns.
 * @param max_size Largest number of map tiles of a puddle. Water at the edge of the map is never a puddle.
 */
void FillGeoMapPuddles(std::span<uint8_t> levels, uint rows, uint cols, uint max_size)
{
	std::vector<bool> seen(levels.size());
	std::vector<size_t> area;
	for (size_t start = 0; start < levels.size(); start++) {
		if (levels[start] != 0 || seen[start]) continue;

		area.assign(1, start);
		seen[start] = true;
		bool edge = false;
		for (size_t i = 0; i < area.size(); i++) {
			const size_t pos = area[i];
			const uint row = static_cast<uint>(pos / cols);
			const uint col = static_cast<uint>(pos % cols);
			if (row == 0 || col == 0 || row == rows - 1 || col == cols - 1) edge = true;
			auto visit = [&](bool valid, size_t next) {
				if (!valid || levels[next] != 0 || seen[next]) return;
				seen[next] = true;
				area.push_back(next);
			};
			visit(row > 0, pos - cols);
			visit(row < rows - 1, pos + cols);
			visit(col > 0, pos - 1);
			visit(col < cols - 1, pos + 1);
		}
		if (edge || area.size() > max_size) continue;
		for (size_t pos : area) levels[pos] = 1;
	}
}

/**
 * Lower the land where it is too steep: adjacent heights differ by at most 1, like FixSlopes() does in the game.
 * @param levels The height levels.
 * @param rows Number of rows.
 * @param cols Number of columns.
 */
void LimitGeoMapSlopes(std::span<uint8_t> levels, uint rows, uint cols)
{
	auto limit = [&](size_t pos, size_t other) { levels[pos] = std::min<uint>(levels[pos], levels[other] + 1); };
	for (size_t pos = 0; pos < levels.size(); pos++) {
		if (pos >= cols) limit(pos, pos - cols);
		if (pos % cols != 0) limit(pos, pos - 1);
	}
	for (size_t pos = levels.size(); pos-- > 0;) {
		if (pos + cols < static_cast<size_t>(rows) * cols) limit(pos, pos + cols);
		if (pos % cols != cols - 1) limit(pos, pos + 1);
	}
}

/**
 * Check whether a river can be on a map tile: it has to be flat, or to go down in the direction of one of its edges.
 * @param levels The height levels of the northern corners of the map tiles.
 * @param cols Number of columns.
 * @param row Row of the map tile; not the last one.
 * @param col Column of the map tile; not the last one.
 * @return True iff a river is possible.
 */
bool IsGeoRiverSlope(std::span<const uint8_t> levels, uint cols, uint row, uint col)
{
	const size_t pos = static_cast<size_t>(row) * cols + col;
	const int a = levels[pos];
	const int b = levels[pos + 1];
	const int c = levels[pos + cols];
	const int d = levels[pos + cols + 1];
	return (a == b && c == d && std::abs(a - c) <= 1) || (a == c && b == d && std::abs(a - b) <= 1);
}

/** A map tile. */
struct GeoCell {
	int row; ///< Row of the map tile.
	int col; ///< Column of the map tile.

	auto operator<=>(const GeoCell &) const = default;
	GeoCell operator+(const GeoCell &o) const { return {this->row + o.row, this->col + o.col}; }
	GeoCell operator-(const GeoCell &o) const { return {this->row - o.row, this->col - o.col}; }
};

/** Get the position of a point on the map, in map tiles. The corner of a map tile is in the middle of the pixel of the heightmap. @param settings The map. @param point The point. @return The position. */
static GeoPoint GetGeoMapPosition(const GeoMapSettings &settings, const GeoPoint &point)
{
	return {((point.x - settings.centre.x) / settings.GetWidth() + 0.5) * settings.cols - 0.5,
			((point.y - settings.centre.y) / settings.GetHeight() + 0.5) * settings.rows - 0.5};
}

/** Check whether any part of something may be on the map. @param settings The map. @param item The lake, river, road or railway. @return True iff it may. */
static bool IsNearGeoMap(const GeoMapSettings &settings, const GeoWater &item)
{
	const GeoPoint min = GetGeoMapPosition(settings, item.min);
	const GeoPoint max = GetGeoMapPosition(settings, item.max);
	return max.x >= 0 && max.y >= 0 && min.x < settings.cols && min.y < settings.rows;
}

/** Check whether a map tile is inside the map, as the tiles at the edges do not have all corners. @param settings The map. @param cell The map tile. @return True iff it is. */
static bool IsInsideGeoMap(const GeoMapSettings &settings, const GeoCell &cell)
{
	return cell.row >= 1 && cell.col >= 1 && cell.row < static_cast<int>(settings.rows) - 2 && cell.col < static_cast<int>(settings.cols) - 2;
}

/**
 * Get the map tiles of a river, road or railway. Each one is adjacent to the next one, and no map tile is used twice.
 * @param settings The map.
 * @param river The river.
 * @return The parts of the river that are inside the map, from the source to the mouth.
 */
static std::vector<std::vector<GeoCell>> GetGeoLineCells(const GeoMapSettings &settings, const GeoWater &river)
{
	std::vector<std::vector<GeoCell>> parts(1);
	std::map<GeoCell, size_t> seen;
	auto add = [&](const GeoCell &cell) {
		if (!IsInsideGeoMap(settings, cell)) {
			if (!parts.back().empty()) parts.emplace_back();
			seen.clear();
			return;
		}
		auto [it, inserted] = seen.try_emplace(cell, parts.back().size());
		if (inserted) {
			parts.back().push_back(cell);
			return;
		}
		/* Cut off the loop. */
		while (parts.back().size() > it->second + 1) {
			seen.erase(parts.back().back());
			parts.back().pop_back();
		}
	};

	auto get_cell = [](const GeoPoint &p) { return GeoCell{static_cast<int>(std::floor(p.y)), static_cast<int>(std::floor(p.x))}; };
	GeoPoint from = GetGeoMapPosition(settings, river.points.front());
	add(get_cell(from));
	for (size_t i = 1; i < river.points.size(); i++) {
		const GeoPoint to = GetGeoMapPosition(settings, river.points[i]);
		if (std::max(from.x, to.x) < 0 || std::max(from.y, to.y) < 0 || std::min(from.x, to.x) > static_cast<int>(settings.cols) || std::min(from.y, to.y) > static_cast<int>(settings.rows)) {
			add({-1, -1});
			from = to;
			continue;
		}
		GeoCell cell = get_cell(from);
		const GeoCell end = get_cell(to);
		add(cell);
		/* Go to whichever side of the map tile comes first. */
		const int step_col = to.x > from.x ? 1 : -1;
		const int step_row = to.y > from.y ? 1 : -1;
		while (cell != end) {
			const double x = cell.col == end.col ? 2 : (cell.col + (step_col > 0 ? 1 : 0) - from.x) / (to.x - from.x);
			const double y = cell.row == end.row ? 2 : (cell.row + (step_row > 0 ? 1 : 0) - from.y) / (to.y - from.y);
			if (x < y) {
				cell.col += step_col;
			} else {
				cell.row += step_row;
			}
			add(cell);
		}
		from = to;
	}
	return parts;
}

/** Puts lakes and rivers on a map, and changes the height such that they are possible. */
class GeoWaterBuilder {
	using Cell = GeoCell;

	static constexpr Cell SIDES[] = {{-1, 0}, {0, 1}, {1, 0}, {0, -1}}; ///< The adjacent map tiles.

	const GeoMapSettings &settings; ///< The map.
	const int rows; ///< Number of rows.
	const int cols; ///< Number of columns.
	std::vector<uint8_t> low; ///< Lowest height levels that are possible with the water so far.
	std::vector<uint8_t> high; ///< Highest height levels that are possible with the water so far.
	std::vector<uint8_t> &water; ///< The result, a #GeoWaterType for each map tile.
	std::vector<size_t> queue; ///< Heights to handle, for Place().

	size_t Index(const Cell &cell) const { return static_cast<size_t>(cell.row) * this->cols + cell.col; }
	GeoWaterType GetWater(const Cell &cell) const { return static_cast<GeoWaterType>(this->water[this->Index(cell)]); }

	/** Check whether a map tile is inside the map, as the tiles at the edges do not have all corners. @param cell The map tile. @return True iff it is. */
	bool IsInside(const Cell &cell) const { return cell.row >= 1 && cell.col >= 1 && cell.row < this->rows - 2 && cell.col < this->cols - 2; }

	/** Get the corners of a map tile. @param cell The map tile. @return The positions of the heights. */
	std::array<size_t, 4> GetCorners(const Cell &cell) const
	{
		const size_t pos = this->Index(cell);
		return {pos, pos + 1, pos + this->cols, pos + this->cols + 1};
	}

	/** Get the corners between two adjacent map tiles. @param a One map tile. @param b The other one. @return The positions of the heights. */
	std::array<size_t, 2> GetEdge(const Cell &a, const Cell &b) const
	{
		const size_t pos = this->Index({std::max(a.row, b.row), std::max(a.col, b.col)});
		return {pos, pos + (a.row != b.row ? 1 : this->cols)};
	}

	/** Get the highest level a map tile can have when it is flat. @param cell The map tile. @return The height level. */
	int GetHighest(const Cell &cell) const
	{
		const auto corners = this->GetCorners(cell);
		return std::ranges::min(corners | std::views::transform([&](size_t pos) { return this->high[pos]; }));
	}

	bool IsSea(const Cell &cell) const
	{
		return std::ranges::all_of(this->GetCorners(cell), [&](size_t pos) { return this->high[pos] == 0; });
	}

	bool IsWater(const Cell &cell) const { return this->GetWater(cell) != GeoWaterType::None || this->IsSea(cell); }

	/** Check whether heights can get a level. @param corners The positions of the heights. @param level The level. @return True iff they can. */
	bool CanPlace(std::span<const size_t> corners, int level) const
	{
		return std::ranges::all_of(corners, [&](size_t pos) { return this->low[pos] <= level && level <= this->high[pos]; });
	}

	/** Set the level of heights, and limit the levels around them accordingly. @param corners The positions of the heights. @param level The level. */
	void Place(std::span<const size_t> corners, int level)
	{
		/* A height that is further away can differ more. */
		auto spread = [&](std::vector<uint8_t> &limits, auto better, int step) {
			this->queue.assign(corners.begin(), corners.end());
			for (size_t pos : corners) limits[pos] = level;
			for (size_t i = 0; i < this->queue.size(); i++) {
				const size_t pos = this->queue[i];
				const int next = limits[pos] + step;
				if (next < 0) continue;
				auto visit = [&](bool valid, size_t other) {
					if (!valid || !better(next, static_cast<int>(limits[other]))) return;
					limits[other] = next;
					this->queue.push_back(other);
				};
				visit(pos >= static_cast<size_t>(this->cols), pos - this->cols);
				visit(pos + this->cols < limits.size(), pos + this->cols);
				visit(pos % this->cols != 0, pos - 1);
				visit(pos % this->cols != static_cast<size_t>(this->cols) - 1, pos + 1);
			}
		};
		spread(this->low, std::greater{}, -1);
		spread(this->high, std::less{}, 1);
	}

	GeoPoint GetMapPosition(const GeoPoint &point) const { return GetGeoMapPosition(this->settings, point); }

	bool IsNear(const GeoWater &item) const { return IsNearGeoMap(this->settings, item); }

	/** Get the map tiles that are at least half covered by a lake. */
	std::vector<Cell> GetLakeCells(const GeoWater &lake) const
	{
		static constexpr int SAMPLES = 4; ///< Number of samples in both directions for each map tile.
		std::vector<GeoPoint> points;
		for (const GeoPoint &point : lake.points) points.push_back(this->GetMapPosition(point));
		const auto [first, last] = std::ranges::minmax(points | std::views::transform(&GeoPoint::y));

		std::vector<Cell> cells;
		std::vector<uint8_t> covered(this->cols);
		std::vector<double> crossings;
		for (int row = std::max(1, static_cast<int>(std::max(first, 0.0))); row <= last && row < this->rows - 2; row++) {
			std::ranges::fill(covered, 0);
			for (int i = 0; i < SAMPLES; i++) {
				const double y = row + (i + 0.5) / SAMPLES;
				crossings.clear();
				for (size_t j = 0; j < points.size(); j++) {
					const GeoPoint &a = points[j];
					const GeoPoint &b = points[(j + 1) % points.size()];
					if ((a.y <= y) != (b.y <= y)) crossings.push_back(a.x + (y - a.y) / (b.y - a.y) * (b.x - a.x));
				}
				std::ranges::sort(crossings);
				for (size_t j = 0; j + 1 < crossings.size(); j += 2) {
					/* Samples with the middle between the crossings. */
					const int begin = static_cast<int>(std::ceil(Clamp(crossings[j], 0.0, static_cast<double>(this->cols)) * SAMPLES - 0.5));
					const int end = static_cast<int>(std::ceil(Clamp(crossings[j + 1], 0.0, static_cast<double>(this->cols)) * SAMPLES - 0.5));
					for (int k = std::max(begin, 0); k < end && k < this->cols * SAMPLES; k++) covered[k / SAMPLES]++;
				}
			}
			for (int col = 1; col < this->cols - 2; col++) {
				if (covered[col] * 2 >= SAMPLES * SAMPLES) cells.push_back({row, col});
			}
		}

		/* A narrow lake may fall apart. Leave out the crumbs, where there is often a river anyway. */
		static constexpr size_t MIN_SIZE = 4; ///< Least number of adjacent map tiles.
		std::set<Cell> left(cells.begin(), cells.end());
		cells.clear();
		while (!left.empty()) {
			const size_t begin = cells.size();
			cells.push_back(*left.begin());
			left.erase(left.begin());
			for (size_t i = begin; i < cells.size(); i++) {
				for (const Cell &side : SIDES) {
					if (const Cell next = cells[i] + side; left.erase(next) != 0) cells.push_back(next);
				}
			}
			if (cells.size() - begin < MIN_SIZE) cells.resize(begin);
		}
		return cells;
	}

	/** Check whether both corners between two adjacent map tiles are at the same height. @param a One map tile. @param b The other one. @return True iff they are. */
	bool IsLevelEdge(const Cell &a, const Cell &b) const
	{
		const auto edge = this->GetEdge(a, b);
		return this->high[edge[0]] == this->high[edge[1]];
	}

	/**
	 * Check whether water can flow from a map tile into water next to it, which needs the same height at both corners between them.
	 * @param cell The map tile.
	 * @param other The map tile with water.
	 * @return True iff that is possible.
	 */
	bool CanFlowInto(const Cell &cell, const Cell &other) const
	{
		return this->IsWater(other) && this->IsLevelEdge(cell, other) && this->CanPlace(this->GetCorners(cell), this->high[this->GetEdge(cell, other)[0]]);
	}

	/**
	 * Extend a river to the closest water it can flow into.
	 * @param cells The river, without water at its end.
	 * @return True iff there is such water.
	 */
	bool ConnectRiver(std::vector<Cell> &cells) const
	{
		static constexpr int MAX_DISTANCE = 8; ///< Distance to search.
		std::vector<std::pair<Cell, size_t>> todo{{cells.back(), 0}}; // With the index of the previous one.
		std::set<Cell> seen(cells.begin(), cells.end());
		for (size_t i = 0; i < todo.size(); i++) {
			const Cell cell = todo[i].first;
			for (const Cell &side : SIDES) {
				const Cell next = cell + side;
				if (!this->IsInside(next)) continue;
				if (this->CanFlowInto(cell, next)) {
					std::vector<Cell> path{next};
					for (size_t k = i; k != 0; k = todo[k].second) path.push_back(todo[k].first);
					cells.insert(cells.end(), path.rbegin(), path.rend());
					return true;
				}
				const Cell offset = next - cells.back();
				if (std::abs(offset.row) + std::abs(offset.col) > MAX_DISTANCE || this->IsWater(next) || !seen.insert(next).second) continue;
				/* There has to be a height that is possible for the whole map tile. */
				const auto corners = this->GetCorners(next);
				if (std::ranges::max(corners | std::views::transform([&](size_t pos) { return this->low[pos]; })) > this->GetHighest(next)) continue;
				todo.emplace_back(next, i);
			}
		}
		return false;
	}

	/**
	 * Put a part of a river on the map.
	 * @param cells The map tiles from the source to the mouth.
	 * @param connect Whether the river ends here, so not at the edge of the map.
	 */
	void BuildRiver(std::vector<Cell> cells, bool connect)
	{
		static constexpr size_t MIN_LENGTH = 5; ///< Shorter rivers look like ponds.
		static constexpr size_t MIN_LENGTH_ALONE = 20; ///< The same for rivers that do not reach any water.

		/* The river ends at the first river or sea. Lakes have an outflow. */
		auto ends = [&](const Cell &cell) { return this->GetWater(cell) == GeoWaterType::River || this->IsSea(cell); };
		cells.erase(cells.begin(), std::ranges::find_if_not(cells, ends));
		if (auto it = std::ranges::find_if(cells, ends); it != cells.end()) {
			cells.erase(it + 1, cells.end());
			connect = true;
		}
		if (cells.size() < MIN_LENGTH) return;
		if (connect && !(this->IsWater(cells.back()) && this->CanFlowInto(cells[cells.size() - 2], cells.back()))) {
			while (!cells.empty() && this->IsWater(cells.back())) cells.pop_back();
			if (cells.size() < MIN_LENGTH) return;
			if (!this->ConnectRiver(cells) && cells.size() < MIN_LENGTH_ALONE) return;
		}

		/* The water never goes up. */
		std::vector<int> targets;
		for (const Cell &cell : cells) {
			const int highest = this->GetHighest(cell);
			targets.push_back(targets.empty() ? highest : std::min(highest, targets.back()));
		}

		/* Go from the mouth to the source, and up as soon as possible. */
		for (size_t i = cells.size(); i-- > 0;) {
			if (this->IsWater(cells[i])) continue;

			const bool has_exit = i + 1 < cells.size() && this->IsWater(cells[i + 1]);
			int level = targets[i];
			if (has_exit) {
				const auto exit = this->GetEdge(cells[i], cells[i + 1]);
				/* Water that flows into the side of a slope leaves a gap. */
				if (this->high[exit[0]] == this->high[exit[1]]) level = this->high[exit[0]];

				if (i > 0 && targets[i] > level && this->CanPlace(exit, level)) {
					/* A slope has to be straight. In a zigzag the order of two steps can be changed. */
					const Cell step = cells[i] - cells[i + 1];
					if (cells[i - 1] - cells[i] != step && i > 1 && cells[i - 2] - cells[i - 1] == step) {
						const Cell other = cells[i] + step;
						if (this->IsInside(other) && !this->IsWater(other) && !this->IsWater(cells[i - 1])) cells[i - 1] = other;
					}
					if (cells[i - 1] - cells[i] == step) {
						const auto entry = this->GetEdge(cells[i], cells[i - 1]);
						if (this->CanPlace(entry, level + 1)) {
							this->Place(exit, level);
							this->Place(entry, level + 1);
							this->water[this->Index(cells[i])] = to_underlying(GeoWaterType::River);
							continue;
						}
					}
				}
			}
			const auto corners = this->GetCorners(cells[i]);
			if (!this->CanPlace(corners, level)) {
				/* Other water is in the way. The part from here to the source finds another way. */
				cells.resize(i);
				this->BuildRiver(std::move(cells), true);
				return;
			}
			this->Place(corners, level);
			/* At level 0 this is an inlet of the sea. */
			if (level > 0) this->water[this->Index(cells[i])] = to_underlying(GeoWaterType::River);
		}
	}

	/** A place where water leaves a map tile, for ConnectParts(). */
	struct Exit {
		Cell cell; ///< The map tile.
		int side; ///< Index in #SIDES of the side where the water leaves.
		int level; ///< Height level of both corners at that side.

		auto operator<=>(const Exit &) const = default;
	};

	/**
	 * Connect a part of the rivers to the closest other water.
	 * @param part The map tiles with water.
	 * @param is_target Whether a map tile is other water.
	 * @return The map tile that it is connected to now, if any.
	 */
	std::optional<Cell> ConnectPart(std::span<const Cell> part, auto is_target)
	{
		static constexpr int MAX_DISTANCE = 10; ///< Most map tiles to add.
		struct Step {
			Exit exit; ///< Where the water is.
			size_t previous; ///< Index of the step before this one.
			int distance; ///< Number of map tiles that are added.
		};
		std::vector<Step> todo;
		std::set<Exit> seen;
		auto visit = [&](const Exit &exit, size_t previous, int distance) {
			if (seen.insert(exit).second) todo.push_back({exit, previous, distance});
		};
		for (const Cell &cell : part) {
			for (int side = 0; side < 4; side++) {
				const Cell next = cell + SIDES[side];
				if (this->IsWater(next) || !this->IsLevelEdge(cell, next)) continue;
				visit({cell, side, this->high[this->GetEdge(cell, next)[0]]}, 0, 0);
			}
		}

		for (size_t i = 0; i < todo.size(); i++) {
			const Step step = todo[i];
			const Cell cell = step.exit.cell + SIDES[step.exit.side];
			if (is_target(cell)) {
				std::vector<Exit> path;
				for (size_t k = i; todo[k].distance > 0; k = todo[k].previous) path.push_back(todo[k].exit);
				for (const Exit &exit : path | std::views::reverse) {
					const Cell back = exit.cell - SIDES[exit.side];
					const auto corners = this->GetEdge(exit.cell, exit.cell + SIDES[exit.side]);
					/* The other side is there already. It is a slope when the level differs, and flat otherwise. */
					const bool flat = this->high[this->GetEdge(exit.cell, back)[0]] == exit.level || !this->IsLevelEdge(exit.cell, back);
					const auto all = this->GetCorners(exit.cell);
					const std::span<const size_t> positions = flat ? std::span<const size_t>(all) : std::span<const size_t>(corners);
					if (!this->CanPlace(positions, exit.level)) return std::nullopt;
					this->Place(positions, exit.level);
					if (exit.level > 0 || !flat) this->water[this->Index(exit.cell)] = to_underlying(GeoWaterType::River);
				}
				return cell;
			}
			if (step.distance == MAX_DISTANCE || !this->IsInside(cell) || this->IsWater(cell)) continue;
			if (this->CanPlace(this->GetCorners(cell), step.exit.level)) {
				for (int side = 0; side < 4; side++) {
					if (side != (step.exit.side + 2) % 4) visit({cell, side, step.exit.level}, i, step.distance + 1);
				}
			}
			for (int level : {step.exit.level - 1, step.exit.level + 1}) {
				if (this->CanPlace(this->GetEdge(cell, cell + SIDES[step.exit.side]), level)) visit({cell, step.exit.side, level}, i, step.distance + 1);
			}
		}
		return std::nullopt;
	}

	/** Connect rivers that do not reach the sea or the edge of the map to other water that is close. */
	void ConnectParts()
	{
		/* Find what is connected. Number 0 is no water, and 1 is the sea. */
		std::vector<uint32_t> numbers(this->water.size(), 0);
		std::vector<std::vector<Cell>> parts(2);
		std::vector<bool> ends(2, true);
		for (int row = 1; row < this->rows - 2; row++) {
			for (int col = 1; col < this->cols - 2; col++) {
				if (numbers[this->Index({row, col})] != 0 || this->GetWater({row, col}) == GeoWaterType::None) continue;
				const uint32_t number = static_cast<uint32_t>(parts.size());
				std::vector<Cell> part{{row, col}};
				numbers[this->Index(part[0])] = number;
				bool end = false;
				bool river = false;
				for (size_t i = 0; i < part.size(); i++) {
					const Cell cell = part[i];
					river |= this->GetWater(cell) == GeoWaterType::River;
					for (const Cell &side : SIDES) {
						const Cell next = cell + side;
						if (!this->IsInside(next) || this->IsSea(next)) {
							end = true;
						} else if (this->GetWater(next) != GeoWaterType::None && numbers[this->Index(next)] == 0) {
							numbers[this->Index(next)] = number;
							part.push_back(next);
						}
					}
				}
				/* A lake without river can stay alone. */
				ends.push_back(end || !river);
				parts.push_back(std::move(part));
			}
		}

		for (uint32_t number = 2; number < parts.size(); number++) {
			if (ends[number]) continue;
			/* The new map tiles have no number, but they are not needed to get further. */
			auto is_target = [&](const Cell &cell) {
				if (!this->IsInside(cell)) return false;
				const uint32_t other = numbers[this->Index(cell)];
				return other != number && (other != 0 || this->IsSea(cell));
			};
			std::optional<Cell> target = this->ConnectPart(parts[number], is_target);
			if (!target.has_value()) continue;
			const uint32_t other = numbers[this->Index(*target)];
			if (other == 0 || ends[other]) continue;
			/* Look for the way from both together. */
			for (const Cell &cell : parts[number]) numbers[this->Index(cell)] = other;
			parts[other].insert(parts[other].end(), parts[number].begin(), parts[number].end());
			if (other < number) {
				for (const Cell &cell : parts[other]) numbers[this->Index(cell)] = number;
				parts[number] = std::move(parts[other]);
				number--;
			}
		}
	}

public:
	GeoWaterBuilder(const GeoMapSettings &settings, std::vector<uint8_t> &water) :
		settings(settings), rows(settings.rows), cols(settings.cols), water(water)
	{
		const size_t size = static_cast<size_t>(this->rows) * this->cols;
		this->water.assign(size, to_underlying(GeoWaterType::None));
		this->low.assign(size, 0);
		this->high.assign(size, UINT8_MAX);
	}

	/**
	 * Put the lakes on the map.
	 * @param lakes The lakes, the largest first.
	 * @param[in,out] levels The height levels.
	 */
	void BuildLakes(std::span<const GeoWater> lakes, std::vector<uint8_t> &levels)
	{
		/* The sea stays where it is. */
		for (size_t i = 0; i < levels.size(); i++) {
			if (levels[i] == 0) this->high[i] = 0;
		}
		LimitGeoMapSlopes(this->high, this->rows, this->cols);

		const double tile_size = std::pow(this->settings.GetMetresPerTile() / 1000, 2) * 100; // In units of GeoWater::importance.
		std::vector<uint8_t> shore;
		for (const GeoWater &lake : lakes) {
			if (lake.importance < tile_size) break;
			if (lake.points.size() < 3 || !this->IsNear(lake)) continue;

			std::vector<Cell> cells = this->GetLakeCells(lake);
			if (cells.empty()) continue;
			shore.clear();
			for (const Cell &cell : cells) {
				for (size_t pos : this->GetCorners(cell)) shore.push_back(levels[pos]);
			}
			auto middle = shore.begin() + shore.size() / 2;
			std::ranges::nth_element(shore, middle);
			int level = *middle;
			if (level == 0) continue;

			/* Water close to the lake limits the level. */
			int lowest = 0;
			int highest = UINT8_MAX;
			for (const Cell &cell : cells) {
				for (size_t pos : this->GetCorners(cell)) {
					lowest = std::max<int>(lowest, this->low[pos]);
					highest = std::min<int>(highest, this->high[pos]);
				}
			}
			level = std::max(1, std::min(std::max(level, lowest), highest));
			for (const Cell &cell : cells) {
				const auto corners = this->GetCorners(cell);
				if (this->GetWater(cell) != GeoWaterType::None || !this->CanPlace(corners, level)) continue;
				this->Place(corners, level);
				this->water[this->Index(cell)] = to_underlying(GeoWaterType::Lake);
			}
		}

		for (size_t i = 0; i < levels.size(); i++) levels[i] = Clamp(levels[i], this->low[i], this->high[i]);
		LimitGeoMapSlopes(levels, this->rows, this->cols);
		this->high = levels;
	}

	/**
	 * Put the rivers on the map.
	 * @param rivers The rivers, the longest first.
	 * @param[in,out] levels The height levels.
	 */
	void BuildRivers(std::span<const GeoWater> rivers, std::vector<uint8_t> &levels)
	{
		const double min_length = GetGeoRiverLength(this->settings.GetMetresPerTile());
		for (const GeoWater &river : rivers) {
			if (river.points.size() < 2 || river.importance < min_length || !this->IsNear(river)) continue;
			std::vector<std::vector<Cell>> parts = GetGeoLineCells(this->settings, river);
			/* From the mouth to the source, as the lower part determines the height of the other ones. */
			for (size_t i = parts.size(); i-- > 0;) {
				if (!parts[i].empty()) this->BuildRiver(std::move(parts[i]), i == parts.size() - 1);
			}
		}
		this->ConnectParts();
		levels = this->high;
	}
};

/** Get the length from which rivers are on a map. @param metres_per_tile Scale of the map. @return The length in km. */
double GetGeoRiverLength(double metres_per_tile)
{
	static constexpr double MIN_TILES = 60; ///< Length on the map.
	return std::clamp(metres_per_tile * MIN_TILES / 1000, 5.0, 1000.0);
}

/**
 * Put the lakes and rivers on a map. This changes the height, as a lake is flat and a river goes down.
 * @param settings What to make a map of.
 * @param lakes All lakes, the largest first.
 * @param rivers All rivers, the longest first.
 * @param map The map to change.
 */
void AddGeoMapWater(const GeoMapSettings &settings, std::span<const GeoWater> lakes, std::span<const GeoWater> rivers, GeoMap &map)
{
	GeoWaterBuilder builder(settings, map.water);
	builder.BuildLakes(lakes, map.levels);
	builder.BuildRivers(rivers, map.levels);

	/* At places where water of different heights meets there may be unusable slopes. */
	for (uint row = 0; row + 1 < map.rows; row++) {
		for (uint col = 0; col + 1 < map.cols; col++) {
			if (!IsGeoRiverSlope(map.levels, map.cols, row, col)) map.water[static_cast<size_t>(row) * map.cols + col] = to_underlying(GeoWaterType::None);
		}
	}
}

/**
 * Choose the towns of a map.
 * @param settings The map.
 * @param towns All towns, the largest first.
 * @return The towns of the map, the largest first.
 */
std::vector<GeoMapTown> SelectGeoMapTowns(const GeoMapSettings &settings, std::span<const GeoTown> towns)
{
	/** Number of map tiles for each town, and the least distance between them. */
	static constexpr std::pair<uint, uint> DENSITY[] = {{12000, 22}, {5000, 14}, {2200, 9}};
	static constexpr uint REFERENCE_POPULATION = 200000; ///< A town has to have at least this population to get the maximum population.
	static constexpr uint CITY_POPULATION = 100000; ///< A town has to have at least this population to be a city.
	static constexpr uint MIN_POPULATION = 80; ///< Least population in the game.

	const auto [tiles_per_town, distance] = DENSITY[to_underlying(settings.density)];
	const size_t max_towns = std::max<size_t>(1, static_cast<size_t>(settings.rows) * settings.cols / tiles_per_town);
	const double width = settings.GetWidth();
	const double height = settings.GetHeight();
	const GeoTown::Level unused = settings.GetMetresPerTile() <= GEO_FINE_METRES_PER_TILE ? GeoTown::Level::Coarse : GeoTown::Level::Fine;
	/* The foundation of a town needs some space. */
	const double margin_x = 4.0 / settings.cols;
	const double margin_y = 4.0 / settings.rows;

	std::vector<GeoMapTown> result;
	std::unordered_set<std::string> names;
	double largest = 0;
	for (const GeoTown &town : towns) {
		if (result.size() >= max_towns) break;
		if (town.level == unused) continue;

		const double x = (town.pos.x - settings.centre.x) / width + 0.5;
		const double y = (town.pos.y - settings.centre.y) / height + 0.5;
		if (x < margin_x || x > 1 - margin_x || y < margin_y || y > 1 - margin_y) continue;
		if (std::ranges::any_of(result, [&](const GeoMapTown &other) {
			return std::hypot((x - other.x) * settings.cols, (y - other.y) * settings.rows) < distance;
		})) continue;

		std::string name = town.name;
		if (names.contains(name) && !town.region.empty()) name = fmt::format("{}({})", town.name, town.region);
		if (Utf8StringLength(name) >= MAX_LENGTH_TOWN_NAME_CHARS || !names.insert(name).second) continue;

		if (result.empty()) largest = std::max<double>(town.population, REFERENCE_POPULATION);
		const double population = settings.max_population * std::pow(town.population / largest, 0.6);
		result.push_back({std::move(name), std::max(MIN_POPULATION, static_cast<uint>(population)),
			town.population >= CITY_POPULATION && result.size() < max_towns / 5 + 1, x, y});
	}
	return result;
}

/**
 * Choose the roads of a map, and leave out the ones that are too close to a more important one.
 * @param settings The map.
 * @param roads All roads, the most important first.
 * @param map The map with the heights and water.
 * @return The roads, see #GeoMap::roads.
 */
std::vector<std::vector<uint32_t>> SelectGeoMapRoads(const GeoMapSettings &settings, std::span<const GeoWater> roads, const GeoMap &map)
{
	static constexpr size_t MIN_LENGTH = 10; ///< Shorter roads need to have a road at both ends.
	if (settings.roads == GeoRoads::None) return {};
	const uint max_importance = settings.roads == GeoRoads::Main ? 2 : 3;
	const int distance = settings.roads == GeoRoads::Main ? 5 : 3; // Between two roads next to each other.

	struct Road {
		std::vector<uint32_t> tiles;
		uint ends = 0; ///< Number of ends of this road and other ones that are at another road.
	};
	std::vector<Road> result;
	const int rows = static_cast<int>(map.rows);
	const int cols = static_cast<int>(map.cols);
	std::vector<bool> near(map.levels.size());
	std::vector<uint32_t> owners(map.levels.size()); // Number of the road, starting from 1.
	auto get_pos = [&](const GeoCell &cell) { return static_cast<uint32_t>(cell.row) * cols + cell.col; };
	auto is_land = [&](const GeoCell &cell) { return map.levels[get_pos(cell)] != 0 && map.water[get_pos(cell)] != to_underlying(GeoWaterType::Lake); };

	/* Get the map tiles from a map tile to the closest road, without the first one. */
	auto get_connection = [&](const GeoCell &from) {
		std::vector<uint32_t> way;
		std::optional<GeoCell> best;
		auto get_distance = [&](const GeoCell &to) { return std::abs(to.row - from.row) + std::abs(to.col - from.col); };
		const int range = distance + 1;
		for (int row = std::max(0, from.row - range); row <= std::min(rows - 1, from.row + range); row++) {
			for (int col = std::max(0, from.col - range); col <= std::min(cols - 1, from.col + range); col++) {
				const GeoCell to{row, col};
				if (owners[get_pos(to)] != 0 && (!best.has_value() || get_distance(to) < get_distance(*best))) best = to;
			}
		}
		if (!best.has_value()) return way;
		for (GeoCell cell = from; cell != *best;) {
			if (std::abs(best->row - cell.row) > std::abs(best->col - cell.col)) {
				cell.row += best->row > cell.row ? 1 : -1;
			} else {
				cell.col += best->col > cell.col ? 1 : -1;
			}
			way.push_back(get_pos(cell));
		}
		return way;
	};

	auto add = [&](std::span<const GeoCell> cells) {
		Road road;
		std::vector<uint32_t> begin = get_connection(cells.front());
		std::vector<uint32_t> end = get_connection(cells.back());
		if (cells.size() == 1) end.clear();
		for (const auto &way : {begin, end}) {
			if (way.empty()) continue;
			road.ends++;
			result[owners[way.back()] - 1].ends++;
		}
		road.tiles.assign(begin.rbegin(), begin.rend());
		for (const GeoCell &cell : cells) road.tiles.push_back(get_pos(cell));
		road.tiles.insert(road.tiles.end(), end.begin(), end.end());
		result.push_back(std::move(road));
		for (const GeoCell &cell : cells) {
			owners[get_pos(cell)] = static_cast<uint32_t>(result.size());
			for (int row = std::max(0, cell.row - distance); row <= std::min(rows - 1, cell.row + distance); row++) {
				for (int col = std::max(0, cell.col - distance); col <= std::min(cols - 1, cell.col + distance); col++) near[get_pos({row, col})] = true;
			}
		}
	};

	for (const GeoWater &road : roads) {
		if (road.importance > max_importance || road.points.size() < 2 || !IsNearGeoMap(settings, road)) continue;
		for (const std::vector<GeoCell> &cells : GetGeoLineCells(settings, road)) {
			/* All parts that are not close to other roads; find them first, as they are close to each other. */
			std::vector<std::span<const GeoCell>> parts;
			for (auto it = cells.begin(); it != cells.end();) {
				auto begin = std::find_if(it, cells.end(), [&](const GeoCell &cell) { return is_land(cell) && !near[get_pos(cell)]; });
				it = std::find_if(begin, cells.end(), [&](const GeoCell &cell) { return !is_land(cell) || near[get_pos(cell)]; });
				if (begin != it) parts.emplace_back(begin, it);
			}
			for (const auto &part : parts) add(part);
		}
	}

	std::vector<std::vector<uint32_t>> tiles;
	for (Road &road : result) {
		if (road.tiles.size() >= 2 && (road.tiles.size() >= MIN_LENGTH || road.ends >= 2)) tiles.push_back(std::move(road.tiles));
	}
	return tiles;
}

/**
 * Choose the railways of a map.
 * @param settings The map.
 * @param railways All railways, the most important first.
 * @return The railways.
 */
std::vector<GeoMapRailway> SelectGeoMapRailways(const GeoMapSettings &settings, std::span<const GeoWater> railways)
{
	static constexpr double MAX_TILE_SIZE = 500; ///< With map tiles of more metres there is only space for the main lines.
	static constexpr double MIN_LENGTH = 4; ///< Shortest line in map tiles.

	std::vector<GeoMapRailway> result;
	for (const GeoWater &railway : railways) {
		const bool main = railway.importance == 1;
		if (!main && settings.GetMetresPerTile() > MAX_TILE_SIZE) break;
		if (railway.points.size() < 2 || !IsNearGeoMap(settings, railway)) continue;

		/* Leave out corners that are at about the same map tile, and split the line where it leaves the map. */
		std::vector<GeoMapRailway> parts(1, {main, {}});
		double length = 0;
		GeoPoint last;
		auto finish = [&]() {
			if (length < MIN_LENGTH || parts.back().tiles.size() < 2) parts.pop_back();
			parts.push_back({main, {}});
			length = 0;
		};
		GeoPoint from = GetGeoMapPosition(settings, railway.points.front());
		for (size_t i = 1; i <= railway.points.size(); i++) {
			/* Long parts get extra corners, as the map tiles at both ends may be outside of the map. */
			const GeoPoint to = GetGeoMapPosition(settings, railway.points[std::min(i, railway.points.size() - 1)]);
			const bool is_near = std::max(from.x, to.x) >= 0 && std::max(from.y, to.y) >= 0 && std::min(from.x, to.x) < settings.cols && std::min(from.y, to.y) < settings.rows;
			const int steps = is_near ? std::max(1, static_cast<int>(std::hypot(to.x - from.x, to.y - from.y) / 8)) : 1;
			for (int j = 0; j < steps; j++) {
				const GeoPoint p{from.x + (to.x - from.x) * j / steps, from.y + (to.y - from.y) * j / steps};
				const GeoCell cell{static_cast<int>(std::floor(p.y)), static_cast<int>(std::floor(p.x))};
				if (!IsInsideGeoMap(settings, cell)) {
					finish();
					continue;
				}
				std::vector<uint32_t> &tiles = parts.back().tiles;
				const double distance = tiles.empty() ? 0 : std::hypot(p.x - last.x, p.y - last.y);
				if (!tiles.empty() && distance < 1.5 && i < railway.points.size()) continue;
				const uint32_t tile = static_cast<uint32_t>(cell.row) * settings.cols + cell.col;
				if (!tiles.empty() && tiles.back() == tile) continue;
				tiles.push_back(tile);
				length += distance;
				last = p;
			}
			from = to;
		}
		finish();
		parts.pop_back();
		std::ranges::move(parts, std::back_inserter(result));
	}
	return result;
}

/**
 * Make a map from the elevation tiles in memory.
 * @param settings What to make a map of.
 * @return The map, or \c std::nullopt when tiles are missing.
 */
std::optional<GeoMap> BuildGeoMap(const GeoMapSettings &settings)
{
	const uint zoom = settings.GetZoom();
	std::map<std::pair<uint32_t, uint32_t>, const GeoTile *> tiles;
	for (const GeoTileID &id : settings.GetTiles()) {
		const GeoTile *tile = GetGeoTile(id);
		if (tile == nullptr) return std::nullopt;
		tiles[{id.x, id.y}] = tile;
	}

	const int size = static_cast<int>(GEO_TILE_SIZE) << zoom;
	const GeoTile *last_tile = nullptr;
	std::pair<uint32_t, uint32_t> last_index{};
	auto get_pixel = [&](int x, int y) -> float {
		x = Clamp(x, 0, size - 1);
		y = Clamp(y, 0, size - 1);
		std::pair<uint32_t, uint32_t> index{x / GEO_TILE_SIZE, y / GEO_TILE_SIZE};
		if (last_tile == nullptr || index != last_index) {
			auto it = tiles.find(index);
			if (it == tiles.end()) return 0;
			last_tile = it->second;
			last_index = index;
		}
		return last_tile->Get(x % GEO_TILE_SIZE, y % GEO_TILE_SIZE);
	};
	auto get_elevation = [&](const GeoPoint &pos) -> float {
		const double x = pos.x * size - 0.5;
		const double y = pos.y * size - 0.5;
		const int x0 = static_cast<int>(std::floor(x));
		const int y0 = static_cast<int>(std::floor(y));
		const float fx = static_cast<float>(x - x0);
		const float fy = static_cast<float>(y - y0);
		const float top = get_pixel(x0, y0) * (1 - fx) + get_pixel(x0 + 1, y0) * fx;
		const float bottom = get_pixel(x0, y0 + 1) * (1 - fx) + get_pixel(x0 + 1, y0 + 1) * fx;
		const float elevation = top * (1 - fy) + bottom * fy;
		if (elevation <= 0 && IsGeoLowland(pos)) return 0.5f;
		return elevation;
	};

	GeoMap map;
	map.rows = settings.rows;
	map.cols = settings.cols;
	const double width = settings.GetWidth();
	const double height = settings.GetHeight();

	/* Real elevations. A map tile is land when at least half of it is. */
	static constexpr uint SAMPLES = 2; ///< Number of samples in both directions for each map tile.
	std::vector<float> elevations(static_cast<size_t>(map.rows) * map.cols);
	for (uint row = 0; row < map.rows; row++) {
		for (uint col = 0; col < map.cols; col++) {
			float sum = 0;
			uint land = 0;
			for (uint i = 0; i < SAMPLES * SAMPLES; i++) {
				const float elevation = get_elevation({
					settings.centre.x + width * ((col + (i % SAMPLES + 0.5) / SAMPLES) / map.cols - 0.5),
					settings.centre.y + height * ((row + (i / SAMPLES + 0.5) / SAMPLES) / map.rows - 0.5)});
				if (elevation <= 0) continue;
				sum += elevation;
				land++;
			}
			if (land * 2 < SAMPLES * SAMPLES) continue;
			const float elevation = sum / land;
			elevations[static_cast<size_t>(row) * map.cols + col] = elevation;
			map.highest = std::max(map.highest, elevation);
		}
	}

	/* Without sea, the lowest place is the bottom of the map; otherwise all of the map would be at a high level. */
	const float lowest = *std::ranges::min_element(elevations);
	const float range = map.highest - lowest;

	/* A slope of 1 map tile rises 1 level, so the number of levels depends on how large the map tiles are. */
	static constexpr std::pair<double, uint> RELIEF[] = {{1.3, 6}, {2.7, 10}, {5.5, 16}};
	const auto [factor, min_levels] = RELIEF[to_underlying(settings.relief)];
	map.height_levels = Clamp<uint>(static_cast<uint>(std::lround(range / settings.GetMetresPerTile() * factor)), min_levels, 150);
	/* Do not exaggerate flat land. */
	map.height_levels = std::min<uint>(map.height_levels, std::max<uint>(3, static_cast<uint>(range / 4)));
	map.height_levels = Clamp<uint>(map.height_levels, 1, settings.max_height);

	/* High mountains are compressed, such that the hills in the lowlands do not disappear. */
	map.levels.resize(elevations.size());
	for (size_t i = 0; i < elevations.size(); i++) {
		if (elevations[i] <= 0) continue;
		const float part = range > 0 ? (elevations[i] - lowest) / range : 0;
		map.levels[i] = static_cast<uint8_t>(1 + static_cast<uint>((map.height_levels - 1) * std::pow(part, 0.6f)));
	}
	FillGeoMapPuddles(map.levels, map.rows, map.cols, 8);
	AddGeoMapWater(settings, GetGeoLakes(), GetGeoRivers(), map);

	/* A map tile is between the middles of 4 pixels of the heightmap. */
	map.land.resize(elevations.size());
	for (uint row = 0; row < map.rows; row++) {
		for (uint col = 0; col < map.cols; col++) {
			const size_t pos = static_cast<size_t>(row) * map.cols + col;
			if (map.levels[pos] == 0) continue;
			map.land[pos] = to_underlying(GetGeoLandUse({
				settings.centre.x + width * ((col + 0.5) / map.cols - 0.5),
				settings.centre.y + height * ((row + 0.5) / map.rows - 0.5)}, width / map.cols));
		}
	}

	map.towns = SelectGeoMapTowns(settings, GetGeoTowns());
	if (settings.roads != GeoRoads::None) map.roads = SelectGeoMapRoads(settings, GetGeoRoads(), map);
	if (settings.railways) map.railways = SelectGeoMapRailways(settings, GetGeoRailways());
	if (settings.industries) {
		auto &industries = map.industries.emplace();
		for (const GeoIndustry &industry : GetGeoIndustries()) {
			const GeoPoint pos = GetGeoMapPosition(settings, industry.pos);
			const GeoCell cell{static_cast<int>(std::floor(pos.y)), static_cast<int>(std::floor(pos.x))};
			if (IsInsideGeoMap(settings, cell)) industries.push_back({industry.kind, static_cast<uint32_t>(cell.row) * map.cols + cell.col});
		}
	}
	return map;
}

/**
 * Get the colour in a heightmap for a height level.
 * @param level The height level; 0 is sea.
 * @param height_levels Height level of white.
 * @return The grey value that LoadHeightmap() converts to the height level.
 */
uint8_t GeoLevelToGrey(uint level, uint height_levels)
{
	if (level == 0) return 0;
	return static_cast<uint8_t>(1 + CeilDiv((level - 1) * 255, height_levels));
}

/**
 * Compress a list of values.
 * @param values The values.
 * @return Pairs of a value and how often it follows.
 */
std::vector<uint32_t> EncodeGeoRuns(std::span<const uint8_t> values)
{
	std::vector<uint32_t> runs;
	for (auto it = values.begin(); it != values.end();) {
		auto end = std::ranges::find_if(it, values.end(), [&](uint8_t value) { return value != *it; });
		runs.push_back(*it);
		runs.push_back(static_cast<uint32_t>(end - it));
		it = end;
	}
	return runs;
}

/**
 * Store a map as heightmap and town data.
 * @param settings What the map was made of.
 * @param map The map.
 * @return Full path of the heightmap, or \c std::nullopt when it could not be written.
 */
std::optional<std::string> SaveGeoMap([[maybe_unused]] const GeoMapSettings &settings, [[maybe_unused]] const GeoMap &map)
{
#ifdef WITH_PNG
	const std::string directory = fmt::format("{}scenario" PATHSEP "heightmap" PATHSEP, _personal_dir);
	FioCreateDirectory(directory);
	const std::string base = fmt::format("{}{}{:.3f}_{:.3f}_{:.0f}km_{}x{}", directory, GEO_MAP_PREFIX,
		GeoLatitude(settings.centre.y), GeoLongitude(settings.centre.x), settings.width_km, map.rows, map.cols);

	std::vector<uint8_t> grey(map.levels.size());
	std::ranges::transform(map.levels, grey.begin(), [&](uint8_t level) { return GeoLevelToGrey(level, map.height_levels); });

	png_image image{};
	image.version = PNG_IMAGE_VERSION;
	image.width = map.cols;
	image.height = map.rows;
	image.format = PNG_FORMAT_GRAY;
	png_alloc_size_t size = PNG_IMAGE_PNG_SIZE_MAX(image);
	std::vector<uint8_t> png(size);
	if (png_image_write_to_memory(&image, png.data(), &size, 0, grey.data(), 0, nullptr) == 0) return std::nullopt;
	png.resize(size);

	/* In the town data, x is the axis along the left side of the map in the game: from north to south. */
	nlohmann::json towns = nlohmann::json::array();
	for (const GeoMapTown &town : map.towns) {
		towns.push_back({{"name", town.name}, {"population", town.population}, {"city", town.city}, {"x", town.y}, {"y", town.x}});
	}
	const std::string json = towns.dump(1, '\t');

	/* The water, as pairs of the number of map tiles without and with water. */
	nlohmann::json water = nlohmann::json::array();
	for (auto it = map.water.begin(); it != map.water.end();) {
		auto begin = std::ranges::find_if(it, map.water.end(), [](uint8_t type) { return type != 0; });
		auto end = std::ranges::find(begin, map.water.end(), 0);
		water.push_back(begin - it);
		water.push_back(end - begin);
		it = end;
	}
	const std::string water_json = nlohmann::json{{"rows", map.rows}, {"cols", map.cols}, {"height_levels", map.height_levels}, {"runs", std::move(water)}}.dump();
	if (!WriteGeoFile(base + GEO_WATER_EXTENSION, std::span(reinterpret_cast<const uint8_t *>(water_json.data()), water_json.size()))) return std::nullopt;

	const std::string land_json = nlohmann::json{{"rows", map.rows}, {"cols", map.cols}, {"height_levels", map.height_levels}, {"runs", EncodeGeoRuns(map.land)}}.dump();
	if (!WriteGeoFile(base + GEO_LAND_EXTENSION, std::span(reinterpret_cast<const uint8_t *>(land_json.data()), land_json.size()))) return std::nullopt;

	nlohmann::json features{{"rows", map.rows}, {"cols", map.cols}, {"height_levels", map.height_levels}, {"runs", nlohmann::json::array()}};
	features["roads"] = map.roads;
	features["railways"] = nlohmann::json::array({nlohmann::json::array(), nlohmann::json::array()});
	for (const GeoMapRailway &railway : map.railways) features["railways"][railway.main ? 0 : 1].push_back(railway.tiles);
	if (map.industries.has_value()) {
		features["industries"] = nlohmann::json::array();
		for (const GeoMapIndustry &industry : *map.industries) features["industries"].push_back({to_underlying(industry.kind), industry.tile});
	}
	const std::string features_json = features.dump();
	if (!WriteGeoFile(base + GEO_FEATURES_EXTENSION, std::span(reinterpret_cast<const uint8_t *>(features_json.data()), features_json.size()))) return std::nullopt;

	const std::string heightmap = base + ".png";
	if (!WriteGeoFile(base + ".json", std::span(reinterpret_cast<const uint8_t *>(json.data()), json.size()))) return std::nullopt;
	if (!WriteGeoFile(heightmap, png)) return std::nullopt;
	return heightmap;
#else
	return std::nullopt;
#endif /* WITH_PNG */
}

/**
 * Get a file that belongs to a heightmap of a real place.
 * @param heightmap Full path of the heightmap.
 * @param extension Extension of the file.
 * @return Full path of the file, or \c std::nullopt when the heightmap is another one, or the file does not exist.
 */
static std::optional<std::string> GetGeoMapFile(std::string_view heightmap, std::string_view extension)
{
	const size_t separator = heightmap.find_last_of("/\\");
	const std::string_view name = separator == std::string_view::npos ? heightmap : heightmap.substr(separator + 1);
	if (!name.starts_with(GEO_MAP_PREFIX) || !name.ends_with(".png")) return std::nullopt;
	std::string file = fmt::format("{}{}", heightmap.substr(0, heightmap.size() - 4), extension);
	if (!FileExists(file)) return std::nullopt;
	return file;
}

/**
 * Get the town data that belongs to a heightmap of a real place.
 * @param heightmap Full path of the heightmap.
 * @return Full path of the town data, or \c std::nullopt when the heightmap is another one.
 */
std::optional<std::string> GetGeoMapTownFile(std::string_view heightmap)
{
	return GetGeoMapFile(heightmap, ".json");
}

/**
 * Get the lakes and rivers that belong to a heightmap of a real place.
 * @param heightmap Full path of the heightmap.
 * @return Full path of the file, or \c std::nullopt when the heightmap is another one.
 */
std::optional<std::string> GetGeoMapWaterFile(std::string_view heightmap)
{
	return GetGeoMapFile(heightmap, GEO_WATER_EXTENSION);
}

/**
 * Get the land use that belongs to a heightmap of a real place.
 * @param heightmap Full path of the heightmap.
 * @return Full path of the file, or \c std::nullopt when the heightmap is another one.
 */
std::optional<std::string> GetGeoMapLandFile(std::string_view heightmap)
{
	return GetGeoMapFile(heightmap, GEO_LAND_EXTENSION);
}

/**
 * Read the file with the lakes and rivers, or the land use, of a heightmap.
 * @param filename Full path of the file.
 * @return The content; not an object when it is not valid.
 */
static nlohmann::json ReadGeoWaterFile(const std::string &filename)
{
	const std::vector<uint8_t> data = ReadGeoFile(filename, Subdirectory::None);
	nlohmann::json json = nlohmann::json::parse(data.begin(), data.end(), nullptr, false);
	if (!json.is_object() || !json.contains("runs") || !json["runs"].is_array()) return {};
	for (const char *key : {"rows", "cols", "height_levels"}) {
		if (!json.contains(key) || !json[key].is_number_unsigned()) return {};
	}
	return json;
}

/**
 * Get how a heightmap of a real place has to be loaded.
 * @param heightmap Full path of the heightmap.
 * @return The size and height, or \c std::nullopt when they are not known.
 */
std::optional<GeoMapInfo> GetGeoMapInfo(std::string_view heightmap)
{
	auto filename = GetGeoMapWaterFile(heightmap);
	if (!filename.has_value()) return std::nullopt;
	const nlohmann::json json = ReadGeoWaterFile(*filename);
	if (!json.is_object()) return std::nullopt;
	const GeoMapInfo info{json["rows"].get<uint>(), json["cols"].get<uint>(), json["height_levels"].get<uint>()};
	auto is_size = [](uint size) { return std::has_single_bit(size) && size >= MIN_MAP_SIZE && size <= MAX_MAP_SIZE; };
	if (!is_size(info.rows) || !is_size(info.cols) || !IsInsideMM(info.height_levels, MIN_HEIGHTMAP_HEIGHT, MAX_MAP_HEIGHT_LIMIT + 1)) return std::nullopt;
	return info;
}

/**
 * Load the lakes and rivers of a heightmap.
 * @param filename Full path of the file.
 * @return The map tiles; empty when the size of the map is another one.
 */
std::vector<TileIndex> LoadGeoMapWater(const std::string &filename)
{
	std::vector<TileIndex> tiles;
	const nlohmann::json json = ReadGeoWaterFile(filename);
	if (!json.is_object() || json["rows"] != Map::SizeX() || json["cols"] != Map::SizeY()) return tiles;

	/* The image is rotated, see HM_CLOCKWISE. */
	size_t pos = 0;
	bool water = false;
	for (const auto &run : json["runs"]) {
		if (!run.is_number_unsigned()) return {};
		const size_t length = run.get<size_t>();
		if (length > Map::Size() - pos) return {};
		if (water) {
			for (size_t i = pos; i < pos + length; i++) tiles.push_back(TileXY(static_cast<uint>(i / Map::SizeY()), static_cast<uint>(i % Map::SizeY())));
		}
		pos += length;
		water = !water;
	}
	return tiles;
}

/**
 * Load the land use of a heightmap.
 * @param filename Full path of the file.
 * @return The use of each map tile, by TileIndex; empty when the file is not valid or the size of the map is another one.
 */
std::vector<GeoLandUse> LoadGeoMapLandUse(const std::string &filename)
{
	const nlohmann::json json = ReadGeoWaterFile(filename);
	if (!json.is_object() || json["rows"] != Map::SizeX() || json["cols"] != Map::SizeY()) return {};

	/* The image is rotated, see HM_CLOCKWISE. */
	const nlohmann::json &runs = json["runs"];
	std::vector<GeoLandUse> result(Map::Size());
	size_t pos = 0;
	for (size_t i = 0; i + 1 < runs.size(); i += 2) {
		if (!runs[i].is_number_unsigned() || !runs[i + 1].is_number_unsigned()) return {};
		const uint use = runs[i].get<uint>();
		const size_t length = runs[i + 1].get<size_t>();
		if (use >= to_underlying(GeoLandUse::End) || length > result.size() - pos) return {};
		for (size_t k = pos; k < pos + length; k++) {
			result[TileXY(static_cast<uint>(k / Map::SizeY()), static_cast<uint>(k % Map::SizeY())).base()] = static_cast<GeoLandUse>(use);
		}
		pos += length;
	}
	return result;
}

/**
 * Load the roads, railways and industries of a heightmap.
 * @param heightmap Full path of the heightmap.
 * @return What to build; nothing when the heightmap is another one.
 */
GeoMapFeatures LoadGeoMapFeatures(std::string_view heightmap)
{
	GeoMapFeatures result;
	auto filename = GetGeoMapFile(heightmap, GEO_FEATURES_EXTENSION);
	if (!filename.has_value()) return result;
	const nlohmann::json json = ReadGeoWaterFile(*filename);
	if (!json.is_object() || json["rows"] != Map::SizeX() || json["cols"] != Map::SizeY()) return result;

	/* The image is rotated, see HM_CLOCKWISE. */
	auto get_tile = [](const nlohmann::json &value) {
		const size_t pos = value.is_number_unsigned() ? value.get<size_t>() : Map::Size();
		return pos < Map::Size() ? TileXY(static_cast<uint>(pos / Map::SizeY()), static_cast<uint>(pos % Map::SizeY())) : INVALID_TILE;
	};
	auto read_lines = [&](const nlohmann::json &lines, std::vector<std::vector<TileIndex>> &target) {
		if (!lines.is_array()) return;
		for (const auto &line : lines) {
			std::vector<TileIndex> tiles;
			if (line.is_array()) std::ranges::transform(line, std::back_inserter(tiles), get_tile);
			if (tiles.size() >= 2 && std::ranges::find(tiles, INVALID_TILE) == tiles.end()) target.push_back(std::move(tiles));
		}
	};
	if (json.contains("roads")) read_lines(json["roads"], result.roads);
	if (json.contains("railways") && json["railways"].is_array() && json["railways"].size() == result.railways.size()) {
		for (size_t i = 0; i < result.railways.size(); i++) read_lines(json["railways"][i], result.railways[i]);
	}
	if (json.contains("industries") && json["industries"].is_array()) {
		auto &industries = result.industries.emplace();
		for (const auto &industry : json["industries"]) {
			if (!industry.is_array() || industry.size() != 2 || !industry[0].is_number_unsigned()) continue;
			const size_t kind = industry[0].get<size_t>();
			const TileIndex tile = get_tile(industry[1]);
			if (kind < industries.size() && tile != INVALID_TILE) industries[kind].push_back(tile);
		}
	}
	return result;
}
