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
#include "widget_style.h"

/** Weights, out of 256, of the colours which make up a pixel in the corner of a rounded rectangle. The rest is the inside colour. */
struct RoundedCornerWeights {
	uint outside; ///< Weight of the colour behind the rectangle.
	uint border; ///< Weight of the colour of the border.
};

RoundedCornerWeights GetRoundedCornerWeights(int x, int y, int radius, int border);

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
