/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file geo_map_widget.h Types related to the widgets of the window to make a map of a real place. */

#ifndef WIDGETS_GEO_MAP_WIDGET_H
#define WIDGETS_GEO_MAP_WIDGET_H

/** Widgets of the #GeoMapWindow class. */
enum GeoMapWidgets : WidgetID {
	WID_GEO_CANVAS,     ///< The map of the earth, or the preview.
	WID_GEO_PLACE,      ///< Jump to a place.
	WID_GEO_ZOOM_IN,    ///< Show the map larger.
	WID_GEO_ZOOM_OUT,   ///< Show the map smaller.
	WID_GEO_WIDTH_DOWN, ///< Make the area smaller.
	WID_GEO_WIDTH,      ///< Width of the area.
	WID_GEO_WIDTH_UP,   ///< Make the area larger.
	WID_GEO_COLS,       ///< Number of map tiles from west to east.
	WID_GEO_ROWS,       ///< Number of map tiles from north to south.
	WID_GEO_RELIEF,     ///< Exaggeration of the height.
	WID_GEO_DENSITY,    ///< Number of towns.
	WID_GEO_POPULATION, ///< Population of the largest towns.
	WID_GEO_ROADS,      ///< The real roads to build.
	WID_GEO_INDUSTRIES, ///< Whether industries are close to real ones.
	WID_GEO_RAILWAYS,   ///< Whether to draw the real railways.
	WID_GEO_INFO,       ///< Information about the area.
	WID_GEO_PREVIEW,    ///< Show the preview, or go back to choosing the area.
	WID_GEO_START,      ///< Use this map.
	WID_GEO_SOURCES,    ///< Sources of the data.
};

#endif /* WIDGETS_GEO_MAP_WIDGET_H */
