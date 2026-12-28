/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file sprite_smoothing.cpp Enlarging of sprites which lack artwork for the closer zoom levels. */

#include "stdafx.h"
#include "sprite_smoothing.h"
#include "core/math_func.hpp"
#include "gfx_type.h"
#include "palette_func.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "safeguards.h"

/** Colour of a source pixel, as it is shown without recolouring. */
struct SmoothingColour {
	float r = 0;
	float g = 0;
	float b = 0;
	float luma = 0;
	float u = 0;
	float v = 0;

	SmoothingColour() = default;

	explicit SmoothingColour(const SpriteLoader::CommonPixel &pixel)
	{
		r = pixel.r;
		g = pixel.g;
		b = pixel.b;
		if (pixel.m != 0) {
			/* The palette gives the hue, and the brightest channel how light it is. */
			const uint8_t rgb_max = std::max({pixel.r, pixel.g, pixel.b});
			const float brightness = rgb_max == 0 ? 1.0f : static_cast<float>(rgb_max) / DEFAULT_BRIGHTNESS;
			const Colour colour = _cur_palette.palette[pixel.m];
			r = std::min(255.0f, colour.r * brightness);
			g = std::min(255.0f, colour.g * brightness);
			b = std::min(255.0f, colour.b * brightness);
		}
		luma = 0.299f * r + 0.587f * g + 0.114f * b;
		u = 0.5f * b - 0.169f * r - 0.331f * g;
		v = 0.5f * r - 0.419f * g - 0.081f * b;
	}

	static constexpr uint8_t DEFAULT_BRIGHTNESS = 128; ///< Brightness at which the blitters show a palette colour unchanged.
};

/** Pixels of an image, each naming the source pixel it shows. Zero is transparent, n is source pixel n - 1. */
struct SmoothingImage {
	int width;
	int height;
	std::vector<uint32_t> pixels;

	SmoothingImage(int width, int height) : width(width), height(height), pixels(static_cast<size_t>(width) * height) {}

	uint32_t Get(int x, int y) const
	{
		return IsInsideMM(x, 0, this->width) && IsInsideMM(y, 0, this->height) ? this->pixels[static_cast<size_t>(y) * this->width + x] : 0;
	}
};

/**
 * Double the size of an image while following the edges in it, so that stairs become slanted lines.
 * This is the edge test of the xBR family of pixel art filters, without its blending.
 * @param src Image to double.
 * @param colours Colour of every source pixel.
 * @return The enlarged image.
 */
static SmoothingImage DoubleAlongEdges(const SmoothingImage &src, const std::vector<SmoothingColour> &colours)
{
	auto distance = [&](uint32_t a, uint32_t b) -> float {
		if (a == b) return 0;
		if (a == 0 || b == 0) return 160;
		const SmoothingColour &ca = colours[a - 1];
		const SmoothingColour &cb = colours[b - 1];
		const float difference = std::abs(ca.luma - cb.luma) + (std::abs(ca.u - cb.u) + std::abs(ca.v - cb.v)) / 2;
		/* Neighbouring shades of a palette ramp are texture, not an outline to follow. */
		return difference < 20 ? 0 : difference;
	};

	SmoothingImage dest(src.width * 2, src.height * 2);
	for (int y = 0; y < src.height; y++) {
		for (int x = 0; x < src.width; x++) {
			/* Neighbourhood of the pixel. */
			std::array<std::array<uint32_t, 5>, 5> area;
			bool uniform = true;
			const uint32_t centre = src.Get(x, y);
			for (int dy = -2; dy <= 2; dy++) {
				for (int dx = -2; dx <= 2; dx++) {
					area[dy + 2][dx + 2] = src.Get(x + dx, y + dy);
					if (area[dy + 2][dx + 2] != centre) uniform = false;
				}
			}
			auto at = [&](int dx, int dy) { return area[dy + 2][dx + 2]; };
			/* A lone dot, such as a lamp or a flower, has no edge to follow and would only be worn away. */
			bool dot = !uniform;
			for (int dy = -1; dot && dy <= 1; dy++) {
				for (int dx = -1; dx <= 1; dx++) {
					if ((dx != 0 || dy != 0) && distance(centre, at(dx, dy)) == 0) dot = false;
				}
			}

			/* Where two long straight edges meet, the corner is meant to be square. */
			auto is_square_corner = [&](int sx, int sy) {
				for (int i = 0; i <= 2; i++) {
					if (distance(centre, at(-sx * i, 0)) != 0 || distance(centre, at(0, -sy * i)) != 0) return false;
					if (distance(centre, at(-sx * i, sy)) == 0 || distance(centre, at(sx, -sy * i)) == 0) return false;
				}
				return true;
			};

			for (const int sy : {-1, 1}) {
				for (const int sx : {-1, 1}) {
					uint32_t result = centre;
					const uint32_t side = at(sx, 0);
					const uint32_t end = at(0, sy);
					if (!uniform && !dot && distance(centre, side) != 0 && distance(centre, end) != 0) {
						const uint32_t corner = at(sx, sy);
						const float along = distance(centre, at(sx, -sy)) + distance(centre, at(-sx, sy)) +
								distance(corner, at(2 * sx, 0)) + distance(corner, at(0, 2 * sy)) + 4 * distance(end, side);
						const float across = distance(end, at(-sx, 0)) + distance(end, at(sx, 2 * sy)) +
								distance(side, at(2 * sx, sy)) + distance(side, at(0, -sy)) + 4 * distance(centre, corner);
						if (along < across && !is_square_corner(sx, sy)) result = distance(centre, side) <= distance(centre, end) ? side : end;
					}
					dest.pixels[static_cast<size_t>(y * 2 + (sy + 1) / 2) * dest.width + x * 2 + (sx + 1) / 2] = result;
				}
			}
		}
	}
	return dest;
}

/** Is this palette colour replaced by a company colour? */
static bool IsCompanyColourIndex(uint8_t index)
{
	return IsInsideMM(index, 0x50, 0x58) || IsInsideMM(index, 0xC6, 0xCE);
}

/** Colour and coverage which are averaged with those around them. */
struct SmoothingSample {
	float r = 0;     ///< Red of the pixels which are not in a company colour; that colour must not spill over to its neighbours.
	float g = 0;     ///< Green of these pixels.
	float b = 0;     ///< Blue of these pixels.
	float fixed = 0; ///< Share of these pixels.
	float luma = 0;  ///< Lightness of all pixels.
	float cover = 0; ///< Share of the pixels which are not transparent.

	void Add(const SmoothingSample &other, float weight)
	{
		this->r += other.r * weight;
		this->g += other.g * weight;
		this->b += other.b * weight;
		this->fixed += other.fixed * weight;
		this->luma += other.luma * weight;
		this->cover += other.cover * weight;
	}
};

/** Average every sample with its direct neighbours. */
static void Soften(std::vector<SmoothingSample> &samples, int width, int height)
{
	std::vector<SmoothingSample> line(std::max(width, height));
	auto soften_line = [&](size_t start, size_t step, int length) {
		for (int i = 0; i < length; i++) line[i] = samples[start + i * step];
		for (int i = 0; i < length; i++) {
			SmoothingSample sum;
			sum.Add(line[i], 0.5f);
			sum.Add(line[std::max(i - 1, 0)], 0.25f);
			sum.Add(line[std::min(i + 1, length - 1)], 0.25f);
			samples[start + i * step] = sum;
		}
	};
	for (int y = 0; y < height; y++) soften_line(static_cast<size_t>(y) * width, 1, width);
	for (int x = 0; x < width; x++) soften_line(x, width, height);
}

/** Does this sprite cover a tile, so that a gap would show if its outline were rounded? */
static bool IsGroundTileSprite(const SpriteLoader::Sprite &sprite)
{
	return sprite.width == 64 && sprite.x_offs == -31 && sprite.height <= 48;
}

/** Get a fixed pseudo random value from 0 to 1 for a pixel. */
static float GetGrain(size_t index)
{
	uint32_t hash = static_cast<uint32_t>(index) * 0x9E3779B1U;
	hash = (hash ^ (hash >> 15)) * 0x85EBCA77U;
	return static_cast<float>((hash ^ (hash >> 13)) & 0xFF) / 255.0f;
}

/**
 * Enlarge a sprite with smooth outlines and shading instead of with square blocks.
 * Company colours and most other palette colours keep their index and only change in brightness, so they can still be recoloured.
 * @param src Sprite to enlarge.
 * @param dest Sprite to fill; its size is that of \a src doubled \a passes times and its data is allocated.
 * @param passes How often to double the size.
 */
void SmoothEnlargeSprite(const SpriteLoader::Sprite &src, SpriteLoader::Sprite &dest, uint passes)
{
	assert(dest.width == src.width << passes && dest.height == src.height << passes);
	const size_t src_size = static_cast<size_t>(src.width) * src.height;
	std::vector<SmoothingColour> colours;
	colours.reserve(src_size);
	SmoothingImage image(src.width, src.height);
	for (size_t i = 0; i < src_size; i++) {
		colours.emplace_back(src.data[i]);
		if (src.data[i].a != 0) image.pixels[i] = static_cast<uint32_t>(i + 1);
	}
	for (uint i = 0; i < passes; i++) image = DoubleAlongEdges(image, colours);

	const bool keep_outline = IsGroundTileSprite(src);
	std::vector<SmoothingSample> samples(image.pixels.size());
	for (int y = 0; y < image.height; y++) {
		for (int x = 0; x < image.width; x++) {
			const size_t i = static_cast<size_t>(y) * image.width + x;
			if (keep_outline) {
				const uint32_t original = static_cast<uint32_t>((y >> passes) * src.width + (x >> passes));
				if (src.data[original].a == 0) {
					image.pixels[i] = 0;
				} else if (image.pixels[i] == 0) {
					image.pixels[i] = original + 1;
				}
			}
			if (image.pixels[i] == 0) continue;
			const SmoothingColour &colour = colours[image.pixels[i] - 1];
			samples[i].luma = colour.luma;
			samples[i].cover = 1;
			if (!IsCompanyColourIndex(src.data[image.pixels[i] - 1].m)) {
				samples[i].r = colour.r;
				samples[i].g = colour.g;
				samples[i].b = colour.b;
				samples[i].fixed = 1;
			}
		}
	}
	Soften(samples, image.width, image.height);

	for (size_t i = 0; i < samples.size(); i++) {
		SpriteLoader::CommonPixel &pixel = dest.data[i];
		pixel = {};
		if (image.pixels[i] == 0) continue;
		const SpriteLoader::CommonPixel &source = src.data[image.pixels[i] - 1];
		const SmoothingSample &sample = samples[i];
		pixel = source;
		/* Straight borders, where the cover is 3/4, stay opaque; only protruding steps fade. */
		if (!keep_outline) pixel.a = static_cast<uint8_t>(source.a * Clamp((sample.cover - 0.35f) / 0.4f, 0.0f, 1.0f));
		if (source.m >= PALETTE_ANIM_START) continue;

		float luma = sample.luma / sample.cover;
		/* The ground needs some grain to match the texture of artwork made for this zoom level. */
		if (keep_outline) luma *= 0.94f + 0.12f * GetGrain(i);

		/* What the palette index gives with only its brightness adjusted. */
		SmoothingColour shaded;
		SpriteLoader::CommonPixel indexed = pixel;
		if (source.m != 0) {
			const SmoothingColour plain{SpriteLoader::CommonPixel{0, 0, 0, 255, source.m}};
			const float brightness = SmoothingColour::DEFAULT_BRIGHTNESS * luma / std::max(plain.luma, 8.0f);
			indexed.r = indexed.g = indexed.b = static_cast<uint8_t>(Clamp(brightness + 0.5f, 48.0f, 255.0f));
			if (IsCompanyColourIndex(source.m)) {
				pixel = indexed;
				continue;
			}
			shaded = SmoothingColour(indexed);
		}

		const float r = sample.r / sample.fixed;
		const float g = sample.g / sample.fixed;
		const float b = sample.b / sample.fixed;
		const float shade = luma - (0.299f * r + 0.587f * g + 0.114f * b);
		auto to_channel = [shade](float value) { return static_cast<uint8_t>(Clamp(value + shade + 0.5f, 0.0f, 255.0f)); };
		pixel.r = to_channel(r);
		pixel.g = to_channel(g);
		pixel.b = to_channel(b);
		pixel.m = 0;

		/* Prefer the index, as it can be recoloured, except where colours meet and it would have the wrong hue. */
		if (source.m != 0 && std::max({std::abs(shaded.r - pixel.r), std::abs(shaded.g - pixel.g), std::abs(shaded.b - pixel.b)}) <= 24) pixel = indexed;
	}
}
