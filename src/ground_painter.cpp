/** @file ground_painter.cpp PROTOTYPE: paints grass, soil, shores and sea instead of the ground sprites. */
#include "stdafx.h"
#include "ground_painter.h"
#include "clear_map.h"
#include "tree_map.h"
#include "water_map.h"
#include "landscape.h"
#include "zoom_func.h"
#include "viewport_shading.h"
#include <cmath>
#include "safeguards.h"

struct Vec { float r, g, b; };
static Vec operator*(Vec a, float f) { return {a.r * f, a.g * f, a.b * f}; }
static Vec Mix(Vec a, Vec b, float t) { t = Clamp(t, 0.0f, 1.0f); return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t}; }
static float Step(float a, float b, float v) { v = Clamp((v - a) / (b - a), 0.0f, 1.0f); return v * v * (3 - 2 * v); }

static uint32_t Hash(int x, int y, uint32_t seed)
{
	uint32_t h = static_cast<uint32_t>(x) * 0x9E3779B1U ^ static_cast<uint32_t>(y) * 0xC2B2AE3DU ^ seed * 0x27D4EB2FU;
	h = (h ^ (h >> 15)) * 0x85EBCA77U;
	h = (h ^ (h >> 13)) * 0xC2B2AE3DU;
	return h ^ (h >> 16);
}
static float Rnd(int x, int y, uint32_t seed) { return (Hash(x, y, seed) & 0xFFFF) / 65535.0f; }
/** Smooth noise from -1 to 1. */
static float Noise(float x, float y, uint32_t seed)
{
	const float bx = std::floor(x), by = std::floor(y);
	const int ix = static_cast<int>(bx), iy = static_cast<int>(by);
	float fx = x - bx, fy = y - by;
	fx = fx * fx * (3 - 2 * fx); fy = fy * fy * (3 - 2 * fy);
	return ((Rnd(ix, iy, seed) * (1 - fx) + Rnd(ix + 1, iy, seed) * fx) * (1 - fy) + (Rnd(ix, iy + 1, seed) * (1 - fx) + Rnd(ix + 1, iy + 1, seed) * fx) * fy) * 2 - 1;
}
static float Fractal(float x, float y, uint32_t seed) { return Noise(x, y, seed) * 0.5f + Noise(x * 2.1f, y * 2.1f, seed + 1) * 0.3f + Noise(x * 4.3f, y * 4.3f, seed + 2) * 0.2f; }

/** As Fractal, but repeats after a number of cells. */
static float Loop(float x, float y, int nx, int ny, uint32_t seed)
{
	float sum = 0;
	for (int o = 0; o < 3; o++) {
		const int f = 1 << o, mx = nx * f, my = ny * f;
		const float px = x * f, py = y * f;
		const int ix = static_cast<int>(px), iy = static_cast<int>(py);
		float fx = px - ix, fy = py - iy;
		fx = fx * fx * (3 - 2 * fx); fy = fy * fy * (3 - 2 * fy);
		auto r = [&](int a, int b) { return Rnd(a % mx, b % my, seed + o); };
		sum += (((r(ix, iy) * (1 - fx) + r(ix + 1, iy) * fx) * (1 - fy) + (r(ix, iy + 1) * (1 - fx) + r(ix + 1, iy + 1) * fx) * fy) * 2 - 1) * (o == 0 ? 0.5f : o == 1 ? 0.3f : 0.2f);
	}
	return sum;
}

/** A repeating picture in all zoom levels. */
struct Texture {
	static constexpr int SIZE = 1024;
	std::array<std::vector<Vec>, 6> level;
	void Shrink()
	{
		for (int z = 1; z < 6; z++) {
			const int n = SIZE >> z;
			level[z].resize(n * n);
			for (int y = 0; y < n; y++) for (int x = 0; x < n; x++) {
				Vec s{0, 0, 0};
				for (int i = 0; i < 4; i++) { const Vec &v = level[z - 1][(y * 2 + i / 2) * n * 2 + x * 2 + i % 2]; s.r += v.r / 4; s.g += v.g / 4; s.b += v.b / 4; }
				level[z][y * n + x] = s;
			}
		}
	}
	const Vec &Get(int px, int py, int zoom) const { zoom = std::min(zoom, 5); const int n = SIZE >> zoom; return level[zoom][(py & (n - 1)) * n + (px & (n - 1))]; }
	Vec &At(int x, int y) { return level[0][(y & (SIZE - 1)) * SIZE + (x & (SIZE - 1))]; }
};

static const Texture &GetGrass()
{
	static const Texture grass = [] {
		Texture t;
		t.level[0].assign(Texture::SIZE * Texture::SIZE, Vec{46, 62, 20});
		/* Blades from the back to the front, each with a dark base and a light tip. */
		const int count = 150000;
		for (int n = 0; n < count + count / 32; n++) {
			const int i = n % count;
			const int y = static_cast<int>(static_cast<int64_t>(i) * Texture::SIZE / count) + 64;
			const int x = Hash(i, 0, 11) & 1023;
			const float clump = Loop(x / 32.0f, (y % 1024) / 16.0f, 32, 64, 12);
			const int length = 4 + static_cast<int>(Rnd(i, 1, 11) * 6 + clump * 3);
			const float lean = (Rnd(i, 2, 11) - 0.5f) * 1.1f;
			const float tone = Rnd(i, 3, 11);
			Vec tip = Mix(Vec{78, 116, 34}, Vec{148, 176, 62}, tone * tone + clump * 0.45f);
			if (Rnd(i, 4, 11) > 0.96f) tip = Vec{176, 176, 92};
			for (int j = 0; j < length; j++) t.At(x + static_cast<int>(std::floor(lean * j)), y - j) = Mix(Vec{46, 72, 22}, tip, (j + 1.0f) / length);
		}
		t.Shrink();
		return t;
	}();
	return grass;
}

static const Texture &GetSoil()
{
	static const Texture soil = [] {
		Texture t;
		t.level[0].resize(Texture::SIZE * Texture::SIZE);
		for (int y = 0; y < Texture::SIZE; y++) for (int x = 0; x < Texture::SIZE; x++) {
			const float n = Loop(x / 32.0f, y / 16.0f, 32, 64, 21) * 0.28f + (Rnd(x / 2, y / 2, 22) - 0.5f) * 0.28f;
			t.At(x, y) = Vec{126, 90, 62} * (1 + n);
		}
		for (int i = 0; i < 9000; i++) {
			const int y = i * Texture::SIZE / 9000, x = Hash(i, 0, 23) & 1023;
			const float size = 1.5f + std::pow(Rnd(i, 1, 23), 5.0f) * 8;
			const Vec base = Mix(Vec{150, 118, 90}, Vec{168, 158, 142}, Rnd(i, 2, 23));
			for (int dy = -9; dy <= 9; dy++) for (int dx = -14; dx <= 10; dx++) {
				const float u = dx / size, v = dy / (size * 0.7f), d = u * u + v * v;
				if (d <= 1) {
					t.At(x + dx, y + dy) = base * (0.72f + 0.38f * (u * 0.6f - v * 0.7f) + 0.1f * Rnd(x + dx, y + dy, 24));
				} else if (const float w = (u + 0.5f) * (u + 0.5f) + (v - 0.4f) * (v - 0.4f); w < 1.1f) {
					t.At(x + dx, y + dy) = t.At(x + dx, y + dy) * 0.72f;
				}
			}
		}
		t.Shrink();
		return t;
	}();
	return soil;
}

static Vec GrassAt(int px, int py, int zoom)
{
	const float wx = static_cast<float>(px << zoom), wy = static_cast<float>(py << zoom) * 2;
	const float tone = Noise(wx / 900, wy / 900, 31) * 0.6f + Noise(wx / 260, wy / 260, 32) * 0.45f + Noise(wx / 60, wy / 60, 35) * 0.45f;
	const float dry = Noise(wx / 620, wy / 620, 33) * 0.6f + Noise(wx / 150, wy / 150, 34) * 0.4f;
	Vec c = GetGrass().Get(px, py, zoom);
	c = c * (1.04f + tone * 0.2f);
	c.r *= 1 + dry * 0.13f;
	c.b *= 1 - dry * 0.1f;
	return c;
}

static Colour ToColour(Vec c, uint8_t a = 255) { return Colour(ClampTo<uint8_t>(static_cast<int>(c.r)), ClampTo<uint8_t>(static_cast<int>(c.g)), ClampTo<uint8_t>(static_cast<int>(c.b)), a); }
Colour GetGrassColour(int px, int py, int zoom) { return ToColour(GrassAt(px, py, zoom)); }

bool IsGroundPainterEnabled()
{
	static const bool on = std::getenv("GP") != nullptr;
	return on && IsViewportShadingEnabled();
}

static bool IsSeaCorner(int x, int y) { return TileHeight(TileXY(Clamp(x, 0, Map::MaxX()), Clamp(y, 0, Map::MaxY()))) == 0; }

bool IsPaintedTile(TileIndex tile)
{
	if (tile == INVALID_TILE) return false;
	switch (GetTileType(tile)) {
		case TileType::Clear: return !IsSnowTile(tile) && (IsClearGround(tile, ClearGround::Grass) || IsClearGround(tile, ClearGround::Rough) || IsClearGround(tile, ClearGround::Rocks));
		case TileType::Trees: return GetTreeGround(tile) != TreeGround::SnowOrDesert && GetTreeGround(tile) != TreeGround::RoughSnow;
		case TileType::Water: return IsCoast(tile) || ((IsWater(tile) || GetWaterTileType(tile) == WaterTileType::ClearRocks) && GetWaterClass(tile) == WaterClass::Sea && TileHeight(tile) == 0);
		default: return false;
	}
}

PaintedTile MakePaintedTile(TileIndex tile)
{
	PaintedTile t;
	const int x = TileX(tile), y = TileY(tile);
	t.x = x; t.y = y;
	auto height = [](int cx, int cy) { return static_cast<int>(TileHeight(TileXY(Clamp(cx, 0, Map::MaxX()), Clamp(cy, 0, Map::MaxY())))); };
	auto corner = [&](int cx, int cy) { return RemapCoords(cx * TILE_SIZE, cy * TILE_SIZE, height(cx, cy) * TILE_HEIGHT); };
	t.corners = {corner(x, y), corner(x + 1, y), corner(x, y + 1), corner(x + 1, y + 1)};
	t.split = height(x, y) == height(x + 1, y + 1) ? 0 : 1;
	t.reef = IsTileType(tile, TileType::Water) && GetWaterTileType(tile) == WaterTileType::ClearRocks;
	t.rocky = t.reef || IsTileType(tile, TileType::Clear) && IsClearGround(tile, ClearGround::Rocks);
	for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) {
		const int cx = x + i - 1, cy = y + j - 1;
		t.height[i][j] = height(cx, cy);
		t.land[i][j] = IsSeaCorner(cx, cy) ? 0 : 1;
		int land = 0;
		for (int a = -3; a <= 3; a++) for (int b = -3; b <= 3; b++) land += !IsSeaCorner(cx + a, cy + b);
		t.wide[i][j] = land / 49.0f;
		float soil = 0;
		for (int a = -1; a <= 0; a++) for (int b = -1; b <= 0; b++) {
			const TileIndex n = TileXY(Clamp(cx + a, 0, Map::MaxX()), Clamp(cy + b, 0, Map::MaxY()));
			if (IsTileType(n, TileType::Industry)) soil = 1;
			if (IsTileType(n, TileType::Clear) && IsClearGround(n, ClearGround::Rocks)) soil = std::max(soil, 0.9f);
			if (IsTileType(n, TileType::Clear) && IsClearGround(n, ClearGround::Grass) && GetClearDensity(n) < 3) soil = std::max(soil, 1 - GetClearDensity(n) / 3.0f);
		}
		t.soil[i][j] = soil;
	}
	return t;
}

/** Smooth field from its values on the corners. */
static float Spline(const std::array<std::array<float, 4>, 4> &p, const std::array<float, 4> &wu, const std::array<float, 4> &wv)
{
	float s = 0;
	for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) s += p[i][j] * wu[i] * wv[j];
	return s;
}
static std::array<float, 4> Weights(float t) { const float s = 1 - t; return {s * s * s / 6, (3 * t * t * t - 6 * t * t + 4) / 6, (3 * s * s * s - 6 * s * s + 4) / 6, t * t * t / 6}; }
static std::array<float, 4> Slopes(float t) { const float s = 1 - t; return {-s * s / 2, (3 * t * t - 4 * t) / 2, -(3 * s * s - 4 * s) / 2, t * t / 2}; }

/** Above 0 on land, below 0 in the sea. */
static float Shore(const PaintedTile &t, float u, float v, const std::array<float, 4> &wu, const std::array<float, 4> &wv)
{
	return Spline(t.land, wu, wv) - 0.42f + 0.17f * Noise((t.x + u) * 1.7f, (t.y + v) * 1.7f, 41) + 0.05f * Noise((t.x + u) * 6, (t.y + v) * 6, 42);
}

static Vec GroundAt(const PaintedTile &t, float u, float v, int px, int py, int zoom)
{
	const auto wu = Weights(u), wv = Weights(v);
	const float wx = t.x + u, wy = t.y + v;
	const float land = Spline(t.land, wu, wv);
	const float shore = land > 0.999f ? 1.0f : land < 0.001f ? -1.0f : Shore(t, u, v, wu, wv);

	if (shore < 0) {
		const float wide = Spline(t.wide, wu, wv);
		const float sx = static_cast<float>(px << zoom), sy = static_cast<float>(py << zoom);
		const float swell = Noise(sx / 190 + sy / 300, sy / 46, 51) * 0.5f + Noise(sx / 70 - sy / 120, sy / 17, 52) * 0.35f + Noise(sx / 26 + sy / 60, sy / 7, 53) * 0.3f;
		Vec c = Mix(Vec{11, 37, 66}, Vec{24, 80, 104}, wide * 1.5f);
		if (land >= 0.001f) c = Mix(c, Vec{62, 120, 118}, Step(-0.34f, 0.0f, shore) * 0.75f);
		c = c * (1 + swell * 0.3f);
		const float glint = Step(0.62f, 0.95f, swell);
		c = Mix(c, Vec{120, 160, 180}, glint * 0.5f);
		/* Foam along the shore, broken into pieces. */
		if (shore > -0.5f) {
			const float n = Fractal(wx * 9, wy * 9, 54);
			const float edge = Step(-0.085f - n * 0.07f, -0.015f, shore);
			const float line = Step(0.03f, 0.0f, std::abs(shore + 0.15f + n * 0.05f)) * Step(-0.05f, 0.25f, n);
			c = Mix(c, Vec{226, 234, 232}, std::max(edge * (0.55f + 0.45f * Noise(wx * 40, wy * 40, 55)), line * 0.55f));
		}
		return c;
	}

	Vec c = GrassAt(px, py, zoom);
	const float grain = Fractal(wx * 5, wy * 5, 61);
	const float soil = Spline(t.soil, wu, wv) * 0.9f + 0.5f * Noise(wx * 1.3f, wy * 1.3f, 62) + 0.3f * grain;
	float bare = Step(0.5f, 0.72f, soil);
	if (shore < 0.5f) bare = std::max(bare, 1 - Step(0.16f, 0.30f, shore + grain * 0.12f));
	if (bare > 0) {
		Vec s = GetSoil().Get(px, py, zoom);
		if (shore < 0.1f) s = s * (0.62f + 3.8f * std::max(shore, 0.0f)); // Wet.
		c = Mix(c, s, bare);
	}
	/* The sun is on the right. */
	const auto du = Slopes(u), dv = Slopes(v);
	const float right = Spline(t.height, wu, dv) - Spline(t.height, du, wv);
	const float down = Spline(t.height, wu, dv) + Spline(t.height, du, wv);
	return c * Clamp(1 - right * 0.5f + down * 0.12f, 0.5f, 1.5f);
}

struct Stone { float x, y, size; uint32_t seed; float wet; };

void PaintBuffer::Paint(const DrawPixelInfo &dpi, const std::vector<PaintedTile> &tiles)
{
	const int zoom = to_underlying(dpi.zoom);
	const int left = UnScaleByZoomLower(dpi.left, dpi.zoom), top = UnScaleByZoomLower(dpi.top, dpi.zoom);
	this->width = UnScaleByZoom(dpi.width, dpi.zoom);
	this->height = UnScaleByZoom(dpi.height, dpi.zoom);
	this->pixels.assign(static_cast<size_t>(this->width) * this->height, Colour(0, 0, 0, 0));
	const float scale = 1.0f / (1 << zoom);
	std::vector<Stone> stones;

	for (const PaintedTile &t : tiles) {
		std::array<float, 4> x, y;
		for (int i = 0; i < 4; i++) { x[i] = t.corners[i].x * scale - left; y[i] = t.corners[i].y * scale - top; }
		static constexpr int TRIANGLES[2][2][3] = {{{0, 1, 3}, {0, 3, 2}}, {{0, 1, 2}, {3, 2, 1}}};
		for (const auto &tri : TRIANGLES[t.split]) {
			const int a = tri[0], b = tri[1], c = tri[2];
			const float det = (x[b] - x[a]) * (y[c] - y[a]) - (x[c] - x[a]) * (y[b] - y[a]);
			if (std::abs(det) < 0.01f) continue;
			const int y0 = std::max(0, static_cast<int>(std::floor(std::min({y[a], y[b], y[c]})))), y1 = std::min(this->height - 1, static_cast<int>(std::ceil(std::max({y[a], y[b], y[c]}))));
			const int x0 = std::max(0, static_cast<int>(std::floor(std::min({x[a], x[b], x[c]})))), x1 = std::min(this->width - 1, static_cast<int>(std::ceil(std::max({x[a], x[b], x[c]}))));
			for (int py = y0; py <= y1; py++) for (int px = x0; px <= x1; px++) {
				const float dx = px + 0.5f - x[a], dy = py + 0.5f - y[a];
				const float p = (dx * (y[c] - y[a]) - (x[c] - x[a]) * dy) / det, q = ((x[b] - x[a]) * dy - dx * (y[b] - y[a])) / det;
				if (p < -0.0005f || q < -0.0005f || p + q > 1.0005f) continue;
				auto at = [&](int bit) { const float ca = (a >> bit) & 1, cb = (b >> bit) & 1, cc = (c >> bit) & 1; return Clamp(ca + (cb - ca) * p + (cc - ca) * q, 0.0f, 1.0f); };
				this->pixels[static_cast<size_t>(py) * this->width + px] = ToColour(GroundAt(t, at(0), at(1), left + px, top + py, zoom));
			}
		}

		/* Stones along the shore. */
		const float mid = Spline(t.land, Weights(0.5f), Weights(0.5f));
		if (!t.rocky && (mid <= 0.0f || mid >= 1.0f)) continue;
		constexpr int CELLS = 9;
		for (int i = 0; i < CELLS; i++) for (int j = 0; j < CELLS; j++) {
			const int gx = t.x * CELLS + i, gy = t.y * CELLS + j;
			const float u = (i + Rnd(gx, gy, 71)) / CELLS, v = (j + Rnd(gx, gy, 72)) / CELLS;
			const float s = Shore(t, u, v, Weights(u), Weights(v));
			const float cluster = Noise((t.x + u) * 2.3f, (t.y + v) * 2.3f, 73);
			const bool shore = s > -0.07f && s < 0.13f && Rnd(gx, gy, 74) < 0.72f + cluster * 0.45f;
			const bool field = t.rocky && Rnd(gx, gy, 74) < (t.reef ? std::max(0.0f, cluster) * 0.9f : 0.25f);
			if (!shore && !field) continue;
			const float r = Rnd(gx, gy, 75);
			const float h = [&] { /* Height of the surface. */
				const float n = t.corners[0].y, w = t.corners[1].y, e = t.corners[2].y, so = t.corners[3].y;
				if (t.split == 0) return u >= v ? n + (w - n) * u + (so - w) * v : n + (e - n) * v + (so - e) * u;
				return u + v <= 1 ? n + (w - n) * u + (e - n) * v : so + (w - so) * (1 - v) + (e - so) * (1 - u);
			}();
			const float sx = t.corners[0].x + (t.corners[1].x - t.corners[0].x) * u + (t.corners[2].x - t.corners[0].x) * v;
			stones.push_back({sx, h, 6 + 13 * r * r + (field ? 4 : 0), Hash(gx, gy, 76), t.reef ? 1.0f : 1 - Step(-0.03f, 0.02f, s)});
		}
	}

	std::ranges::sort(stones, [](const Stone &a, const Stone &b) { return std::tie(a.y, a.x) < std::tie(b.y, b.x); });
	for (const Stone &s : stones) {
		const float cx = s.x * scale - left, cy = s.y * scale - top, size = s.size * scale;
		const int seed = static_cast<int>(s.seed & 0xFFFF);
		const float flat = 0.68f + 0.2f * Rnd(seed, 1, 81), a1 = Rnd(seed, 2, 81) * 6.28f, a2 = Rnd(seed, 3, 81) * 6.28f;
		const Vec base = Mix(Mix(Vec{150, 132, 112}, Vec{176, 168, 154}, Rnd(seed, 4, 81)), Vec{104, 92, 80}, Rnd(seed, 5, 81) * 0.5f);
		for (int pass = 0; pass < 2; pass++) {
			for (int py = std::max(0, static_cast<int>(cy - size * 1.6f)); py <= std::min(this->height - 1, static_cast<int>(cy + size * 1.2f)); py++) {
				for (int px = std::max(0, static_cast<int>(cx - size * 2.2f)); px <= std::min(this->width - 1, static_cast<int>(cx + size * 1.5f)); px++) {
					Colour &dst = this->pixels[static_cast<size_t>(py) * this->width + px];
					if (dst.a == 0) continue;
					float ux = (px + 0.5f - cx) / size, uy = (py + 0.5f - cy) / size;
					if (pass == 0) {
						const float d = std::hypot((ux + 0.55f) / 1.25f, (uy - 0.22f) / 0.6f);
						if (d < 1) dst = ToColour(Vec{float(dst.r), float(dst.g), float(dst.b)} * (1 - 0.5f * Step(1.0f, 0.5f, d)));
						continue;
					}
					uy = (uy + 0.3f) / flat;
					const float angle = std::atan2(uy, ux);
					const float edge = 1 + 0.10f * std::sin(angle * 3 + a1) + 0.07f * std::sin(angle * 5 + a2);
					const float d = std::hypot(ux, uy) / edge;
					if (d >= 1) continue;
					/* Planes of a broken stone: the normal is rounded to a few directions. */
					const float f = 1.9f;
					const float nx = ux + 0.38f * Noise(ux * f + seed % 97, uy * f, 82), ny = uy + 0.38f * Noise(ux * f, uy * f + seed % 89, 83);
					const float qx = std::round(nx * 2.2f) / 2.2f * 0.6f + nx * 0.4f, qy = std::round(ny * 2.2f) / 2.2f * 0.6f + ny * 0.4f;
					const float nz = std::sqrt(std::max(0.05f, 1 - qx * qx - qy * qy));
					float light = 0.34f + 0.74f * std::max(0.0f, qx * 0.52f - qy * 0.58f + nz * 0.52f);
					light *= 1 + 0.16f * Noise(px / scale * 0.0f + ux * 9, uy * 9 + seed % 83, 84);
					if (uy > 0.55f) light *= 1 - (uy - 0.55f) * 0.9f;
					Vec c = base * light;
					if (s.wet > 0 && uy > 0.45f) c = Mix(c, Vec{222, 230, 228}, s.wet * Step(0.5f, 0.95f, uy) * 0.8f);
					const float cover = Step(1.0f, 1.0f - 1.3f / std::max(size, 1.3f), d);
					dst = ToColour(Mix(Vec{float(dst.r), float(dst.g), float(dst.b)}, c, cover));
				}
			}
		}
	}
}
