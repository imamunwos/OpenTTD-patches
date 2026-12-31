/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file widget_style.h Flat look with rounded corners for the basic parts of windows. */

#ifndef WIDGET_STYLE_H
#define WIDGET_STYLE_H

#include "core/geometry_type.hpp"
#include "gfx_type.h"
#include "window_gui.h"

/** Weights, out of 256, of the colours which make up a pixel in the corner of a rounded rectangle. The rest is the inside colour. */
struct RoundedCornerWeights {
	uint outside; ///< Weight of the colour behind the rectangle.
	uint border; ///< Weight of the colour of the border.
};

RoundedCornerWeights GetRoundedCornerWeights(int x, int y, int radius, int border);

/** Colours of the dark theme, black with gold. The values are the entries of the palette. */
enum class ThemeColour : uint8_t {
	OnGold = 1, ///< Text on a golden area.
	IconButton = 4, ///< Background of a button with an icon, as many icons are too dark for #Button.
	Negative = 166, ///< Text for amounts below zero and warnings.
	Window = 216, ///< Background of a window.
	Card, ///< Background of a group of widgets.
	CardLine, ///< Line around a group of widgets, and background of what is under the mouse.
	Button, ///< Background of a button.
	ButtonLine, ///< Line around a button.
	WindowLine, ///< Line around a window.
	Text, ///< Normal text.
	Secondary, ///< Less important text, such as headings of groups.
	GoldFill, ///< Background of the most important button and of the selected item.
	GoldLine, ///< Line which marks what is selected, and progress.
	GoldText, ///< Important values.
};

/** Special looks of buttons in the dark theme. */
enum class ThemeButton : uint8_t {
	Normal, ///< Normal button.
	Entry, ///< Entry of a menu.
	Icon, ///< Button with an icon.
	Primary, ///< The most important button of a window.
};

/**
 * Get the palette entry of a colour of the dark theme.
 * @param colour The colour.
 * @return The palette entry.
 */
constexpr PixelColour GetThemeColour(ThemeColour colour)
{
	return PixelColour{to_underlying(colour)};
}

bool IsDarkThemeWindow(const Window *w);
bool IsDrawingDarkTheme();

/**
 * Choose a colour for the look of the window being drawn.
 * @param light Palette entry for the light look.
 * @param dark Colour for the dark theme.
 * @return The palette entry to use.
 */
inline PixelColour GetThemedColour(PixelColour light, ThemeColour dark)
{
	return IsDrawingDarkTheme() ? GetThemeColour(dark) : light;
}

ExtendedTextColour GetThemeTextColour(ExtendedTextColour colour);

/** While this exists, everything is drawn in the look of the given window. */
class WindowThemeScope {
public:
	explicit WindowThemeScope(const Window *w);
	~WindowThemeScope();
	WindowThemeScope(const WindowThemeScope &) = delete;
	WindowThemeScope &operator=(const WindowThemeScope &) = delete;
private:
	bool previous; ///< Whether the dark theme was in use before.
};

/** While this exists, normal text is drawn in another colour in the dark theme. */
class ThemeTextScope {
public:
	explicit ThemeTextScope(ThemeColour colour);
	~ThemeTextScope();
	ThemeTextScope(const ThemeTextScope &) = delete;
	ThemeTextScope &operator=(const ThemeTextScope &) = delete;
private:
	ThemeColour previous; ///< The previous colour of normal text.
};

/**
 * Get the colour for the text of an entry of a list.
 * @param selected Whether the entry is selected.
 * @return The colour; gold in the dark theme, as white and black look the same there.
 */
inline ExtendedTextColour GetEntryTextColour(bool selected)
{
	if (selected && IsDrawingDarkTheme()) return ExtendedTextColour{GetThemeColour(ThemeColour::GoldText)};
	return selected ? TextColour::White : TextColour::Black;
}

void DrawThemeSelectedRow(const Rect &r);
PixelColour SetThemeBackground(PixelColour colour);
void SetThemeButton(ThemeButton look);
bool IsSeeThroughWindow(const Window *w);
void DrawThemeWindowBackground(const Window *w);
void DrawThemeTitleLine(const Rect &r);
void DrawThemeRoundedRect(const Rect &r, int radius, ThemeColour line, ThemeColour fill);
void DrawThemeCard(const Rect &r);
void DrawThemeSelectedCard(const Rect &r);
void DrawThemeTab(const Rect &r, bool selected);
bool HasThemeSymbol(SpriteID sprite);
bool DrawThemeSymbol(SpriteID sprite, const Rect &r);

bool UseFlatWidgets();
int GetListRowHeight(int content_height);
bool SetFlatHovered(bool hovered);
Colours SetFlatPanelColour(Colours colour);
void DrawRoundedRect(const Rect &r, int radius, int border, PixelColour outside, PixelColour border_colour, PixelColour inside);
void DrawFlatFrameRect(const Rect &r, Colours colour, FrameFlags flags);
void DrawFlatScrollbar(const Rect &track, const Rect &bar, Colours colour, bool dragged);
void DrawFlatSwitch(const Rect &r, Colours button_colour, Colours background, bool on, bool knob_right, bool clickable);
void DrawFlatWindowEdge(int width, int height, Colours colour);
void DrawDisabledOverlay(const Rect &r, Colours colour, FrameFlags flags = {});

#endif /* WIDGET_STYLE_H */
