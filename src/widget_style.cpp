/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file widget_style.cpp Flat look with rounded corners for the basic parts of windows. */

#include "stdafx.h"
#include "widget_style.h"
#include "blitter/factory.hpp"
#include "gfx_func.h"
#include "palette_func.h"
#include "settings_type.h"
#include "zoom_func.h"

#include <cmath>
#include <utility>

#include "safeguards.h"

const WidgetDimensions WidgetDimensions::unscaled_roomy = {
	.imgbtn        = { .left =  6, .top =  6, .right =  6, .bottom =  6},
	.inset         = { .left =  6, .top =  5, .right =  6, .bottom =  5},
	.vscrollbar    = { .left =  5, .top =  6, .right =  5, .bottom =  6},
	.hscrollbar    = { .left =  6, .top =  5, .right =  6, .bottom =  5},
	.bevel         = { .left =  1, .top =  1, .right =  1, .bottom =  1},
	.fullbevel     = { .left =  1, .top =  1, .right =  1, .bottom =  1},
	.framerect     = { .left =  8, .top =  6, .right =  8, .bottom =  6},
	.frametext     = { .left =  8, .top =  8, .right =  8, .bottom =  8},
	.matrix        = { .left =  8, .top =  7, .right =  8, .bottom =  6},
	.shadebox      = { .left =  6, .top =  7, .right =  6, .bottom =  7},
	.stickybox     = { .left =  6, .top =  7, .right =  6, .bottom =  7},
	.debugbox      = { .left =  6, .top =  7, .right =  6, .bottom =  7},
	.defsizebox    = { .left =  6, .top =  7, .right =  6, .bottom =  7},
	.resizebox     = { .left =  3, .top =  3, .right =  3, .bottom =  3},
	.closebox      = { .left =  8, .top =  7, .right =  7, .bottom =  7},
	.captiontext   = { .left =  8, .top =  6, .right =  8, .bottom =  6},
	.dropdowntext  = { .left =  8, .top =  6, .right =  8, .bottom =  6},
	.dropdownlist  = { .left =  2, .top =  3, .right =  2, .bottom =  3},
	.modalpopup    = { .left = 20, .top = 10, .right = 20, .bottom = 10},
	.picker        = { .left =  6, .top =  6, .right =  6, .bottom =  6},
	.sparse        = { .left = 10, .top =  8, .right = 10, .bottom =  8},
	.sparse_resize = { .left = 10, .top =  8, .right = 10, .bottom =  0},
	.vsep_picker   = 4,
	.vsep_normal   = 4,
	.vsep_sparse   = 6,
	.vsep_wide     = 10,
	.hsep_normal   = 4,
	.hsep_wide     = 8,
	.hsep_indent   = 14,
};

/** Radius of the corners of buttons, before scaling. */
static constexpr int BUTTON_RADIUS = 4;

/** Space above and below the content of a row of a list together, before scaling. */
static constexpr int ROW_PADDING = 10;

/** Smallest height of a row of a list, before scaling. */
static constexpr int ROW_MIN_HEIGHT = 26;

/** Whether the mouse is over the widget that is being drawn. */
static bool _hovered = false;

/** Colour of the panel which is behind the widgets being drawn, or Colours::Invalid if that is not known. */
static Colours _panel_colour = Colours::Invalid;

/**
 * Set the colour of the panel which is behind the widgets that are drawn next.
 * @param colour The colour, or Colours::Invalid if there is no panel.
 * @return The previous colour, to be set again once the widgets on the panel are drawn.
 */
Colours SetFlatPanelColour(Colours colour)
{
	return std::exchange(_panel_colour, colour);
}

/**
 * Set whether the mouse is over the button that is drawn next.
 * @param hovered Whether to show the button as being under the mouse.
 * @return The previous state.
 */
bool SetFlatHovered(bool hovered)
{
	return std::exchange(_hovered, hovered);
}

/**
 * Get the colour of the inside of a frame in the flat look.
 * @param colour Colour table to use.
 * @param flags Flags controlling how to draw the frame.
 * @return The colour.
 */
static PixelColour GetFlatFillColour(Colours colour, FrameFlags flags)
{
	const bool lowered = flags.Test(FrameFlag::Lowered);
	if (flags.Test(FrameFlag::Darkened)) return GetColourGradient(colour, Shade::Light);
	if (flags.Test(FrameFlag::Panel)) return GetColourGradient(colour, lowered ? Shade::Lighter : Shade::Light);
	/* A button in another colour than its panel stands out by itself, making that lighter as well would be glaring. */
	if (_panel_colour != Colours::Invalid && _panel_colour != colour) return GetColourGradient(colour, lowered || _hovered ? Shade::Lighter : Shade::Light);
	return GetColourGradient(colour, lowered || _hovered ? Shade::Lightest : Shade::Lighter);
}

/**
 * Are the parts of windows drawn flat, instead of with the original bevels?
 * @return True iff the flat look is used.
 */
bool UseFlatWidgets()
{
	return _settings_client.gui.flat_widgets;
}

/**
 * Get the height of a row in a list where the rows can be clicked.
 * @param content_height Height of what is shown in the row.
 * @return Height of the row; more than the content in the flat look, to make the row easy to hit.
 */
int GetListRowHeight(int content_height)
{
	return UseFlatWidgets() ? std::max(content_height + ScaleGUITrad(ROW_PADDING), ScaleGUITrad(ROW_MIN_HEIGHT)) : content_height;
}

/**
 * Get which colours a pixel in the top left corner of a rounded rectangle consists of.
 * @param x Horizontal distance of the pixel from the left edge, less than \a radius.
 * @param y Vertical distance of the pixel from the top edge, less than \a radius.
 * @param radius Radius of the corner.
 * @param border Thickness of the border.
 * @return The weights of the colours.
 */
RoundedCornerWeights GetRoundedCornerWeights(int x, int y, int radius, int border)
{
	const float dx = radius - x - 0.5f;
	const float dy = radius - y - 0.5f;
	const float distance = std::sqrt(dx * dx + dy * dy);
	const uint covered = static_cast<uint>(std::clamp(radius - distance + 0.5f, 0.0f, 1.0f) * 256);
	const uint inside = static_cast<uint>(std::clamp(radius - border - distance + 0.5f, 0.0f, 1.0f) * 256);
	return {256 - covered, covered - std::min(covered, inside)};
}

/**
 * Draw a filled rectangle with rounded corners.
 * @param r Area of the rectangle.
 * @param radius Radius of the corners.
 * @param border Thickness of the border.
 * @param outside Colour behind the rectangle, shown in the corners.
 * @param border_colour Colour of the border.
 * @param inside Colour of the area within the border.
 */
void DrawRoundedRect(const Rect &r, int radius, int border, PixelColour outside, PixelColour border_colour, PixelColour inside)
{
	if (r.left > r.right || r.top > r.bottom) return;
	radius = std::min({radius, r.Width() / 2, r.Height() / 2});

	GfxFillRect(r, border_colour);
	const Rect inner = r.Shrink(border);
	if (inner.left <= inner.right && inner.top <= inner.bottom) GfxFillRect(inner, inside);

	const DrawPixelInfo *dpi = _cur_dpi;
	if (dpi->zoom != ZoomLevel::Min) return;
	Blitter *blitter = BlitterFactory::GetCurrentBlitter();

	const Colour co = _cur_palette.palette[outside.p];
	const Colour cb = _cur_palette.palette[border_colour.p];
	const Colour ci = _cur_palette.palette[inside.p];

	auto plot = [&](int x, int y, PixelColour nearest, uint32_t colour) {
		x -= dpi->left;
		y -= dpi->top;
		if (x < 0 || y < 0 || x >= dpi->width || y >= dpi->height) return;
		blitter->SetPixel32(dpi->dst_ptr, x, y, nearest, colour);
	};

	for (int y = 0; y < radius; y++) {
		for (int x = 0; x < radius; x++) {
			const RoundedCornerWeights w = GetRoundedCornerWeights(x, y, radius, border);
			const uint wi = 256 - w.outside - w.border;
			if (wi == 256) continue;

			auto mix = [&](uint8_t o, uint8_t b, uint8_t i) -> uint8_t { return (o * w.outside + b * w.border + i * wi) / 256; };
			const Colour mixed(mix(co.r, cb.r, ci.r), mix(co.g, cb.g, ci.g), mix(co.b, cb.b, ci.b));
			PixelColour nearest = inside;
			if (w.outside >= w.border && w.outside >= wi) {
				nearest = outside;
			} else if (w.border >= wi) {
				nearest = border_colour;
			}

			plot(r.left + x, r.top + y, nearest, mixed.data);
			plot(r.right - x, r.top + y, nearest, mixed.data);
			plot(r.left + x, r.bottom - y, nearest, mixed.data);
			plot(r.right - x, r.bottom - y, nearest, mixed.data);
		}
	}
}

/**
 * Draw only the edge of a rectangle.
 * @param r Area of the rectangle.
 * @param border Thickness of the edge.
 * @param colour Colour of the edge.
 */
static void DrawEdge(const Rect &r, int border, PixelColour colour)
{
	GfxFillRect(r.left, r.top, r.right, r.top + border - 1, colour);
	GfxFillRect(r.left, r.bottom - border + 1, r.right, r.bottom, colour);
	GfxFillRect(r.left, r.top + border, r.left + border - 1, r.bottom - border, colour);
	GfxFillRect(r.right - border + 1, r.top + border, r.right, r.bottom - border, colour);
}

/**
 * Draw a frame rectangle in the flat look.
 * @param r Area of the frame.
 * @param colour Colour table to use.
 * @param flags Flags controlling how to draw the frame.
 */
void DrawFlatFrameRect(const Rect &r, Colours colour, FrameFlags flags)
{
	const int border = WidgetDimensions::scaled.bevel.left;
	const PixelColour fill = GetFlatFillColour(colour, flags);

	if (flags.Test(FrameFlag::BorderOnly)) {
		DrawEdge(r, border, GetColourGradient(colour, flags.Test(FrameFlag::Lowered) ? Shade::Dark : Shade::Lightest));
	} else if (flags.Test(FrameFlag::Darkened)) {
		/* Sunken area, such as an inset or the background of an edit box. */
		GfxFillRect(r, fill);
		DrawEdge(r, border, GetColourGradient(colour, Shade::Normal));
	} else if (flags.Test(FrameFlag::Panel)) {
		GfxFillRect(r, fill);
	} else {
		/* Button, with a gap around it so buttons next to each other stay apart. */
		const PixelColour panel = GetColourGradient(_panel_colour == Colours::Invalid ? colour : _panel_colour, Shade::Light);
		DrawEdge(r, border, panel);
		DrawRoundedRect(r.Shrink(border), ScaleGUITrad(BUTTON_RADIUS), border, panel,
				GetColourGradient(colour, flags.Test(FrameFlag::Lowered) ? Shade::Darker : Shade::Dark), fill);
	}
}

/**
 * Draw the track and the bar of a scrollbar in the flat look.
 * @param track Area the bar can move in.
 * @param bar Area of the bar.
 * @param colour Colour of the scrollbar.
 * @param dragged Whether the bar is being dragged.
 */
void DrawFlatScrollbar(const Rect &track, const Rect &bar, Colours colour, bool dragged)
{
	const int border = WidgetDimensions::scaled.bevel.left;
	const PixelColour back = GetColourGradient(colour, Shade::Normal);
	GfxFillRect(track, back);

	const Rect inner = bar.Shrink(border * 2);
	const PixelColour fill = GetColourGradient(colour, dragged ? Shade::Lighterest : Shade::Lightest);
	DrawRoundedRect(inner, std::min(inner.Width(), inner.Height()) / 2, border, back, fill, fill);
}

/**
 * Draw an on/off switch in the flat look.
 * @param r Area of the switch.
 * @param button_colour Colour of the knob.
 * @param background Colour of the window behind the switch.
 * @param on Whether the switch is on.
 * @param knob_right Whether the knob is at the right.
 * @param clickable Whether the switch can be used.
 */
void DrawFlatSwitch(const Rect &r, Colours button_colour, Colours background, bool on, bool knob_right, bool clickable)
{
	const int border = WidgetDimensions::scaled.bevel.left;
	const PixelColour panel = GetColourGradient(background, Shade::Light);
	const PixelColour track = clickable ? GetColourGradient(on ? Colours::Green : background, on ? Shade::Light : Shade::Dark) : GetColourGradient(background, Shade::Normal);
	DrawRoundedRect(r, r.Height() / 2, border, panel, track, track);

	const Rect knob = r.WithWidth(r.Height(), knob_right).Shrink(border * 2);
	const PixelColour fill = clickable ? GetColourGradient(button_colour, Shade::Lighterest) : panel;
	DrawRoundedRect(knob, knob.Height() / 2, border, track, fill, fill);
}

/**
 * Draw a thin line around a window, to set it apart from what is behind it.
 * @param width Width of the window.
 * @param height Height of the window.
 * @param colour Colour of the window.
 */
void DrawFlatWindowEdge(int width, int height, Colours colour)
{
	DrawEdge({0, 0, width - 1, height - 1}, WidgetDimensions::scaled.bevel.left, GetColourGradient(colour, Shade::Darker));
}

/**
 * Show that a widget is disabled.
 * @param r Area of the widget.
 * @param colour Colour of the widget.
 * @param flags Flags the frame of the widget was drawn with.
 */
void DrawDisabledOverlay(const Rect &r, Colours colour, FrameFlags flags)
{
	if (UseFlatWidgets()) {
		/* Fade what is on the button by letting its background shine through. */
		GfxFillRect(r.Shrink(WidgetDimensions::scaled.bevel).Shrink(WidgetDimensions::scaled.bevel), GetFlatFillColour(colour, flags), FillRectMode::Checker);
	} else {
		GfxFillRect(r.Shrink(WidgetDimensions::scaled.bevel), GetColourGradient(colour, Shade::Darker), FillRectMode::Checker);
	}
}
