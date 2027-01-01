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
#include "fileio_func.h"
#include "network/core/http.h"
#include "network/network.h"
#include "string_func.h"
#include "town_type.h"
#include "3rdparty/nlohmann/json.hpp"

#include <cmath>
#include <map>
#include <numbers>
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

	map.towns = SelectGeoMapTowns(settings, GetGeoTowns());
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

	const std::string heightmap = base + ".png";
	if (!WriteGeoFile(base + ".json", std::span(reinterpret_cast<const uint8_t *>(json.data()), json.size()))) return std::nullopt;
	if (!WriteGeoFile(heightmap, png)) return std::nullopt;
	return heightmap;
#else
	return std::nullopt;
#endif /* WITH_PNG */
}

/**
 * Get the town data that belongs to a heightmap of a real place.
 * @param heightmap Full path of the heightmap.
 * @return Full path of the town data, or \c std::nullopt when the heightmap is another one.
 */
std::optional<std::string> GetGeoMapTownFile(std::string_view heightmap)
{
	const size_t separator = heightmap.find_last_of("/\\");
	const std::string_view name = separator == std::string_view::npos ? heightmap : heightmap.substr(separator + 1);
	if (!name.starts_with(GEO_MAP_PREFIX) || !name.ends_with(".png")) return std::nullopt;
	std::string towns = fmt::format("{}.json", heightmap.substr(0, heightmap.size() - 4));
	if (!FileExists(towns)) return std::nullopt;
	return towns;
}
