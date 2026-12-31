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
#include "strings_func.h"
#include "zoom_func.h"

#include "table/sprites.h"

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

/** Radius of the corners of groups of widgets in the dark theme, before scaling. */
static constexpr int CARD_RADIUS = 6;

/** Radius of the corners of windows in the dark theme, before scaling. */
static constexpr int WINDOW_RADIUS = 10;

/** Weight of white, out of 256, which turns the colour of a window into that of a group of widgets in the dark theme. */
static constexpr uint CARD_ALPHA = 10;

/** Space above and below the content of a row of a list together, before scaling. */
static constexpr int ROW_PADDING = 10;

/** Smallest height of a row of a list, before scaling. */
static constexpr int ROW_MIN_HEIGHT = 26;

/** Whether the mouse is over the widget that is being drawn. */
static bool _hovered = false;

/** Colour of the panel which is behind the widgets being drawn, or Colours::Invalid if that is not known. */
static Colours _panel_colour = Colours::Invalid;

/* Drawing of windows only happens in the main thread, but the threads which draw viewports use the text drawing as well. */
static thread_local bool _dark_theme = false; ///< Whether a window with the dark theme is being drawn.
static thread_local ThemeColour _theme_text = ThemeColour::Text; ///< Colour of normal text in the dark theme.
static PixelColour _theme_background = GetThemeColour(ThemeColour::Window); ///< Colour which is behind the widgets being drawn in the dark theme.
static ThemeButton _theme_button = ThemeButton::Normal; ///< Look of the button being drawn in the dark theme.

/**
 * Is a window shown for a short time in front of another one, like a drop down list?
 * @param w The window.
 * @return True iff the window has its own background colour in the dark theme.
 */
static bool IsPopupWindow(const Window *w)
{
	return w->window_class == WindowClass::DropdownMenu || w->window_class == WindowClass::ToolTips || w->window_class == WindowClass::StationRatingTooltip;
}

/**
 * Does a window use the dark theme?
 * @param w The window, may be \c nullptr.
 * @return True iff the window is drawn in the dark theme.
 */
bool IsDarkThemeWindow(const Window *w)
{
	if (w == nullptr || !w->dark_theme || !UseFlatWidgets()) return false;

	switch (w->window_class) {
		/* These fill the screen or have a look of their own. */
		case WindowClass::MainWindow:
		case WindowClass::Console:
		case WindowClass::Bootstrap:
		case WindowClass::Highscore:
		case WindowClass::Endscreen:
			return false;

		default:
			return true;
	}
}

/**
 * Is a window with the dark theme being drawn?
 * @return True iff the dark theme is to be used.
 */
bool IsDrawingDarkTheme()
{
	return _dark_theme;
}

/**
 * Start drawing in the look of a window.
 * @param w The window.
 */
WindowThemeScope::WindowThemeScope(const Window *w) : previous(std::exchange(_dark_theme, IsDarkThemeWindow(w)))
{
	if (_dark_theme) SetThemeBackground(GetThemeColour(IsPopupWindow(w) ? ThemeColour::Button : ThemeColour::Window));
}

/** Go back to the previous look. */
WindowThemeScope::~WindowThemeScope()
{
	_dark_theme = this->previous;
}

/**
 * Start drawing normal text in another colour.
 * @param colour The colour.
 */
ThemeTextScope::ThemeTextScope(ThemeColour colour) : previous(std::exchange(_theme_text, colour)) {}

/** Go back to the previous colour of text. */
ThemeTextScope::~ThemeTextScope()
{
	_theme_text = this->previous;
}

/**
 * Make a colour, such as that of a company, light enough to be read on the dark theme.
 * @param colour The palette entry.
 * @return The palette entry, or that of a lighter shade of the same colour.
 */
static PixelColour GetReadableColour(PixelColour colour)
{
	/* Text on a light background is dark on purpose. */
	if (colour.p == to_underlying(ThemeColour::OnGold)) return colour;

	auto is_dark = [](PixelColour c) {
		const Colour rgb = _cur_palette.palette[c.p];
		return rgb.r * 299 + rgb.g * 587 + rgb.b * 114 < 110 * 1000;
	};
	if (!is_dark(colour)) return colour;

	for (Colours c = Colours::Begin; c != Colours::End; c++) {
		for (uint i = 0; i < to_underlying(Shade::End); i++) {
			if (GetColourGradient(c, static_cast<Shade>(i)).p != colour.p) continue;
			for (; i < to_underlying(Shade::End); i++) {
				const PixelColour lighter = GetColourGradient(c, static_cast<Shade>(i));
				if (!is_dark(lighter)) return lighter;
			}
			return GetColourGradient(c, Shade::Lighterest);
		}
	}
	return colour;
}

/**
 * Get the colour to draw text with, as the colours made for light windows cannot be read on the dark theme.
 * @param colour The colour for light windows.
 * @return The colour for the window being drawn.
 */
ExtendedTextColour GetThemeTextColour(ExtendedTextColour colour)
{
	if (!_dark_theme) return colour;

	/* No shadow, as that is as dark as the background. */
	colour.flags.Set(ExtendedTextColourFlag::NoShade);
	if (colour.flags.Test(ExtendedTextColourFlag::IsPaletteColour)) {
		colour.colour = static_cast<TextColour>(GetReadableColour(PixelColour{to_underlying(colour.colour)}).p);
		return colour;
	}

	const auto themed = [&](ThemeColour c) { return ExtendedTextColour{GetThemeColour(c), colour.flags}; };
	switch (colour.colour) {
		case TextColour::Black:
		case TextColour::White:
		case TextColour::LightBlue:
			return themed(_theme_text);

		case TextColour::Silver:
		case TextColour::Grey:
		case TextColour::Brown:
		case TextColour::LightBrown:
		case TextColour::Blue:
		case TextColour::DarkBlue:
			return themed(_theme_text == ThemeColour::OnGold ? ThemeColour::OnGold : ThemeColour::Secondary);

		case TextColour::Orange:
		case TextColour::Gold:
		case TextColour::Yellow:
			return themed(_theme_text == ThemeColour::OnGold ? ThemeColour::OnGold : ThemeColour::GoldText);

		case TextColour::Red:
			return themed(ThemeColour::Negative);

		case TextColour::DarkGreen:
			return {TextColour::Green, colour.flags};

		default:
			return colour;
	}
}

/**
 * Set the colour which is behind the widgets that are drawn next in the dark theme.
 * @param colour The colour.
 * @return The previous colour.
 */
PixelColour SetThemeBackground(PixelColour colour)
{
	return std::exchange(_theme_background, colour);
}

/**
 * Set the look of the button that is drawn next in the dark theme.
 * @param look The look.
 */
void SetThemeButton(ThemeButton look)
{
	_theme_button = look;
}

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
 * Can colours be blended with what is on the screen already?
 * @return True iff the blitter supports it.
 */
static bool CanBlend()
{
	return BlitterFactory::GetCurrentBlitter()->GetScreenDepth() == 32;
}

/**
 * Can the map be seen through the window? Drop down lists and tooltips are full of text, so these are not transparent.
 * @param w The window, may be \c nullptr.
 * @return True iff the map behind it has to be drawn as well.
 */
bool IsSeeThroughWindow(const Window *w)
{
	return IsDarkThemeWindow(w) && !IsPopupWindow(w) && _settings_client.gui.window_transparency != 0 && CanBlend();
}

/**
 * Blend a colour over what is on the screen.
 * @param r Area to blend the colour with.
 * @param colour The colour.
 * @param alpha Weight of the colour, out of 256.
 */
static void BlendRect(const Rect &r, Colour colour, uint alpha)
{
	const DrawPixelInfo *dpi = _cur_dpi;
	const int left = std::max(r.left - dpi->left, 0);
	const int top = std::max(r.top - dpi->top, 0);
	const int right = std::min(r.right - dpi->left + 1, dpi->width);
	const int bottom = std::min(r.bottom - dpi->top + 1, dpi->height);
	if (alpha == 0 || left >= right || top >= bottom) return;

	Blitter *blitter = BlitterFactory::GetCurrentBlitter();
	blitter->BlendRect(blitter->MoveTo(dpi->dst_ptr, left, top), right - left, bottom - top, colour, alpha);
}

/**
 * Blend a rectangle with rounded corners over what is on the screen.
 * @param r Area of the rectangle.
 * @param radius Radius of the corners.
 * @param border Thickness of the border.
 * @param line Colour of the border.
 * @param fill Colour of the area within the border.
 * @param alpha Weight of \a fill, out of 256.
 */
static void BlendRoundedRect(const Rect &r, int radius, int border, Colour line, Colour fill, uint alpha)
{
	if (r.left > r.right || r.top > r.bottom) return;
	radius = std::max(std::min({radius, r.Width() / 2, r.Height() / 2}), border);

	/* Edges between the corners. */
	BlendRect({r.left + radius, r.top, r.right - radius, r.top + border - 1}, line, 256);
	BlendRect({r.left + radius, r.bottom - border + 1, r.right - radius, r.bottom}, line, 256);
	BlendRect({r.left, r.top + radius, r.left + border - 1, r.bottom - radius}, line, 256);
	BlendRect({r.right - border + 1, r.top + radius, r.right, r.bottom - radius}, line, 256);

	/* Inside, except for the corners. */
	BlendRect({r.left + radius, r.top + border, r.right - radius, r.top + radius - 1}, fill, alpha);
	BlendRect({r.left + border, r.top + radius, r.right - border, r.bottom - radius}, fill, alpha);
	BlendRect({r.left + radius, r.bottom - radius + 1, r.right - radius, r.bottom - border}, fill, alpha);

	for (int y = 0; y < radius; y++) {
		for (int x = 0; x < radius; x++) {
			const RoundedCornerWeights w = GetRoundedCornerWeights(x, y, radius, border);
			const uint inside = (256 - w.outside - w.border) * alpha / 256;
			const uint total = w.border + inside;
			if (total == 0) continue;

			auto mix = [&](uint8_t l, uint8_t f) -> uint8_t { return (l * w.border + f * inside) / total; };
			const Colour colour(mix(line.r, fill.r), mix(line.g, fill.g), mix(line.b, fill.b));
			for (int px : {r.left + x, r.right - x}) {
				for (int py : {r.top + y, r.bottom - y}) BlendRect({px, py, px, py}, colour, total);
			}
		}
	}
}

/**
 * Draw a rectangle with rounded corners in the dark theme.
 * @param r Area of the rectangle.
 * @param radius Radius of the corners.
 * @param line Colour of the border.
 * @param fill Colour of the area within the border.
 */
void DrawThemeRoundedRect(const Rect &r, int radius, ThemeColour line, ThemeColour fill)
{
	const int border = WidgetDimensions::scaled.bevel.left;
	if (!CanBlend()) {
		DrawRoundedRect(r, radius, border, _theme_background, GetThemeColour(line), GetThemeColour(fill));
		return;
	}

	const Colour line_colour = _cur_palette.palette[to_underlying(line)];
	if (fill == ThemeColour::Card) {
		/* Only make the window a bit lighter, so what is behind the window remains visible. */
		BlendRoundedRect(r, radius, border, line_colour, Colour(255, 255, 255), CARD_ALPHA);
	} else {
		BlendRoundedRect(r, radius, border, line_colour, _cur_palette.palette[to_underlying(fill)], 256);
	}
}

/**
 * Draw the background of a window with the dark theme. Does nothing for other windows.
 * @param w The window.
 */
void DrawThemeWindowBackground(const Window *w)
{
	if (!_dark_theme) return;

	const Rect r{0, 0, w->width - 1, w->height - 1};
	const int border = WidgetDimensions::scaled.bevel.left;
	const ThemeColour line = w->flags.Test(WindowFlag::WhiteBorder) ? ThemeColour::Secondary : w->window_class == WindowClass::ErrorMessage ? ThemeColour::Negative : IsPopupWindow(w) ? ThemeColour::ButtonLine : ThemeColour::WindowLine;
	if (IsSeeThroughWindow(w)) {
		const uint alpha = 256 - _settings_client.gui.window_transparency * 256 / 100;
		BlendRoundedRect(r, ScaleGUITrad(WINDOW_RADIUS), border, _cur_palette.palette[to_underlying(line)], _cur_palette.palette[_theme_background.p], alpha);
	} else {
		GfxFillRect(r, _theme_background);
		DrawEdge(r, border, GetThemeColour(line));
	}
}

/**
 * Draw the line between the title bar and the contents of a window in the dark theme.
 * @param r Area of a part of the title bar.
 */
void DrawThemeTitleLine(const Rect &r)
{
	GfxFillRect(r.WithHeight(WidgetDimensions::scaled.bevel.bottom, true), GetThemeColour(ThemeColour::CardLine));
}

/**
 * Draw the background of a group of widgets in the dark theme.
 * @param r Area of the group.
 */
void DrawThemeCard(const Rect &r)
{
	DrawThemeRoundedRect(r, ScaleGUITrad(CARD_RADIUS), ThemeColour::CardLine, ThemeColour::Card);
}

/**
 * Draw the background of a selected item which has the look of a group of widgets in the dark theme.
 * @param r Area of the item.
 */
void DrawThemeSelectedCard(const Rect &r)
{
	DrawThemeRoundedRect(r, ScaleGUITrad(CARD_RADIUS), ThemeColour::GoldLine, ThemeColour::WindowLine);
	DrawThemeRoundedRect(r.Shrink(WidgetDimensions::scaled.bevel), ScaleGUITrad(CARD_RADIUS), ThemeColour::GoldLine, ThemeColour::WindowLine);
}

/**
 * Draw the background of the selected row of a list. Does nothing outside of the dark theme.
 * @param r Area of the row.
 */
void DrawThemeSelectedRow(const Rect &r)
{
	if (!_dark_theme) return;
	GfxFillRect(r, GetThemeColour(ThemeColour::WindowLine));
	GfxFillRect(r.WithWidth(ScaleGUITrad(3), _current_text_dir == TD_RTL), GetThemeColour(ThemeColour::GoldLine));
}

/**
 * Draw the background of a tab in the dark theme.
 * @param r Area of the tab.
 * @param selected Whether the contents of the tab are shown.
 */
void DrawThemeTab(const Rect &r, bool selected)
{
	const Rect inner = r.Shrink(WidgetDimensions::scaled.bevel);
	if (selected || _hovered) GfxFillRect(inner, GetThemeColour(selected ? ThemeColour::Button : ThemeColour::Card));
	GfxFillRect(inner.WithHeight(ScaleGUITrad(2), true), GetThemeColour(selected ? ThemeColour::GoldLine : ThemeColour::CardLine));
}

/**
 * Is there a symbol which replaces a sprite in the dark theme?
 * @param sprite The sprite.
 * @return True iff #DrawThemeSymbol draws something for the sprite.
 */
bool HasThemeSymbol(SpriteID sprite)
{
	switch (sprite) {
		case SPR_ARROW_UP:
		case SPR_ARROW_DOWN:
		case SPR_ARROW_LEFT:
		case SPR_ARROW_RIGHT:
		case SPR_WINDOW_DEFSIZE:
		case SPR_WINDOW_RESIZE_LEFT:
		case SPR_WINDOW_RESIZE_RIGHT:
		case SPR_WINDOW_SHADE:
		case SPR_WINDOW_UNSHADE:
		case SPR_PIN_UP:
		case SPR_PIN_DOWN:
		case SPR_WINDOW_DEBUG:
			return true;

		default:
			return false;
	}
}

/**
 * Draw a symbol in the dark theme, as the sprites of arrows and the like are too dark for that.
 * @param sprite The sprite which would be drawn otherwise.
 * @param r Area to draw the symbol in the middle of.
 * @return True iff a symbol has been drawn, false if the sprite is something else.
 */
bool DrawThemeSymbol(SpriteID sprite, const Rect &r)
{
	if (sprite == SPR_WINDOW_DEFSIZE) {
		const int side = ScaleGUITrad(9);
		const int left = CentreBounds(r.left, r.right, side);
		const int top = CentreBounds(r.top, r.bottom, side);
		DrawEdge({left, top, left + side - 1, top + side - 1}, WidgetDimensions::scaled.bevel.left, GetThemeColour(ThemeColour::Secondary));
		return true;
	}
	if (sprite == SPR_WINDOW_RESIZE_LEFT || sprite == SPR_WINDOW_RESIZE_RIGHT) {
		/* Dots in the shape of a triangle in the corner, away from the rounded corner of the window. */
		const int dot = ScaleGUITrad(2);
		for (int row = 0; row < 3; row++) {
			for (int column = 0; column <= row; column++) {
				const int offset = (column + 1) * dot * 2;
				const int x = sprite == SPR_WINDOW_RESIZE_RIGHT ? r.right - offset : r.left + offset;
				const int y = r.bottom - (3 - row) * dot * 2;
				GfxFillRect(x, y, x + dot - 1, y + dot - 1, GetThemeColour(ThemeColour::Secondary));
			}
		}
		return true;
	}
	if (!HasThemeSymbol(sprite)) return false;

	/* Draw a part of a symbol of 9 by 9 units in the middle. */
	const int unit_left = CentreBounds(r.left, r.right, ScaleGUITrad(9));
	const int unit_top = CentreBounds(r.top, r.bottom, ScaleGUITrad(9));
	const auto part = [&](int x, int y, int width, int height, ThemeColour colour) {
		GfxFillRect(unit_left + ScaleGUITrad(x), unit_top + ScaleGUITrad(y), unit_left + ScaleGUITrad(x + width) - 1, unit_top + ScaleGUITrad(y + height) - 1, GetThemeColour(colour));
	};
	switch (sprite) {
		case SPR_WINDOW_SHADE: // Only the title bar is shown.
			part(0, 1, 9, 2, ThemeColour::GoldText);
			return true;

		case SPR_WINDOW_UNSHADE:
			part(0, 1, 9, 2, ThemeColour::Secondary);
			part(0, 5, 9, 1, ThemeColour::Secondary);
			part(0, 7, 9, 1, ThemeColour::Secondary);
			return true;

		case SPR_PIN_UP: // The window is kept open.
		case SPR_PIN_DOWN: {
			const ThemeColour colour = sprite == SPR_PIN_UP ? ThemeColour::GoldText : ThemeColour::Secondary;
			part(2, 0, 5, 1, colour);
			part(3, 1, 3, 3, colour);
			part(1, 4, 7, 1, colour);
			part(4, 5, 1, 4, colour);
			return true;
		}

		case SPR_WINDOW_DEBUG:
			part(3, 0, 3, 2, ThemeColour::Secondary);
			part(3, 3, 3, 6, ThemeColour::Secondary);
			return true;

		default:
			break;
	}

	const int size = ScaleGUITrad(4);
	const bool vertical = sprite == SPR_ARROW_UP || sprite == SPR_ARROW_DOWN;
	const bool tip_first = sprite == SPR_ARROW_UP || sprite == SPR_ARROW_LEFT;
	const PixelColour colour = GetThemeColour(ThemeColour::GoldText);
	const int x = (r.left + r.right) / 2;
	const int y = (r.top + r.bottom) / 2;
	for (int i = 0; i < size; i++) {
		const int half = tip_first ? i : size - 1 - i;
		const int offset = i - size / 2;
		if (vertical) {
			GfxFillRect(x - half, y + offset, x + half, y + offset, colour);
		} else {
			GfxFillRect(x + offset, y - half, x + offset, y + half, colour);
		}
	}
	return true;
}

/**
 * Draw a frame rectangle in the dark theme.
 * @param r Area of the frame.
 * @param flags Flags controlling how to draw the frame.
 */
static void DrawThemeFrameRect(const Rect &r, FrameFlags flags)
{
	const int border = WidgetDimensions::scaled.bevel.left;
	const bool lowered = flags.Test(FrameFlag::Lowered);

	if (flags.Test(FrameFlag::BorderOnly) || (lowered && flags.Test(FrameFlag::Panel))) {
		DrawEdge(r, border, GetThemeColour(lowered ? ThemeColour::GoldLine : ThemeColour::ButtonLine));
	} else if (!flags.Test(FrameFlag::Panel)) { // The background of the window is drawn already.
		ThemeColour fill = _hovered ? ThemeColour::CardLine : ThemeColour::Button;
		ThemeColour line = lowered ? ThemeColour::GoldLine : ThemeColour::ButtonLine;
		if (flags.Test(FrameFlag::Darkened)) {
			fill = ThemeColour::Window;
			line = ThemeColour::ButtonLine;
		} else if (_theme_button == ThemeButton::Primary) {
			fill = line = _hovered || lowered ? ThemeColour::GoldText : ThemeColour::GoldFill;
		} else if (_theme_button == ThemeButton::Icon) {
			fill = _hovered ? ThemeColour::ButtonLine : ThemeColour::IconButton;
			if (_hovered && !lowered) line = ThemeColour::Secondary;
		} else if (_theme_button == ThemeButton::Entry) {
			if (!_hovered) fill = ThemeColour::Card;
			if (!lowered) line = ThemeColour::CardLine;
		}
		DrawThemeRoundedRect(r.Shrink(border), ScaleGUITrad(BUTTON_RADIUS), line, fill);
	}
}

/**
 * Draw a frame rectangle in the flat look.
 * @param r Area of the frame.
 * @param colour Colour table to use.
 * @param flags Flags controlling how to draw the frame.
 */
void DrawFlatFrameRect(const Rect &r, Colours colour, FrameFlags flags)
{
	if (_dark_theme) {
		DrawThemeFrameRect(r, flags);
		return;
	}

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
	if (_dark_theme) {
		const Rect r = bar.Shrink(border * 3);
		const ThemeColour c = dragged ? ThemeColour::GoldLine : ThemeColour::ButtonLine;
		DrawThemeRoundedRect(r, std::min(r.Width(), r.Height()) / 2, c, c);
		return;
	}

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
	if (_dark_theme) {
		const ThemeColour track_colour = !clickable ? ThemeColour::CardLine : on ? ThemeColour::GoldLine : ThemeColour::Button;
		const PixelColour track = GetThemeColour(track_colour);
		DrawThemeRoundedRect(r, r.Height() / 2, clickable && !on ? ThemeColour::ButtonLine : track_colour, track_colour);
		const Rect knob = r.WithWidth(r.Height(), knob_right).Shrink(border * 3);
		const PixelColour fill = GetThemeColour(!clickable ? ThemeColour::ButtonLine : on ? ThemeColour::Window : ThemeColour::Secondary);
		DrawRoundedRect(knob, knob.Height() / 2, border, track, fill, fill);
		return;
	}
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
	if (_dark_theme) return; // Drawn with the background.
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
	if (_dark_theme) {
		if (CanBlend()) {
			BlendRect(r, _cur_palette.palette[_theme_background.p], 140);
		} else {
			GfxFillRect(r.Shrink(WidgetDimensions::scaled.bevel).Shrink(WidgetDimensions::scaled.bevel), _theme_background, FillRectMode::Checker);
		}
	} else if (UseFlatWidgets()) {
		/* Fade what is on the button by letting its background shine through. */
		GfxFillRect(r.Shrink(WidgetDimensions::scaled.bevel).Shrink(WidgetDimensions::scaled.bevel), GetFlatFillColour(colour, flags), FillRectMode::Checker);
	} else {
		GfxFillRect(r.Shrink(WidgetDimensions::scaled.bevel), GetColourGradient(colour, Shade::Darker), FillRectMode::Checker);
	}
}
