/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file viewport_shading.cpp Cast shadows, ground texture and colour grading which are added to the drawn map.
 *
 * The artwork only has the shading of each object itself. Here the objects are tied to the ground they stand on:
 *  - Every object casts a shadow, derived from the outline of its sprite. Shadows are collected in a buffer
 *    first, so that overlapping ones do not add up, and darken the ground before the objects are drawn.
 *  - Grass varies in brightness and hue over distances unrelated to tiles, which hides the repeating tile.
 *  - Finally the colours of the map are given more contrast and deeper greens.
 * All of it works on the drawn pixels, so it does not depend on the base set or NewGRFs.
 */

#include "stdafx.h"
#include "viewport_shading.h"
#include "blitter/factory.hpp"
#include "core/math_func.hpp"
#include "settings_type.h"
#include "spritecache.h"
#include "spriteloader/spriteloader.hpp"
#include "zoom_func.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "3rdparty/robin_hood/robin_hood.h"

#include "safeguards.h"

/* In the artwork the sun shines from the right, as the walls facing that side are the brightest. */
static constexpr float SHADOW_LEFT = 0.55f;  ///< How far left the shadow of a point falls, per unit of its height.
static constexpr float SHADOW_DOWN = 0.12f;  ///< How far down on the screen it falls, per unit of its height.
static constexpr int SHADOW_STRENGTH = 144;  ///< Part of the brightness which a full shadow takes away, out of 256.

/** Shadows are soft, so there is no use for the closest zoom level. */
static ZoomLevel GetShadowZoom(ZoomLevel zoom)
{
	return std::max(zoom, ZoomLevel::In2x);
}

/**
 * Derive the shadow on the ground from the outline of a sprite.
 *
 * A sprite has no depth, so this assumes that the object is a box whose sides are along the axes of the map and whose
 * lowest edges are the lower border of the outline. That is right for buildings, and close enough for the rest.
 * @param solid Which pixels of the sprite are not see-through.
 * @param width Width of the sprite.
 * @param height Height of the sprite.
 * @param x_offs Horizontal offset of the sprite.
 * @param y_offs Vertical offset of the sprite.
 * @param zoom Zoom level at which the above are measured.
 * @return The shadow; it has no size when the sprite is empty.
 */
SpriteShadow MakeSpriteShadow(const std::vector<bool> &solid, int width, int height, int x_offs, int y_offs, ZoomLevel zoom)
{
	SpriteShadow result;

	constexpr float NONE = std::numeric_limits<float>::lowest();
	std::vector<float> base(width, NONE); // Where a wall in this column meets the ground.
	std::vector<int> highest(width, height);
	int left = width, right = -1;
	float lowest = NONE;
	for (int x = 0; x < width; x++) {
		for (int y = 0; y < height; y++) {
			if (!solid[static_cast<size_t>(y) * width + x]) continue;
			highest[x] = std::min(highest[x], y);
			base[x] = static_cast<float>(y);
		}
		if (base[x] == NONE) continue;
		left = std::min(left, x);
		right = x;
		lowest = std::max(lowest, base[x]);
	}
	if (right < left) return result;

	/* The front corner is the middle of the lowest columns. */
	int front_first = right, front_last = left;
	for (int x = left; x <= right; x++) {
		if (base[x] < lowest) continue;
		front_first = std::min(front_first, x);
		front_last = std::max(front_last, x);
	}
	const int front = (front_first + front_last) / 2;

	/* From there the lower border of a box rises by half a pixel per pixel; what is higher hangs over the ground. */
	for (int x = left + 1; x <= right; x++) base[x] = std::max(base[x], base[x - 1] - 0.5f);
	for (int x = right - 1; x >= left; x--) base[x] = std::max(base[x], base[x + 1] - 0.5f);

	/* Of the pixels in a column the topmost ones are the roof, of which the rear part is not higher but further back. */
	const int depth = std::min(front - left, right - front) + 1;
	float box_height = 0;
	for (int x = left; x <= right; x++) {
		if (highest[x] == height) continue;
		const float roof = static_cast<float>(std::min({depth, x - left + 1, right - x + 1}));
		box_height = std::max(box_height, base[x] - highest[x] + 1 - roof);
	}
	box_height = std::min(box_height, UnScaleByZoom(MAX_SHADOW_LENGTH, zoom) / SHADOW_LEFT);

	const int blur = zoom <= ZoomLevel::In2x ? 2 : (zoom == ZoomLevel::Normal ? 1 : 0);
	const int pad = blur + 1;
	const int extra_left = static_cast<int>(std::ceil(box_height * SHADOW_LEFT));
	const int extra_down = static_cast<int>(std::ceil(box_height * SHADOW_DOWN));
	result.left = x_offs + left - extra_left - pad;
	result.top = y_offs - pad;
	result.width = right - left + 1 + extra_left + 2 * pad;
	result.height = height + extra_down + 2 * pad + 1;
	result.cover.resize(static_cast<size_t>(result.width) * result.height);

	for (int y = 0; y < height; y++) {
		for (int x = left; x <= right; x++) {
			if (!solid[static_cast<size_t>(y) * width + x]) continue;
			const float above = std::max(0.0f, base[x] - y);
			const float high = std::min(above, box_height);
			const float back = above - high;
			const int sx = static_cast<int>(x - left + extra_left - high * SHADOW_LEFT) + pad;
			const int sy = static_cast<int>(base[x] - back + high * SHADOW_DOWN) + pad;
			if (!IsInsideMM(sx, 0, result.width) || !IsInsideMM(sy, 0, result.height)) continue;
			result.cover[static_cast<size_t>(sy) * result.width + sx] = 255;
			/* Rounding may leave gaps between the lines which neighbouring columns cast. */
			if (sy + 1 < result.height) result.cover[static_cast<size_t>(sy + 1) * result.width + sx] = 255;
		}
	}

	/* Soften the edges. */
	std::vector<uint8_t> line(std::max(result.width, result.height));
	auto soften = [&](size_t start, size_t step, int length) {
		for (int i = 0; i < length; i++) line[i] = result.cover[start + i * step];
		for (int i = 0; i < length; i++) {
			int sum = 0;
			for (int d = -blur; d <= blur; d++) {
				if (IsInsideMM(i + d, 0, length)) sum += line[i + d];
			}
			result.cover[start + i * step] = static_cast<uint8_t>(sum / (2 * blur + 1));
		}
	};
	if (blur > 0) {
		for (int y = 0; y < result.height; y++) soften(static_cast<size_t>(y) * result.width, 1, result.width);
		for (int x = 0; x < result.width; x++) soften(x, result.width, result.height);
	}
	return result;
}

/** Makes the shadow of a sprite instead of encoding its pixels. */
class ShadowEncoder : public SpriteEncoder {
	ZoomLevel zoom;

public:
	SpriteShadow shadow;

	explicit ShadowEncoder(ZoomLevel zoom) : zoom(zoom) { this->SetIs32BppSupported(true); }

	Sprite *Encode(SpriteType, const SpriteLoader::SpriteCollection &sprite, SpriteAllocator &allocator) override
	{
		const SpriteLoader::Sprite &source = sprite[this->zoom];
		if (source.data != nullptr) {
			std::vector<bool> solid(static_cast<size_t>(source.width) * source.height);
			for (size_t i = 0; i < solid.size(); i++) solid[i] = source.data[i].a >= 160;
			this->shadow = MakeSpriteShadow(solid, source.width, source.height, source.x_offs, source.y_offs, this->zoom);
		}
		Sprite *dummy = allocator.Allocate<Sprite>(sizeof(Sprite));
		*dummy = {};
		return dummy;
	}
};

static robin_hood::unordered_map<uint64_t, std::shared_ptr<const SpriteShadow>> _sprite_shadows; ///< Shadows which were made before.
static size_t _sprite_shadows_size = 0; ///< Number of cells in #_sprite_shadows.
static constexpr size_t MAX_SPRITE_SHADOWS_SIZE = 64 * 1024 * 1024; ///< Start over when there are more cells than this.

/**
 * Get the shadow of a sprite. Only for use in the main thread.
 * @param sprite The sprite.
 * @param zoom Zoom level to get the shadow for, which must be one with sprites.
 */
std::shared_ptr<const SpriteShadow> GetSpriteShadow(SpriteID sprite, ZoomLevel zoom)
{
	auto &entry = _sprite_shadows[static_cast<uint64_t>(sprite) << 8 | to_underlying(zoom)];
	if (entry != nullptr) return entry;

	ShadowEncoder encoder(zoom);
	UniquePtrSpriteAllocator allocator;
	GetRawSprite(sprite, SpriteType::Normal, LowZoomLevels{zoom}, &allocator, &encoder);
	entry = std::make_shared<const SpriteShadow>(std::move(encoder.shadow));
	_sprite_shadows_size += entry->cover.size();
	if (_sprite_shadows_size > MAX_SPRITE_SHADOWS_SIZE) {
		auto keep = entry;
		ClearSpriteShadows();
		return keep;
	}
	return entry;
}

/** Forget all shadows, because the sprites have changed. */
void ClearSpriteShadows()
{
	_sprite_shadows.clear();
	_sprite_shadows_size = 0;
}

bool IsViewportShadingEnabled()
{
	return _settings_client.gui.viewport_shading && BlitterFactory::GetCurrentBlitter()->GetScreenDepth() == 32;
}

/** Repeating smooth noise, for variations in the grass. */
class GrassNoise {
public:
	static constexpr int SIZE = 512; ///< Width and height; a power of two.
	std::array<int8_t, SIZE * SIZE> light; ///< Changes in brightness over some distance.
	std::array<int8_t, SIZE * SIZE> hue;   ///< Changes in hue over some distance.
	std::array<int8_t, SIZE * SIZE> grain; ///< Changes in brightness from pixel to pixel.

	GrassNoise()
	{
		for (int y = 0; y < SIZE; y++) {
			for (int x = 0; x < SIZE; x++) {
				const size_t i = static_cast<size_t>(y) * SIZE + x;
				this->light[i] = ToByte(0.45f * Smooth(x, y, 64, 1) + 0.35f * Smooth(x, y, 16, 2) + 0.35f * Smooth(x, y, 8, 3));
				this->hue[i] = ToByte(0.6f * Smooth(x, y, 32, 4) + 0.5f * Smooth(x, y, 8, 5));
				/* Blades of grass are higher than wide. */
				this->grain[i] = ToByte(0.6f * Random(x, y / 2, 6) + 0.5f * Smooth(x, y, 4, 7));
			}
		}
	}

private:
	static int8_t ToByte(float value) { return static_cast<int8_t>(Clamp(value, -1.0f, 1.0f) * 127); }

	/** A fixed random value from -1 to 1. */
	static float Random(int x, int y, uint32_t seed)
	{
		uint32_t hash = static_cast<uint32_t>(x) * 0x9E3779B1U ^ static_cast<uint32_t>(y) * 0xC2B2AE3DU ^ seed * 0x27D4EB2FU;
		hash = (hash ^ (hash >> 15)) * 0x85EBCA77U;
		hash = (hash ^ (hash >> 13)) * 0xC2B2AE3DU;
		return static_cast<float>((hash >> 16) & 0xFFFF) / 32767.5f - 1.0f;
	}

	/** Random values at some distance from each other, with a smooth change in between. */
	static float Smooth(int x, int y, int distance, uint32_t seed)
	{
		const int count = SIZE / distance;
		const int cx = x / distance, cy = y / distance;
		float fx = static_cast<float>(x % distance) / distance, fy = static_cast<float>(y % distance) / distance;
		fx = fx * fx * (3 - 2 * fx);
		fy = fy * fy * (3 - 2 * fy);
		const int nx = (cx + 1) % count, ny = (cy + 1) % count;
		return (Random(cx, cy, seed) * (1 - fx) + Random(nx, cy, seed) * fx) * (1 - fy) +
				(Random(cx, ny, seed) * (1 - fx) + Random(nx, ny, seed) * fx) * fy;
	}
};

static const GrassNoise &GetGrassNoise()
{
	static const GrassNoise noise;
	return noise;
}

/** Multiply a channel, where 256 is no change. */
static inline uint ScaleChannel(uint value, int factor)
{
	return std::min<uint>(value * factor >> 8, 255);
}

/** Adds the shadows and the texture of the grass to pixels of the ground. */
class GroundFilter : public PixelFilter {
	const ViewportShading &shading;
	const bool lowest; ///< Whether to use the painted ground.
	const GrassNoise &noise = GetGrassNoise();
	ZoomLevel zoom;
	int left; ///< Left edge in pixels of the map.
	int top;  ///< Top edge in pixels of the map.

public:
	/**
	 * Prepare to shade an area.
	 * @param shading The shading of the area.
	 * @param dpi The area.
	 * @param lowest Whether this is the ground below all other sprites, which may have been painted.
	 */
	GroundFilter(const ViewportShading &shading, const DrawPixelInfo &dpi, bool lowest = false) :
		shading(shading), lowest(lowest && shading.painted.IsPainted()), zoom(dpi.zoom), left(UnScaleByZoomLower(dpi.left, dpi.zoom)), top(UnScaleByZoomLower(dpi.top, dpi.zoom)) {}

	/** Move the start of the rows. */
	void Offset(int x, int y)
	{
		this->left += x;
		this->top += y;
	}

	void FilterRow(Colour *pixels, int y, int width) const override
	{
		const int py = this->top + y;

		/* The cells are as large as the pixels, or two pixels wide and high. Then blend the four nearest. */
		const bool fine = this->zoom < this->shading.cell_zoom;
		const int cell_y = (fine ? (py - 1) >> 1 : py) - this->shading.cell_top;
		const uint8_t *row = this->shading.cover.data() + static_cast<size_t>(cell_y) * this->shading.cell_width;
		const uint8_t *next_row = row + this->shading.cell_width;
		const int weight_y = fine && (py & 1) == 0 ? 3 : 1; // Out of four, for the next row.

		/* The noise is twice as high as wide, because the map is seen at an angle. */
		constexpr int MASK = GrassNoise::SIZE - 1;
		const int noise_shift = 4 - to_underlying(this->zoom);
		auto coarse = [noise_shift](int value) { return noise_shift >= 0 ? value >> noise_shift : value << -noise_shift; };
		const size_t noise_row = static_cast<size_t>(coarse(py * 2) & MASK) * GrassNoise::SIZE;
		const size_t grain_row = static_cast<size_t>(py & MASK) * GrassNoise::SIZE;

		const Colour *painted = this->lowest ? this->shading.painted.GetRow(y) : nullptr;
		for (int x = 0; x < width; x++) {
			const int px = this->left + x;
			int shadow;
			if (fine) {
				const int cell_x = ((px - 1) >> 1) - this->shading.cell_left;
				const int weight_x = (px & 1) == 0 ? 3 : 1;
				shadow = ((row[cell_x] * (4 - weight_x) + row[cell_x + 1] * weight_x) * (4 - weight_y) +
						(next_row[cell_x] * (4 - weight_x) + next_row[cell_x + 1] * weight_x) * weight_y) >> 4;
			} else {
				shadow = row[px - this->shading.cell_left];
			}

			Colour c = pixels[x];
			bool done = false; // Whether the pixel has its final colour, apart from the shadow.
			if (this->shading.paint_ground) {
				const Colour paint = painted != nullptr ? painted[x] : Colour(0, 0, 0, 0);
				if (paint.a > PaintedGround::ART) {
					c = Colour(paint.r, paint.g, paint.b);
					done = true;
				} else if (const int grass = Clamp((c.g - std::max(c.r, c.b) - 4) * 16, 0, 256); grass > 0 && paint.a != PaintedGround::ART) {
					/* Grass along roads and around houses, which is part of their sprites. */
					const Colour g = GetGrassColour(px, py, this->zoom);
					c = Colour((c.r * (256 - grass) + g.r * grass) >> 8, (c.g * (256 - grass) + g.g * grass) >> 8, (c.b * (256 - grass) + g.b * grass) >> 8);
					done = true;
				}
			}
			int red = 256, green = 256, blue = 256;
			const int grass = done ? 0 : Clamp((c.g - std::max(c.r, c.b)) * 10, 0, 256);
			const int water = done ? 0 : Clamp((std::min(c.b - c.g, c.g - c.r) - 8) * 12, 0, 256);
			if (grass > 0) {
				/* Sunlit grass is more yellow than most base sets draw it. */
				const size_t i = noise_row + (coarse(px) & MASK);
				const int light = (this->noise.light[i] * 40 + this->noise.grain[grain_row + (px & MASK)] * 44) >> 7;
				const int hue = (this->noise.hue[i] * 30) >> 7;
				/* Only up to a share of the green, or slopes in full sun would turn yellow. */
				const int warm = std::max(0, c.g * 198 - c.r * 256) * 3 / (4 * std::max<int>(c.r, 1));
				red += (44 + warm + light + hue) * grass >> 8;
				green += (44 + light) * grass >> 8;
				blue += (90 + light - hue) * grass >> 8;
			} else if (water > 0) {
				/* Deep water, with long swells. */
				const size_t i = noise_row + (coarse(px) & MASK);
				const int light = (this->noise.light[i] * 24 + this->noise.hue[i] * 16) >> 7;
				red += (light - 100) * water >> 8;
				green += (light - 70) * water >> 8;
				blue += (light - 92) * water >> 8;
			}
			if (shadow > 0) {
				/* The sky still lights the shadows, so they are not only darker but also more blue. */
				const int dark = shadow * SHADOW_STRENGTH >> 8;
				red = red * (256 - dark) >> 8;
				green = green * (256 - dark) >> 8;
				blue = blue * (256 - dark * 3 / 4) >> 8;
			}
			pixels[x] = Colour(ScaleChannel(c.r, red), ScaleChannel(c.g, green), ScaleChannel(c.b, blue));
		}
	}
};

/** Gives the whole map more contrast and deeper colours. */
class GradeFilter : public PixelFilter {
	std::array<uint8_t, 256> curve; ///< Brightness of a channel after grading.

public:
	GradeFilter()
	{
		for (int i = 0; i < 256; i++) {
			const float value = i / 255.0f;
			const float contrast = value * value * (3 - 2 * value);
			this->curve[i] = static_cast<uint8_t>(Clamp(255 * (value * 0.78f + contrast * 0.22f) + 0.5f, 0.0f, 255.0f));
		}
	}

	void FilterRow(Colour *pixels, int, int width) const override
	{
		for (int x = 0; x < width; x++) {
			const Colour c = pixels[x];
			int r = c.r, g = c.g, b = c.b;
			/* Leaves and grass, which are not as cold in the sun. */
			const int leaf = std::max(0, g - std::max(r, b));
			r += leaf * 40 >> 8;
			b -= leaf * 20 >> 8;
			/* More saturated. */
			const int luma = (r * 77 + g * 150 + b * 29) >> 8;
			r = Clamp(r + ((r - luma) * 24 >> 8), 0, 255);
			g = Clamp(g + ((g - luma) * 24 >> 8), 0, 255);
			b = Clamp(b + ((b - luma) * 24 >> 8), 0, 255);
			pixels[x] = Colour(this->curve[r], this->curve[g], this->curve[b]);
		}
	}
};

/** Prepare for another area, but keep the allocated memory. */
void ViewportShading::Clear()
{
	this->active = false;
	this->shadows.clear();
	this->raised.clear();
	this->painted.Clear();
}

/**
 * Add the shadow of a sprite. Only for use in the main thread.
 * @param dpi The area being drawn.
 * @param sprite The sprite.
 * @param x Horizontal position of the sprite in viewport coordinates.
 * @param y Vertical position of the sprite in viewport coordinates.
 * @param drop How high the sprite is above the ground, in viewport coordinates.
 */
void ViewportShading::AddSprite(const DrawPixelInfo &dpi, SpriteID sprite, int x, int y, int drop)
{
	const ZoomLevel zoom = GetShadowZoom(dpi.zoom);
	auto shadow = GetSpriteShadow(sprite, zoom);
	if (shadow->width == 0) return;

	const int left = UnScaleByZoomLower(x - static_cast<int>(drop * SHADOW_LEFT), zoom) + shadow->left;
	const int top = UnScaleByZoomLower(y + drop + static_cast<int>(drop * SHADOW_DOWN), zoom) + shadow->top;
	/* One more cell around the area is used for blending. */
	if (left > UnScaleByZoomLower(dpi.left + dpi.width, zoom) + 1 || left + shadow->width < UnScaleByZoomLower(dpi.left, zoom) - 1) return;
	if (top > UnScaleByZoomLower(dpi.top + dpi.height, zoom) + 1 || top + shadow->height < UnScaleByZoomLower(dpi.top, zoom) - 1) return;
	this->shadows.push_back({std::move(shadow), left, top});
}

/**
 * Add the top of a foundation, which is not part of the ground below all other sprites.
 * @param parent Index of the parent sprite of the foundation.
 * @param corners Corners in viewport coordinates, in the order top, right, bottom, left.
 */
void ViewportShading::AddRaisedGround(size_t parent, const std::array<Point, 4> &corners)
{
	this->raised.push_back({parent, corners});
}

/** Shade the ground, when everything which lies flat on it has been drawn and nothing which stands on it. */
void ViewportShading::DrawGround(const DrawPixelInfo &dpi)
{
	this->cell_zoom = GetShadowZoom(dpi.zoom);
	this->cell_left = UnScaleByZoomLower(dpi.left, this->cell_zoom) - 1;
	this->cell_top = UnScaleByZoomLower(dpi.top, this->cell_zoom) - 1;
	this->cell_width = UnScaleByZoom(dpi.width, this->cell_zoom) + 3;
	this->cell_height = UnScaleByZoom(dpi.height, this->cell_zoom) + 3;
	this->cover.assign(static_cast<size_t>(this->cell_width) * this->cell_height, 0);

	for (const PlacedShadow &placed : this->shadows) {
		const SpriteShadow &shadow = *placed.shadow;
		const int first_x = std::max(placed.left, this->cell_left), last_x = std::min(placed.left + shadow.width, this->cell_left + this->cell_width);
		const int first_y = std::max(placed.top, this->cell_top), last_y = std::min(placed.top + shadow.height, this->cell_top + this->cell_height);
		for (int y = first_y; y < last_y; y++) {
			const uint8_t *src = shadow.cover.data() + static_cast<size_t>(y - placed.top) * shadow.width - placed.left;
			uint8_t *dst = this->cover.data() + static_cast<size_t>(y - this->cell_top) * this->cell_width - this->cell_left;
			for (int x = first_x; x < last_x; x++) dst[x] = std::max(dst[x], src[x]);
		}
	}

	if (this->paint_ground) this->painted.Paint(dpi);

	Blitter *blitter = BlitterFactory::GetCurrentBlitter();
	const int width = UnScaleByZoom(dpi.width, dpi.zoom), height = UnScaleByZoom(dpi.height, dpi.zoom);
	blitter->FilterRect(dpi.dst_ptr, width, height, GroundFilter(*this, dpi, true));

	/* The sun on the waves, in the colours which change all the time. */
	if (!this->painted.IsPainted() || dpi.zoom > ZoomLevel::Out2x || blitter->UsePaletteAnimation() == Blitter::PaletteAnimation::None) return;
	static constexpr uint8_t PC_GLITTER_WATER = 0xFA; ///< The first of five colours.
	const int left = UnScaleByZoomLower(dpi.left, dpi.zoom), top = UnScaleByZoomLower(dpi.top, dpi.zoom);
	for (int y = 0; y < height; y++) {
		const Colour *row = this->painted.GetRow(y);
		for (int x = 0; x < width; x++) {
			if (row[x].a != PaintedGround::GLITTER) continue;
			/* Neighbouring pixels glitter together. */
			const int cell_x = ScaleByZoom(left + x, dpi.zoom) >> 5, cell_y = ScaleByZoom(top + y, dpi.zoom) >> 4;
			blitter->SetPixel(dpi.dst_ptr, x, y, PixelColour(PC_GLITTER_WATER + ((cell_x * 7 + cell_y * 3) % 5 + 5) % 5));
		}
	}
}

/**
 * Shade the ground on top of a foundation, just after it has been drawn.
 * @param dpi The area being drawn, which may be a part of the one given to DrawGround.
 * @param parent Index of the parent sprite of the foundation.
 */
void ViewportShading::DrawRaisedGround(const DrawPixelInfo &dpi, size_t parent) const
{
	const auto found = std::ranges::lower_bound(this->raised, parent, {}, &RaisedGround::parent);
	if (found == this->raised.end() || found->parent != parent) return;

	Blitter *blitter = BlitterFactory::GetCurrentBlitter();
	const int width = UnScaleByZoom(dpi.width, dpi.zoom), height = UnScaleByZoom(dpi.height, dpi.zoom);
	std::array<Point, 4> corners;
	int first_y = height, last_y = 0;
	for (size_t i = 0; i < corners.size(); i++) {
		corners[i] = {UnScaleByZoomLower(found->corners[i].x - dpi.left, dpi.zoom), UnScaleByZoomLower(found->corners[i].y - dpi.top, dpi.zoom)};
		first_y = std::min(first_y, corners[i].y);
		last_y = std::max(last_y, corners[i].y);
	}
	for (int y = std::max(first_y, 0); y < std::min(last_y, height); y++) {
		int first_x = width, last_x = 0;
		for (size_t i = 0; i < corners.size(); i++) {
			const Point &a = corners[i];
			const Point &b = corners[(i + 1) % corners.size()];
			if (y < std::min(a.y, b.y) || y > std::max(a.y, b.y)) continue;
			for (const int x : {a.y == b.y ? a.x : a.x + (b.x - a.x) * (y - a.y) / (b.y - a.y), a.y == b.y ? b.x : a.x + (b.x - a.x) * (y - a.y) / (b.y - a.y)}) {
				first_x = std::min(first_x, x);
				last_x = std::max(last_x, x);
			}
		}
		first_x = std::max(first_x, 0);
		last_x = std::min(last_x, width);
		if (first_x >= last_x) continue;
		GroundFilter filter(*this, dpi);
		filter.Offset(first_x, y);
		blitter->FilterRect(blitter->MoveTo(dpi.dst_ptr, first_x, y), last_x - first_x, 1, filter);
	}
}

/** Adjust the colours, when all sprites have been drawn. */
void ViewportShading::Grade(const DrawPixelInfo &dpi) const
{
	static const GradeFilter filter;
	BlitterFactory::GetCurrentBlitter()->FilterRect(dpi.dst_ptr, UnScaleByZoom(dpi.width, dpi.zoom), UnScaleByZoom(dpi.height, dpi.zoom), filter);
}
