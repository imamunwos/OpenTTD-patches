/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file geo_map_gui.cpp Window to choose a real place to make a map of. */

#include "stdafx.h"
#include "blitter/factory.hpp"
#include "core/backup_type.hpp"
#include "core/geometry_func.hpp"
#include "core/string_consumer.hpp"
#include "dropdown_func.h"
#include "dropdown_type.h"
#include "error.h"
#include "fios.h"
#include "genworld.h"
#include "geo_map.h"
#include "gfx_func.h"
#include "gui.h"
#include "heightmap.h"
#include "map_type.h"
#include "openttd.h"
#include "palette_func.h"
#include "querystring_gui.h"
#include "settings_type.h"
#include "sl/saveload_func.h"
#include "string_func.h"
#include "strings_func.h"
#include "textbuf_gui.h"
#include "window_func.h"
#include "window_gui.h"
#include "zoom_func.h"

#include "widgets/geo_map_widget.h"

#include "table/sprites.h"
#include "table/strings.h"

#include <cmath>

#include "safeguards.h"

static constexpr uint GEO_MAX_MAP_BITS = 12; ///< Largest map that can be made.
static constexpr uint GEO_TILES_IN_MEMORY = 400; ///< Number of elevation tiles to keep in memory.
static constexpr uint GEO_MIN_VIEW_ZOOM = 1; ///< Smallest scale of the map of the earth.
static constexpr uint GEO_MAX_VIEW_ZOOM = 14; ///< Largest scale of the map of the earth.
static constexpr uint GEO_POPULATIONS[] = {1500, 3000, 6000, 10000, 20000}; ///< Choices for the population of the largest towns.

/** Colour of a pixel, for both kinds of blitters. */
struct GeoColour {
	uint32_t colour32 = 0; ///< The colour for 32bpp blitters.
	PixelColour colour8 = PC_BLACK; ///< The colour for 8bpp blitters.
};

/**
 * Get the colour for an elevation.
 * @param elevation Part of the highest elevation, 0..1; below 0 is sea.
 * @param shade Brightness caused by the slope, 0 is flat.
 * @param use How the land is used.
 * @return The colour.
 */
static GeoColour GetGeoColour(float elevation, float shade, GeoLandUse use = GeoLandUse::Other)
{
	/** Colours with the elevation from which they are used. */
	struct Step { float elevation; int r, g, b; PixelColour colour8; };
	static constexpr Step STEPS[] = {
		{0.00f,  72, 112,  54, PC_ROUGH_LAND},
		{0.05f, 104, 140,  66, PC_GRASS_LAND},
		{0.20f, 168, 164,  92, PC_TREES},
		{0.45f, 158, 120,  72, PC_BARE_LAND},
		{0.75f, 140, 112,  96, PC_FIELDS},
		{1.00f, 226, 222, 214, PC_WHITE},
	};
	if (elevation < 0) return {Colour(38, 72, 120).data, PC_WATER};

	size_t i = 1;
	while (i < std::size(STEPS) - 1 && STEPS[i].elevation < elevation) i++;
	const Step &a = STEPS[i - 1];
	const Step &b = STEPS[i];
	const float part = Clamp((elevation - a.elevation) / (b.elevation - a.elevation), 0.0f, 1.0f);
	const float light = Clamp(1 + shade, 0.45f, 1.5f);
	/** Colours of the land use, with how strong they are. */
	struct Tint { float strength; int r, g, b; PixelColour colour8; };
	static constexpr Tint TINTS[] = {
		{0.00f,   0,   0,   0, PC_BLACK},
		{0.65f,  38,  86,  40, PC_ROUGH_LAND},
		{0.60f, 206, 186,  92, PC_FIELDS},
		{0.55f, 150, 146, 146, PC_GREY},
	};
	const Tint &tint = TINTS[to_underlying(use)];
	auto mix = [&](int x, int y, int z) {
		const float ground = x + (y - x) * part;
		return static_cast<uint8_t>(Clamp((ground + (z - ground) * tint.strength) * light, 0.0f, 255.0f));
	};
	const PixelColour colour8 = part < 0.5f ? a.colour8 : b.colour8;
	return {Colour(mix(a.r, b.r, tint.r), mix(a.g, b.g, tint.g), mix(a.b, b.b, tint.b)).data, use == GeoLandUse::Other ? colour8 : tint.colour8};
}

/** Nested widgets of the window. */
static constexpr std::initializer_list<NWidgetPart> _nested_geo_map_widgets = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Mauve),
		NWidget(WWT_CAPTION, Colours::Mauve), SetStringTip(STR_GEO_MAP_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
		NWidget(WWT_DEFSIZEBOX, Colours::Mauve),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Mauve),
		NWidget(NWID_HORIZONTAL), SetPIP(0, WidgetDimensions::unscaled.hsep_wide, 0), SetPadding(WidgetDimensions::unscaled.sparse_resize),
			NWidget(NWID_VERTICAL), SetPIP(0, WidgetDimensions::unscaled.vsep_normal, 0),
				NWidget(NWID_HORIZONTAL),
					NWidget(WWT_DROPDOWN, Colours::Mauve, WID_GEO_PLACE), SetStringTip(STR_GEO_MAP_PLACE, STR_GEO_MAP_PLACE_TOOLTIP), SetMinimalSize(180, 0),
					NWidget(NWID_SPACER), SetFill(1, 0), SetResize(1, 0),
					NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
						NWidget(WWT_PUSHTXTBTN, Colours::Mauve, WID_GEO_ZOOM_IN), SetStringTip(STR_GEO_MAP_ZOOM_IN, STR_GEO_MAP_ZOOM_IN_TOOLTIP), SetMinimalSize(70, 0),
						NWidget(WWT_PUSHTXTBTN, Colours::Mauve, WID_GEO_ZOOM_OUT), SetStringTip(STR_GEO_MAP_ZOOM_OUT, STR_GEO_MAP_ZOOM_OUT_TOOLTIP), SetMinimalSize(70, 0),
					EndContainer(),
				EndContainer(),
				NWidget(WWT_INSET, Colours::Mauve, WID_GEO_CANVAS), SetMinimalSize(460, 400), SetFill(1, 1), SetResize(1, 1), EndContainer(),
				NWidget(WWT_EMPTY, Colours::Invalid, WID_GEO_SOURCES), SetFill(1, 0), SetResize(1, 0),
			EndContainer(),

			NWidget(NWID_VERTICAL), SetPIP(0, WidgetDimensions::unscaled.vsep_wide, 0),
				NWidget(NWID_VERTICAL), SetPIP(0, WidgetDimensions::unscaled.vsep_normal, 0),
					NWidget(WWT_TEXT, Colours::Invalid), SetStringTip(STR_GEO_MAP_WIDTH_LABEL), SetFill(1, 0),
					NWidget(NWID_HORIZONTAL),
						NWidget(WWT_IMGBTN, Colours::Mauve, WID_GEO_WIDTH_DOWN), SetSpriteTip(SPR_ARROW_DOWN, STR_GEO_MAP_WIDTH_DOWN_TOOLTIP), SetFill(0, 1), SetAspect(WidgetDimensions::ASPECT_UP_DOWN_BUTTON),
						NWidget(WWT_PUSHTXTBTN, Colours::Mauve, WID_GEO_WIDTH), SetToolTip(STR_GEO_MAP_WIDTH_TOOLTIP), SetFill(1, 1),
						NWidget(WWT_IMGBTN, Colours::Mauve, WID_GEO_WIDTH_UP), SetSpriteTip(SPR_ARROW_UP, STR_GEO_MAP_WIDTH_UP_TOOLTIP), SetFill(0, 1), SetAspect(WidgetDimensions::ASPECT_UP_DOWN_BUTTON),
					EndContainer(),
				EndContainer(),

				NWidget(NWID_VERTICAL), SetPIP(0, WidgetDimensions::unscaled.vsep_normal, 0),
					NWidget(WWT_TEXT, Colours::Invalid), SetStringTip(STR_GEO_MAP_SIZE_LABEL), SetFill(1, 0),
					NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
						NWidget(WWT_DROPDOWN, Colours::Mauve, WID_GEO_COLS), SetToolTip(STR_GEO_MAP_COLS_TOOLTIP), SetFill(1, 0),
						NWidget(WWT_DROPDOWN, Colours::Mauve, WID_GEO_ROWS), SetToolTip(STR_GEO_MAP_ROWS_TOOLTIP), SetFill(1, 0),
					EndContainer(),
				EndContainer(),

				NWidget(NWID_VERTICAL), SetPIP(0, WidgetDimensions::unscaled.vsep_normal, 0),
					NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
						NWidget(NWID_VERTICAL), SetPIP(0, WidgetDimensions::unscaled.vsep_normal, 0),
							NWidget(WWT_TEXT, Colours::Invalid), SetStringTip(STR_GEO_MAP_RELIEF_LABEL), SetFill(1, 0),
							NWidget(WWT_DROPDOWN, Colours::Mauve, WID_GEO_RELIEF), SetToolTip(STR_GEO_MAP_RELIEF_TOOLTIP), SetFill(1, 0),
						EndContainer(),
						NWidget(NWID_VERTICAL), SetPIP(0, WidgetDimensions::unscaled.vsep_normal, 0),
							NWidget(WWT_TEXT, Colours::Invalid), SetStringTip(STR_GEO_MAP_DENSITY_LABEL), SetFill(1, 0),
							NWidget(WWT_DROPDOWN, Colours::Mauve, WID_GEO_DENSITY), SetToolTip(STR_GEO_MAP_DENSITY_TOOLTIP), SetFill(1, 0),
						EndContainer(),
					EndContainer(),
					NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
						NWidget(NWID_VERTICAL), SetPIP(0, WidgetDimensions::unscaled.vsep_normal, 0),
							NWidget(WWT_TEXT, Colours::Invalid), SetStringTip(STR_GEO_MAP_POPULATION_LABEL), SetFill(1, 0),
							NWidget(WWT_DROPDOWN, Colours::Mauve, WID_GEO_POPULATION), SetToolTip(STR_GEO_MAP_POPULATION_TOOLTIP), SetFill(1, 0),
						EndContainer(),
						NWidget(NWID_VERTICAL), SetPIP(0, WidgetDimensions::unscaled.vsep_normal, 0),
							NWidget(WWT_TEXT, Colours::Invalid), SetStringTip(STR_GEO_MAP_ROADS_LABEL), SetFill(1, 0),
							NWidget(WWT_DROPDOWN, Colours::Mauve, WID_GEO_ROADS), SetToolTip(STR_GEO_MAP_ROADS_TOOLTIP), SetFill(1, 0),
						EndContainer(),
					EndContainer(),
					NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
						NWidget(NWID_VERTICAL), SetPIP(0, WidgetDimensions::unscaled.vsep_normal, 0),
							NWidget(WWT_TEXT, Colours::Invalid), SetStringTip(STR_GEO_MAP_INDUSTRIES_LABEL), SetFill(1, 0),
							NWidget(WWT_DROPDOWN, Colours::Mauve, WID_GEO_INDUSTRIES), SetToolTip(STR_GEO_MAP_INDUSTRIES_TOOLTIP), SetFill(1, 0),
						EndContainer(),
						NWidget(NWID_VERTICAL), SetPIP(0, WidgetDimensions::unscaled.vsep_normal, 0),
							NWidget(WWT_TEXT, Colours::Invalid), SetStringTip(STR_GEO_MAP_RAILWAYS_LABEL), SetFill(1, 0),
							NWidget(WWT_DROPDOWN, Colours::Mauve, WID_GEO_RAILWAYS), SetToolTip(STR_GEO_MAP_RAILWAYS_TOOLTIP), SetFill(1, 0),
						EndContainer(),
					EndContainer(),
				EndContainer(),

				NWidget(WWT_EMPTY, Colours::Invalid, WID_GEO_INFO), SetMinimalSize(190, 0), SetFill(1, 1), SetResize(0, 1),

				NWidget(WWT_PUSHTXTBTN, Colours::Mauve, WID_GEO_PREVIEW), SetToolTip(STR_GEO_MAP_PREVIEW_TOOLTIP), SetFill(1, 0),
				NWidget(WWT_PUSHTXTBTN, Colours::Green, WID_GEO_START), SetMinimalTextLines(2, 0), SetStringTip(STR_GEO_MAP_START, STR_GEO_MAP_START_TOOLTIP), SetFill(1, 0),
			EndContainer(),
		EndContainer(),
		NWidget(NWID_HORIZONTAL),
			NWidget(NWID_SPACER), SetFill(1, 0), SetResize(1, 0),
			NWidget(WWT_RESIZEBOX, Colours::Mauve), SetResizeWidgetTypeTip(ResizeWidgetType::HideBevel, STR_TOOLTIP_RESIZE),
		EndContainer(),
	EndContainer(),
};

/** Window description. */
static WindowDesc _geo_map_desc(__FILE__, __LINE__,
	WindowPosition::Center, "geo_map", 820, 560,
	WindowClass::GameOptions, WindowClass::None,
	{},
	_nested_geo_map_widgets
);

static constexpr StringID _geo_road_names[] = {STR_GEO_MAP_ROADS_NONE, STR_GEO_MAP_ROADS_MAIN, STR_GEO_MAP_ROADS_MANY}; ///< Names of #GeoRoads.
static constexpr StringID _geo_industry_names[] = {STR_GEO_MAP_INDUSTRIES_RANDOM, STR_GEO_MAP_INDUSTRIES_REAL}; ///< Names of GeoMapSettings::industries.
static constexpr StringID _geo_railway_names[] = {STR_GEO_MAP_RAILWAYS_NONE, STR_GEO_MAP_RAILWAYS_PLAN}; ///< Names of GeoMapSettings::railways.
static constexpr StringID _geo_relief_names[] = {STR_GEO_MAP_RELIEF_LOW, STR_GEO_MAP_RELIEF_NORMAL, STR_GEO_MAP_RELIEF_HIGH}; ///< Names of #GeoRelief.
static constexpr StringID _geo_density_names[] = {STR_GEO_MAP_DENSITY_FEW, STR_GEO_MAP_DENSITY_NORMAL, STR_GEO_MAP_DENSITY_MANY}; ///< Names of #GeoTownDensity.

/** Window to choose a real place, and to make a map of it. */
struct GeoMapWindow : public Window {
	/** What to do when the elevation is complete. */
	enum class Action : uint8_t {
		None, ///< Nothing.
		Preview, ///< Show the preview.
		Start, ///< Use the map.
	};

	/** What the mouse is dragging. */
	enum class Drag : uint8_t {
		None, ///< Nothing.
		View, ///< The map of the earth.
		Area, ///< The area.
		Size, ///< A corner of the area.
	};

	static inline GeoMapSettings settings; ///< The chosen area, which is remembered when the window is closed.
	static inline GeoPoint view; ///< Position in the middle of the canvas.
	static inline uint view_zoom = 0; ///< Scale of the canvas; the earth is 256 * 2^view_zoom pixels wide.

	Action action = Action::None; ///< What to do when the elevation is complete.
	std::vector<GeoTileID> needed; ///< Elevation tiles that are needed for #action.
	size_t ready = 0; ///< Number of the needed tiles we have.
	Drag drag = Drag::None; ///< What the mouse is dragging.
	Point drag_pos{}; ///< Position of the mouse when we last handled the dragging.
	std::optional<GeoMap> map; ///< The result for the current settings.
	bool preview = false; ///< Whether the preview is shown.
	bool downloads_failed = false; ///< Whether a tile for the map of the earth could not be downloaded.
	size_t visible_tiles = 0; ///< Number of tiles in the map of the earth.
	size_t visible_ready = 0; ///< Number of tiles in the map of the earth we have.
	std::pair<size_t, size_t> shown_progress{}; ///< The progress of the map of the earth in the information.

	Dimension buffer_size{}; ///< Size of the pixels.
	std::vector<GeoColour> buffer; ///< Pixels of the canvas.
	bool buffer_valid = false; ///< Whether the pixels are up to date.
	uint64_t generation = 0; ///< Generation of the elevation tiles in the pixels.

	GeoMapWindow(Window *parent) : Window(_geo_map_desc)
	{
		this->parent = parent;
		if (view_zoom == 0) {
			/* Start with the Kanto region. */
			settings.rows = 1U << Clamp<uint>(_settings_newgame.game_creation.map_x, MIN_MAP_SIZE_BITS, GEO_MAX_MAP_BITS);
			settings.cols = 1U << Clamp<uint>(_settings_newgame.game_creation.map_y, MIN_MAP_SIZE_BITS, GEO_MAX_MAP_BITS);
			settings.centre = GeoProject(35.6, 139.6);
			settings.width_km = 130;
			view = settings.centre;
			view_zoom = 8;
		}
		settings.max_height = _settings_newgame.construction.map_height_limit == 0 ? MAX_MAP_HEIGHT_LIMIT : _settings_newgame.construction.map_height_limit;
		settings.Clamp();

		this->InitNested(GameOptionsWindowNumber::GeoMap);
		this->GetWidget<NWidgetCore>(WID_GEO_START)->disp_flags.Set(NWidgetDisplayFlag::Primary);
	}

	void Close([[maybe_unused]] int data = 0) override
	{
		CancelGeoTileRequests();
		TrimGeoTiles(0);
		this->Window::Close();
	}

	/** Get the part of the window in which the map is drawn. @return The part. */
	Rect GetCanvas() const
	{
		return this->GetWidget<NWidgetBase>(WID_GEO_CANVAS)->GetCurrentRect().Shrink(WidgetDimensions::scaled.bevel);
	}

	/** Get the number of pixels of the whole earth. @return The number. */
	static double GetViewSize()
	{
		return static_cast<double>(static_cast<uint64_t>(GEO_TILE_SIZE) << view_zoom);
	}

	/** Get the pixel of a position. @param canvas The canvas. @param pos The position. @return The pixel, in window coordinates. */
	static Point GetPixel(const Rect &canvas, const GeoPoint &pos)
	{
		auto to_int = [](double v) { return static_cast<int>(::Clamp(std::floor(v), -1e6, 1e6)); };
		return {canvas.left + canvas.Width() / 2 + to_int((pos.x - view.x) * GetViewSize()), canvas.top + canvas.Height() / 2 + to_int((pos.y - view.y) * GetViewSize())};
	}

	/** Get the area on the canvas. @param canvas The canvas. @return The area, in window coordinates. */
	static Rect GetArea(const Rect &canvas)
	{
		const double w = settings.GetWidth() / 2;
		const double h = settings.GetHeight() / 2;
		const Point first = GetPixel(canvas, {settings.centre.x - w, settings.centre.y - h});
		const Point last = GetPixel(canvas, {settings.centre.x + w, settings.centre.y + h});
		return {first.x, first.y, last.x, last.y};
	}

	/** Get the size of the corners of the area, which can be dragged. @return The size in pixels. */
	static int GetCornerSize()
	{
		return ScaleGUITrad(6);
	}

	/** Keep the view on the earth. */
	void ViewChanged()
	{
		view_zoom = ::Clamp(view_zoom, GEO_MIN_VIEW_ZOOM, GEO_MAX_VIEW_ZOOM);
		view.x = ::Clamp(view.x, 0.0, 1.0);
		view.y = ::Clamp(view.y, 0.0, 1.0);
		this->buffer_valid = false;
		this->SetWidgetDisabledState(WID_GEO_ZOOM_IN, this->preview || view_zoom == GEO_MAX_VIEW_ZOOM);
		this->SetWidgetDisabledState(WID_GEO_ZOOM_OUT, this->preview || view_zoom == GEO_MIN_VIEW_ZOOM);
		this->SetDirty();
	}

	/** The result has to be made again, as the settings changed. */
	void SettingsChanged()
	{
		settings.Clamp();
		this->map.reset();
		this->StopAction();
		if (this->preview) this->StartAction(Action::Preview);
		this->ViewChanged();
	}

	/** Forget about what we wanted to do with the map. */
	void StopAction()
	{
		if (this->action == Action::None) return;
		this->action = Action::None;
		this->needed.clear();
		CancelGeoTileRequests();
	}

	/** Get the elevation, and do something with the map then. @param action What to do. */
	void StartAction(Action action)
	{
		CancelGeoTileRequests();
		this->action = action;
		this->needed = settings.GetTiles();
		this->ready = 0;
		if (this->map.has_value()) {
			this->FinishAction();
			return;
		}
		for (const GeoTileID &id : this->needed) RequestGeoTile(id, true);
		this->SetDirty();
	}

	/** Do what we wanted to do with the map. */
	void FinishAction()
	{
		const Action action = this->action;
		this->action = Action::None;
		this->needed.clear();

		if (!this->map.has_value()) this->map = BuildGeoMap(settings);
		if (!this->map.has_value()) {
			ShowErrorMessage(GetEncodedString(STR_GEO_MAP_ERROR_DOWNLOAD), {}, WarningLevel::Error);
			this->SetDirty();
			return;
		}

		if (action == Action::Preview) {
			this->preview = true;
			this->ViewChanged();
			return;
		}

		auto filename = SaveGeoMap(settings, *this->map);
		if (!filename.has_value()) {
			ShowErrorMessage(GetEncodedString(STR_GEO_MAP_ERROR_SAVE), {}, WarningLevel::Error);
			this->SetDirty();
			return;
		}

		_settings_newgame.game_creation.map_x = FindFirstBit(this->map->rows);
		_settings_newgame.game_creation.map_y = FindFirstBit(this->map->cols);
		_settings_newgame.game_creation.heightmap_height = this->map->height_levels;
		_settings_newgame.game_creation.heightmap_rotation = HM_CLOCKWISE;
		_file_to_saveload.SetMode(FIOS_TYPE_PNG, SaveLoadOperation::Load);
		_file_to_saveload.name = std::move(*filename);
		_file_to_saveload.title = GetEncodedString(STR_GEO_MAP_TITLE, static_cast<uint>(std::lround(settings.width_km)));
		this->Close();
		ShowHeightmapLoad();
	}

	void OnRealtimeTick([[maybe_unused]] uint delta_ms) override
	{
		if (this->action != Action::None) {
			size_t ready = 0;
			bool failed = false;
			for (const GeoTileID &id : this->needed) {
				switch (RequestGeoTile(id)) {
					case GeoTileState::Ready: ready++; break;
					case GeoTileState::Failed: failed = true; break;
					default: break;
				}
			}
			if (failed) {
				this->StopAction();
				ShowErrorMessage(GetEncodedString(STR_GEO_MAP_ERROR_DOWNLOAD), {}, WarningLevel::Error);
				this->SetDirty();
				return;
			}
			if (ready != this->ready) {
				this->ready = ready;
				this->SetWidgetDirty(WID_GEO_INFO);
			}
			if (ready == this->needed.size()) {
				this->FinishAction();
				return;
			}
		}

		if (!this->preview && (this->generation != GetGeoTileGeneration())) {
			this->buffer_valid = false;
			this->SetWidgetDirty(WID_GEO_CANVAS);
		}

		/* The canvas counts the tiles when it is drawn. */
		if (const std::pair progress{this->visible_ready, this->visible_tiles}; this->shown_progress != progress) {
			this->shown_progress = progress;
			this->SetWidgetDirty(WID_GEO_INFO);
		}
	}

	/** Draw the lakes and rivers of the earth into the buffer. @param origin Position of the first pixel. */
	void DrawWater(const GeoPoint &origin)
	{
		const int width = this->buffer_size.width;
		const int height = this->buffer_size.height;
		const double size = GetViewSize();
		const GeoColour colour = GetGeoColour(-1, 0);
		auto is_visible = [&](const GeoWater &item) {
			return item.max.x >= origin.x && item.max.y >= origin.y && item.min.x < origin.x + width / size && item.min.y < origin.y + height / size;
		};

		std::vector<double> crossings;
		for (const GeoWater &lake : GetGeoLakes()) {
			if (!is_visible(lake) || (lake.max.x - lake.min.x) * size < 1) continue;
			const int first = std::max(0, static_cast<int>((lake.min.y - origin.y) * size));
			const int last = std::min(height - 1, static_cast<int>((lake.max.y - origin.y) * size));
			for (int y = first; y <= last; y++) {
				const double line = origin.y + (y + 0.5) / size;
				crossings.clear();
				for (size_t i = 0; i < lake.points.size(); i++) {
					const GeoPoint &a = lake.points[i];
					const GeoPoint &b = lake.points[(i + 1) % lake.points.size()];
					if ((a.y <= line) != (b.y <= line)) crossings.push_back(((a.x + (line - a.y) / (b.y - a.y) * (b.x - a.x)) - origin.x) * size);
				}
				std::ranges::sort(crossings);
				for (size_t i = 0; i + 1 < crossings.size(); i += 2) {
					const int begin = static_cast<int>(::Clamp(crossings[i] + 0.5, 0.0, static_cast<double>(width)));
					const int end = static_cast<int>(::Clamp(crossings[i + 1] + 0.5, 0.0, static_cast<double>(width)));
					std::fill(this->buffer.begin() + static_cast<size_t>(y) * width + begin, this->buffer.begin() + static_cast<size_t>(y) * width + end, colour);
				}
			}
		}

		/* The same rivers as on a map of this scale, when a pixel is a map tile. */
		const double min_length = GetGeoRiverLength(1000 / (GeoWidthOfKm(1, view.y) * size));
		for (const GeoWater &river : GetGeoRivers()) {
			if (river.importance < min_length || !is_visible(river)) continue;
			for (size_t i = 1; i < river.points.size(); i++) {
				const double x = (river.points[i - 1].x - origin.x) * size;
				const double y = (river.points[i - 1].y - origin.y) * size;
				const double dx = (river.points[i].x - river.points[i - 1].x) * size;
				const double dy = (river.points[i].y - river.points[i - 1].y) * size;
				if (std::max(x, x + dx) < 0 || std::max(y, y + dy) < 0 || std::min(x, x + dx) >= width || std::min(y, y + dy) >= height) continue;
				const int steps = static_cast<int>(std::ceil(std::max({std::abs(dx), std::abs(dy), 1.0})));
				for (int j = 0; j <= steps; j++) {
					const int px = static_cast<int>(std::floor(x + dx * j / steps));
					const int py = static_cast<int>(std::floor(y + dy * j / steps));
					if (IsInsideMM(px, 0, width) && IsInsideMM(py, 0, height)) this->buffer[static_cast<size_t>(py) * width + px] = colour;
				}
			}
		}
	}

	/** Draw the earth into the buffer. */
	void DrawEarth()
	{
		this->generation = GetGeoTileGeneration();
		this->downloads_failed = false;
		this->visible_tiles = 0;
		this->visible_ready = 0;

		const int width = this->buffer_size.width;
		const int height = this->buffer_size.height;
		const uint tile_zoom = std::min(view_zoom, GEO_MAX_ZOOM);
		const int64_t left = static_cast<int64_t>(std::floor(view.x * GetViewSize())) - width / 2;
		const int64_t top = static_cast<int64_t>(std::floor(view.y * GetViewSize())) - height / 2;
		const int64_t count = 1LL << tile_zoom;
		const int64_t size = static_cast<int64_t>(GEO_TILE_SIZE) << (view_zoom - tile_zoom);

		std::ranges::fill(this->buffer, GeoColour{Colour(24, 28, 36).data, PC_BLACK});

		for (int64_t ty = std::max<int64_t>(0, DivTowardsNegativeInf<int64_t>(top, size)); ty < count && ty * size < top + height; ty++) {
			for (int64_t tx = std::max<int64_t>(0, DivTowardsNegativeInf<int64_t>(left, size)); tx < count && tx * size < left + width; tx++) {
				GeoTileID id{static_cast<uint8_t>(tile_zoom), static_cast<uint32_t>(tx), static_cast<uint32_t>(ty)};
				/* While the map is being made, all downloads are for the map. */
				if (this->action == Action::None && RequestGeoTile(id) == GeoTileState::Failed) this->downloads_failed = true;

				/* Use a less detailed tile as long as the right one is not available. */
				const GeoTile *tile = GetGeoTile(id);
				this->visible_tiles++;
				if (tile != nullptr) this->visible_ready++;
				uint shift = view_zoom - tile_zoom;
				while (tile == nullptr && id.zoom > 0) {
					id = {static_cast<uint8_t>(id.zoom - 1), id.x / 2, id.y / 2};
					shift++;
					tile = GetGeoTile(id);
				}
				if (tile == nullptr) continue;

				const int64_t origin_x = static_cast<int64_t>(id.x) * (static_cast<int64_t>(GEO_TILE_SIZE) << shift);
				const int64_t origin_y = static_cast<int64_t>(id.y) * (static_cast<int64_t>(GEO_TILE_SIZE) << shift);
				/* Width of a pixel of the tile in metres, to get the slope. */
				const float metres = static_cast<float>(1000 / (GeoWidthOfKm(1, (ty + 0.5) / count) * GEO_TILE_SIZE * (1ULL << id.zoom)));
				for (int64_t y = std::max(top, ty * size); y < std::min(top + height, (ty + 1) * size); y++) {
					GeoColour *dst = &this->buffer[(y - top) * width];
					const uint py = static_cast<uint>((y - origin_y) >> shift);
					for (int64_t x = std::max(left, tx * size); x < std::min(left + width, (tx + 1) * size); x++) {
						const uint px = static_cast<uint>((x - origin_x) >> shift);
						const float elevation = tile->Get(px, py);
						if (elevation <= 0) {
							dst[x - left] = GetGeoColour(-1, 0);
							continue;
						}
						/* Light from the north west. */
						const float slope = elevation - tile->Get(px > 0 ? px - 1 : px, py > 0 ? py - 1 : py);
						dst[x - left] = GetGeoColour(std::sqrt(elevation / 4000), ::Clamp(slope / metres * 2.5f, -0.5f, 0.4f));
					}
				}
			}
		}
		this->DrawWater({left / GetViewSize(), top / GetViewSize()});
		TrimGeoTiles(std::max<size_t>(GEO_TILES_IN_MEMORY, this->needed.size() + 100));
	}

	/** Get the part of the canvas with the preview. @param canvas The canvas. @return The part. */
	Rect GetPreview(const Rect &canvas) const
	{
		const double scale = std::min(static_cast<double>(canvas.Width()) / this->map->cols, static_cast<double>(canvas.Height()) / this->map->rows);
		const int width = std::max(1, static_cast<int>(this->map->cols * scale));
		const int height = std::max(1, static_cast<int>(this->map->rows * scale));
		return Rect{0, 0, width - 1, height - 1}.Translate(canvas.left + (canvas.Width() - width) / 2, canvas.top + (canvas.Height() - height) / 2);
	}

	/** Draw the preview into the buffer. */
	void DrawPreview()
	{
		const int width = this->buffer_size.width;
		const int height = this->buffer_size.height;
		std::ranges::fill(this->buffer, GeoColour{Colour(24, 28, 36).data, PC_BLACK});
		const Rect r = this->GetPreview({0, 0, width - 1, height - 1});
		for (int y = r.top; y <= r.bottom; y++) {
			const size_t row = static_cast<size_t>(y - r.top) * this->map->rows / r.Height();
			for (int x = r.left; x <= r.right; x++) {
				const size_t col = static_cast<size_t>(x - r.left) * this->map->cols / r.Width();
				const size_t pos = row * this->map->cols + col;
				const int level = this->map->levels[pos];
				if (level == 0 || this->map->water[pos] != to_underlying(GeoWaterType::None)) {
					this->buffer[y * width + x] = GetGeoColour(-1, 0);
					continue;
				}
				const int slope = level - this->map->levels[(row > 0 ? pos - this->map->cols : pos) - (col > 0 ? 1 : 0)];
				this->buffer[y * width + x] = GetGeoColour(static_cast<float>(level - 1) / std::max(1U, this->map->height_levels), ::Clamp(slope * 0.18f, -0.4f, 0.35f),
					static_cast<GeoLandUse>(this->map->land[pos]));
			}
		}

		const double scale = static_cast<double>(r.Width()) / this->map->cols;
		auto get_point = [&](uint32_t tile) {
			return Point{r.left + static_cast<int>((tile % this->map->cols + 0.5) * scale), r.top + static_cast<int>((tile / this->map->cols + 0.5) * scale)};
		};
		auto draw_line = [&](std::span<const uint32_t> tiles, const GeoColour &colour) {
			for (size_t i = 1; i < tiles.size(); i++) {
				const Point a = get_point(tiles[i - 1]);
				const Point b = get_point(tiles[i]);
				const int steps = std::max({std::abs(b.x - a.x), std::abs(b.y - a.y), 1});
				for (int j = 0; j <= steps; j++) this->buffer[(a.y + (b.y - a.y) * j / steps) * width + a.x + (b.x - a.x) * j / steps] = colour;
			}
		};
		for (const auto &road : this->map->roads) draw_line(road, {Colour(236, 232, 220).data, PC_WHITE});
		for (const GeoMapRailway &railway : this->map->railways) draw_line(railway.tiles, railway.main ? GeoColour{Colour(200, 30, 30).data, PC_RED} : GeoColour{Colour(226, 120, 30).data, PC_ORANGE});
	}

	/**
	 * Draw the names of towns, as long as there is space for them.
	 * @param canvas The canvas.
	 * @param count Number of towns.
	 * @param get Function to get the name and the pixel of a town; no name to skip it.
	 * @param max_labels Maximum number of names to draw.
	 */
	template <typename F>
	static void DrawLabels(const Rect &canvas, size_t count, F get, size_t max_labels)
	{
		std::vector<Rect> used;
		const int height = GetCharacterHeight(FontSize::Small);
		const int dot = std::max(1, ScaleGUITrad(1));
		for (size_t i = 0; i < count && used.size() < max_labels; i++) {
			const auto [name, pt] = get(i);
			if (name.empty() || !IsInsideBS(pt.x, canvas.left, canvas.Width()) || !IsInsideBS(pt.y, canvas.top, canvas.Height())) continue;

			const int width = GetStringBoundingBox(name, FontSize::Small).width + dot * 4;
			Rect label{0, 0, width - 1, height};
			label = label.Translate(pt.x - width / 2, pt.y - height - dot * 4);
			if (std::ranges::any_of(used, [&](const Rect &o) {
				return label.left <= o.right && o.left <= label.right && label.top <= o.bottom && o.top <= label.bottom + dot * 4;
			})) continue;

			used.push_back(label);
			GfxFillRect(pt.x - dot - 1, pt.y - dot - 1, pt.x + dot + 1, pt.y + dot + 1, PC_BLACK);
			GfxFillRect(pt.x - dot, pt.y - dot, pt.x + dot, pt.y + dot, PC_WHITE);
			GfxFillRect(label, PC_BLACK);
			DrawString(label.left, label.right, label.top, name, TextColour::White, AlignmentH::Centre, false, FontSize::Small);
		}
	}

	/** Draw the canvas. @param r The canvas. */
	void DrawCanvas(const Rect &r)
	{
		const Dimension size = maxdim({1, 1}, {static_cast<uint>(r.Width()), static_cast<uint>(r.Height())});
		if (size != this->buffer_size) {
			this->buffer_size = size;
			this->buffer_valid = false;
		}
		if (!this->buffer_valid) {
			this->buffer.resize(static_cast<size_t>(size.width) * size.height);
			if (this->preview && this->map.has_value()) {
				this->DrawPreview();
			} else {
				this->DrawEarth();
			}
			this->buffer_valid = true;
		}

		DrawPixelInfo dpi;
		if (!FillDrawPixelInfo(&dpi, r)) return;
		AutoRestoreBackup dpi_backup(_cur_dpi, &dpi);

		/* From here on, positions are relative to the canvas. */
		Blitter *blitter = BlitterFactory::GetCurrentBlitter();
		for (int y = 0; y < dpi.height; y++) {
			for (int x = 0; x < dpi.width; x++) {
				const GeoColour &c = this->buffer[static_cast<size_t>(y + dpi.top) * size.width + x + dpi.left];
				blitter->SetPixel32(dpi.dst_ptr, x, y, c.colour8, c.colour32);
			}
		}

		const Rect canvas{0, 0, static_cast<int>(size.width) - 1, static_cast<int>(size.height) - 1};
		if (this->preview && this->map.has_value()) {
			const Rect area = this->GetPreview(canvas);
			DrawLabels(canvas, this->map->towns.size(), [&](size_t i) {
				const GeoMapTown &town = this->map->towns[i];
				return std::pair<std::string_view, Point>{town.name, {area.left + static_cast<int>(town.x * area.Width()), area.top + static_cast<int>(town.y * area.Height())}};
			}, 200);
			return;
		}

		const std::vector<GeoTown> &towns = GetGeoTowns();
		DrawLabels(canvas, towns.size(), [&](size_t i) {
			const GeoTown &town = towns[i];
			/* Wards are only shown when zoomed in. */
			const GeoTown::Level unused = view_zoom >= 11 ? GeoTown::Level::Coarse : GeoTown::Level::Fine;
			if (town.level == unused) return std::pair<std::string_view, Point>{};
			return std::pair<std::string_view, Point>{town.name, GetPixel(canvas, town.pos)};
		}, 60);

		const Rect area = GetArea(canvas);
		const int line = std::max(1, ScaleGUITrad(2));
		auto frame = [&](const Rect &f, int thickness, PixelColour colour) {
			GfxFillRect(f.left, f.top, f.right, f.top + thickness - 1, colour);
			GfxFillRect(f.left, f.bottom - thickness + 1, f.right, f.bottom, colour);
			GfxFillRect(f.left, f.top, f.left + thickness - 1, f.bottom, colour);
			GfxFillRect(f.right - thickness + 1, f.top, f.right, f.bottom, colour);
		};
		frame(area.Expand(line), line * 3, PC_BLACK);
		frame(area, line, PC_YELLOW);
		const int corner = GetCornerSize() / 2;
		for (int x : {area.left, area.right}) {
			for (int y : {area.top, area.bottom}) {
				GfxFillRect(x - corner - 1, y - corner - 1, x + corner + 1, y + corner + 1, PC_BLACK);
				GfxFillRect(x - corner, y - corner, x + corner, y + corner, PC_YELLOW);
			}
		}
	}

	/** Get the text about the area. @return The text. */
	std::string GetInfo() const
	{
		std::string text = GetString(STR_GEO_MAP_INFO_SCALE, static_cast<uint>(std::lround(settings.GetMetresPerTile())),
			static_cast<uint>(std::lround(settings.width_km)), static_cast<uint>(std::lround(settings.width_km * settings.rows / settings.cols)));
		if (this->action != Action::None) {
			text += GetString(STR_GEO_MAP_INFO_DOWNLOADING, this->ready, this->needed.size());
		} else if (this->map.has_value()) {
			text += GetString(STR_GEO_MAP_INFO_RESULT, static_cast<uint>(std::lround(this->map->highest)), this->map->height_levels, this->map->towns.size());
		} else if (this->downloads_failed) {
			text += GetString(STR_GEO_MAP_INFO_OFFLINE);
		} else if (this->visible_ready < this->visible_tiles) {
			text += GetString(STR_GEO_MAP_INFO_DOWNLOADING, this->visible_ready, this->visible_tiles);
		} else {
			text += GetString(STR_GEO_MAP_INFO_HELP);
		}
		return text;
	}

	std::string GetWidgetString(WidgetID widget, StringID stringid) const override
	{
		switch (widget) {
			case WID_GEO_WIDTH: return GetString(STR_GEO_MAP_WIDTH, static_cast<uint>(std::lround(settings.width_km)));
			case WID_GEO_COLS: return GetString(STR_GEO_MAP_COLS, settings.cols);
			case WID_GEO_ROWS: return GetString(STR_GEO_MAP_ROWS, settings.rows);
			case WID_GEO_RELIEF: return GetString(_geo_relief_names[to_underlying(settings.relief)]);
			case WID_GEO_DENSITY: return GetString(_geo_density_names[to_underlying(settings.density)]);
			case WID_GEO_POPULATION: return GetString(STR_GEO_MAP_POPULATION, settings.max_population);
			case WID_GEO_ROADS: return GetString(_geo_road_names[to_underlying(settings.roads)]);
			case WID_GEO_INDUSTRIES: return GetString(_geo_industry_names[settings.industries ? 1 : 0]);
			case WID_GEO_RAILWAYS: return GetString(_geo_railway_names[settings.railways ? 1 : 0]);
			case WID_GEO_PREVIEW: return GetString(this->preview ? STR_GEO_MAP_BACK : STR_GEO_MAP_PREVIEW);
			default: return this->Window::GetWidgetString(widget, stringid);
		}
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, [[maybe_unused]] const Dimension &padding, [[maybe_unused]] Dimension &fill, [[maybe_unused]] Dimension &resize) override
	{
		auto fit = [&](std::initializer_list<std::string> strings) {
			for (const std::string &str : strings) {
				Dimension d = GetStringBoundingBox(str);
				d.width += padding.width;
				d.height += padding.height;
				size = maxdim(size, d);
			}
		};
		switch (widget) {
			case WID_GEO_COLS: fit({GetString(STR_GEO_MAP_COLS, 1U << GEO_MAX_MAP_BITS)}); break;
			case WID_GEO_ROWS: fit({GetString(STR_GEO_MAP_ROWS, 1U << GEO_MAX_MAP_BITS)}); break;
			case WID_GEO_WIDTH: fit({GetString(STR_GEO_MAP_WIDTH, 99999)}); break;
			case WID_GEO_PREVIEW: fit({GetString(STR_GEO_MAP_PREVIEW), GetString(STR_GEO_MAP_BACK)}); break;
			case WID_GEO_ROADS: fit({GetString(STR_GEO_MAP_ROADS_NONE), GetString(STR_GEO_MAP_ROADS_MAIN), GetString(STR_GEO_MAP_ROADS_MANY)}); break;
			case WID_GEO_INDUSTRIES: fit({GetString(STR_GEO_MAP_INDUSTRIES_RANDOM), GetString(STR_GEO_MAP_INDUSTRIES_REAL)}); break;
			case WID_GEO_RAILWAYS: fit({GetString(STR_GEO_MAP_RAILWAYS_NONE), GetString(STR_GEO_MAP_RAILWAYS_PLAN)}); break;
			case WID_GEO_INFO: {
				/* The longest texts need to fit. */
				const std::string scale = GetString(STR_GEO_MAP_INFO_SCALE, 9999, 99999, 99999);
				for (const std::string &str : {scale + GetString(STR_GEO_MAP_INFO_HELP), scale + GetString(STR_GEO_MAP_INFO_RESULT, 8888, 888, 8888), scale + GetString(STR_GEO_MAP_INFO_OFFLINE)}) {
					size.height = std::max<uint>(size.height, GetStringHeight(str, size.width));
				}
				break;
			}
			case WID_GEO_SOURCES:
				size.height = std::max<uint>(size.height, GetCharacterHeight(FontSize::Small) * 2);
				break;
		}
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		switch (widget) {
			case WID_GEO_CANVAS:
				const_cast<GeoMapWindow *>(this)->DrawCanvas(r.Shrink(WidgetDimensions::scaled.bevel));
				break;
			case WID_GEO_INFO:
				DrawStringMultiLineWithClipping(r, this->GetInfo(), TextColour::Black);
				break;
			case WID_GEO_SOURCES:
				DrawStringMultiLineWithClipping(r, GetString(STR_GEO_MAP_SOURCES), TextColour::Black, {AlignmentH::Start, AlignmentV::Top}, false, FontSize::Small);
				break;
		}
	}

	/** Change the scale of the map of the earth. @param delta Number of steps to zoom in. @param pt Position that does not move. */
	void Zoom(int delta, Point pt)
	{
		if (this->preview) return;
		const Rect canvas = this->GetCanvas();
		const double dx = pt.x - canvas.left - canvas.Width() / 2;
		const double dy = pt.y - canvas.top - canvas.Height() / 2;
		const GeoPoint fixed{view.x + dx / GetViewSize(), view.y + dy / GetViewSize()};
		view_zoom = static_cast<uint>(::Clamp<int>(static_cast<int>(view_zoom) + delta, GEO_MIN_VIEW_ZOOM, GEO_MAX_VIEW_ZOOM));
		view = {fixed.x - dx / GetViewSize(), fixed.y - dy / GetViewSize()};
		/* What we do not show any more does not need to be downloaded. */
		if (this->action == Action::None) CancelGeoTileRequests();
		this->ViewChanged();
	}

	/** Show the whole area on the map of the earth. */
	void ShowArea()
	{
		view = settings.centre;
		const Rect canvas = this->GetCanvas();
		view_zoom = GEO_MAX_VIEW_ZOOM;
		while (view_zoom > GEO_MIN_VIEW_ZOOM && (settings.GetWidth() * GetViewSize() > canvas.Width() * 0.85 || settings.GetHeight() * GetViewSize() > canvas.Height() * 0.85)) view_zoom--;
		if (this->action == Action::None) CancelGeoTileRequests();
		this->ViewChanged();
	}

	void OnMouseWheel(int wheel, WidgetID widget) override
	{
		if (widget != WID_GEO_CANVAS || _settings_client.gui.scrollwheel_scrolling == ScrollWheelScrolling::Off) return;
		this->Zoom(wheel < 0 ? 1 : -1, {_cursor.pos.x - this->left, _cursor.pos.y - this->top});
	}

	void OnMouseLoop() override
	{
		if (this->drag == Drag::None) return;
		if (!_left_button_down) {
			this->drag = Drag::None;
			return;
		}

		const Point delta{_cursor.pos.x - this->drag_pos.x, _cursor.pos.y - this->drag_pos.y};
		if (delta.x == 0 && delta.y == 0) return;
		this->drag_pos = _cursor.pos;
		switch (this->drag) {
			case Drag::View:
				view.x -= delta.x / GetViewSize();
				view.y -= delta.y / GetViewSize();
				this->ViewChanged();
				break;

			case Drag::Area:
				settings.centre.x += delta.x / GetViewSize();
				settings.centre.y += delta.y / GetViewSize();
				this->SettingsChanged();
				break;

			case Drag::Size: {
				/* The middle stays where it is. */
				const Rect canvas = this->GetCanvas();
				const Point centre = GetPixel(canvas, settings.centre);
				const double x = std::abs(_cursor.pos.x - this->left - centre.x);
				const double y = std::abs(_cursor.pos.y - this->top - centre.y) * settings.cols / settings.rows;
				settings.width_km = std::max(1.0, std::round(std::max(x, y) * 2 / GetViewSize() / GeoWidthOfKm(1, settings.centre.y)));
				this->SettingsChanged();
				break;
			}

			default: NOT_REACHED();
		}
	}

	void OnClick(Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		switch (widget) {
			case WID_GEO_CANVAS: {
				if (this->preview) break;
				const Rect area = GetArea(this->GetCanvas());
				const int corner = GetCornerSize();
				const bool near_x = std::abs(pt.x - area.left) <= corner || std::abs(pt.x - area.right) <= corner;
				const bool near_y = std::abs(pt.y - area.top) <= corner || std::abs(pt.y - area.bottom) <= corner;
				if (click_count > 1) {
					/* Move the area to the mouse. */
					const Rect canvas = this->GetCanvas();
					settings.centre = {view.x + (pt.x - canvas.left - canvas.Width() / 2) / GetViewSize(), view.y + (pt.y - canvas.top - canvas.Height() / 2) / GetViewSize()};
					this->SettingsChanged();
					break;
				}
				this->drag = near_x && near_y ? Drag::Size : area.Contains(pt) ? Drag::Area : Drag::View;
				this->drag_pos = _cursor.pos;
				break;
			}

			case WID_GEO_PLACE: {
				DropDownList list;
				const auto &places = GetGeoPlaces();
				for (size_t i = 0; i < places.size(); i++) {
					list.push_back(MakeDropDownListIndentStringItem(places[i].level, std::string{places[i].name}, static_cast<int>(i)));
				}
				if (!list.empty()) ShowDropDownList(this, std::move(list), -1, widget);
				break;
			}

			case WID_GEO_ZOOM_IN:
			case WID_GEO_ZOOM_OUT: {
				const Rect canvas = this->GetCanvas();
				this->Zoom(widget == WID_GEO_ZOOM_IN ? 1 : -1, {canvas.left + canvas.Width() / 2, canvas.top + canvas.Height() / 2});
				break;
			}

			case WID_GEO_WIDTH_DOWN:
			case WID_GEO_WIDTH_UP: {
				/* About 10%, in round numbers. */
				const double step = settings.width_km < 50 ? 1 : settings.width_km < 200 ? 5 : settings.width_km < 1000 ? 20 : 100;
				const double value = settings.width_km / step;
				settings.width_km = (widget == WID_GEO_WIDTH_UP ? std::floor(value + 1.001) : std::ceil(value - 1.001)) * step;
				this->SettingsChanged();
				break;
			}

			case WID_GEO_WIDTH:
				ShowQueryString(GetString(STR_JUST_INT, static_cast<uint>(std::lround(settings.width_km))), STR_GEO_MAP_WIDTH_QUERY, 6, this, CS_NUMERAL, {});
				break;

			case WID_GEO_COLS:
			case WID_GEO_ROWS: {
				DropDownList list;
				for (uint i = MIN_MAP_SIZE_BITS; i <= GEO_MAX_MAP_BITS; i++) {
					list.push_back(MakeDropDownListStringItem(GetString(widget == WID_GEO_COLS ? STR_GEO_MAP_COLS : STR_GEO_MAP_ROWS, 1U << i), static_cast<int>(i)));
				}
				ShowDropDownList(this, std::move(list), FindFirstBit(widget == WID_GEO_COLS ? settings.cols : settings.rows), widget);
				break;
			}

			case WID_GEO_RELIEF:
				ShowDropDownMenu(this, _geo_relief_names, to_underlying(settings.relief), widget, 0, 0);
				break;

			case WID_GEO_ROADS:
				ShowDropDownMenu(this, _geo_road_names, to_underlying(settings.roads), widget, 0, 0);
				break;

			case WID_GEO_INDUSTRIES:
				ShowDropDownMenu(this, _geo_industry_names, settings.industries ? 1 : 0, widget, 0, 0);
				break;

			case WID_GEO_RAILWAYS:
				ShowDropDownMenu(this, _geo_railway_names, settings.railways ? 1 : 0, widget, 0, 0);
				break;

			case WID_GEO_DENSITY:
				ShowDropDownMenu(this, _geo_density_names, to_underlying(settings.density), widget, 0, 0);
				break;

			case WID_GEO_POPULATION: {
				DropDownList list;
				for (uint population : GEO_POPULATIONS) {
					list.push_back(MakeDropDownListStringItem(GetString(STR_GEO_MAP_POPULATION, population), static_cast<int>(population)));
				}
				ShowDropDownList(this, std::move(list), settings.max_population, widget);
				break;
			}

			case WID_GEO_PREVIEW:
				if (this->preview) {
					this->preview = false;
					this->StopAction();
					this->ViewChanged();
				} else {
					this->StartAction(Action::Preview);
				}
				break;

			case WID_GEO_START:
				this->StartAction(Action::Start);
				break;
		}
	}

	void OnDropdownSelect(WidgetID widget, int index, [[maybe_unused]] int click_result) override
	{
		switch (widget) {
			case WID_GEO_PLACE: {
				const GeoPlace &place = GetGeoPlaces()[index];
				settings.centre = place.centre;
				settings.width_km = place.width_km * std::max(1.0, static_cast<double>(settings.cols) / settings.rows);
				this->SettingsChanged();
				this->ShowArea();
				return;
			}
			case WID_GEO_COLS: settings.cols = 1U << index; break;
			case WID_GEO_ROWS: settings.rows = 1U << index; break;
			case WID_GEO_RELIEF: settings.relief = static_cast<GeoRelief>(index); break;
			case WID_GEO_DENSITY: settings.density = static_cast<GeoTownDensity>(index); break;
			case WID_GEO_POPULATION: settings.max_population = index; break;
			case WID_GEO_ROADS: settings.roads = static_cast<GeoRoads>(index); break;
			case WID_GEO_INDUSTRIES: settings.industries = index != 0; break;
			case WID_GEO_RAILWAYS: settings.railways = index != 0; break;
			default: return;
		}
		this->SettingsChanged();
	}

	void OnQueryTextFinished(std::optional<std::string> str) override
	{
		if (!str.has_value()) return;
		auto value = ParseInteger<uint>(*str, 10, true);
		if (!value.has_value() || *value == 0) return;
		settings.width_km = *value;
		this->SettingsChanged();
		this->ShowArea();
	}

	void OnResize() override
	{
		this->buffer_valid = false;
	}
};

/**
 * Show the window to make a map of a real place.
 * @param parent The window with the settings of the new game.
 */
void ShowGeoMapWindow(Window *parent)
{
	CloseWindowByClass(WindowClass::GameOptions);
	new GeoMapWindow(parent);
}
