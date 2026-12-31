/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file terraform_gui.cpp GUI related to terraforming the map. */

#include "stdafx.h"
#include "tilearea_type.h"
#include "error.h"
#include "station_cmd.h"
#include "core/backup_type.hpp"
#include "clear_map.h"
#include "company_func.h"
#include "company_base.h"
#include "house.h"
#include "gui.h"
#include "window_gui.h"
#include "window_func.h"
#include "viewport_func.h"
#include "command_func.h"
#include "signs_func.h"
#include "sound_func.h"
#include "base_station_base.h"
#include "textbuf_gui.h"
#include "genworld.h"
#include "tree_map.h"
#include "landscape_cmd.h"
#include "landscape_type.h"
#include "tilehighlight_func.h"
#include "strings_func.h"
#include "newgrf_object.h"
#include "object.h"
#include "object_cmd.h"
#include "hotkeys.h"
#include "engine_base.h"
#include "engine_override.h"
#include "terraform_gui.h"
#include "cheat_func.h"
#include "zoom_func.h"
#include "road_gui.h"
#include "town.h"
#include "terraform_cmd.h"
#include "underground_rail.h"
#include "underground_road.h"
#include "elevated_rail.h"
#include "scope.h"
#include "tunnelbridge_cmd.h"
#include "dropdown_common_type.h"
#include "dropdown_func.h"
#include "core/geometry_func.hpp"

#include "widgets/terraform_widget.h"

#include "table/strings.h"

#include "safeguards.h"

enum DemolishConfirmMode {
	DCM_OFF,
	DCM_INDUSTRY,
	DCM_INDUSTRY_RAIL_STATION,
};

void CcTerraform(const CommandCost &result, TileIndex tile)
{
	if (result.Succeeded()) {
		if (_settings_client.sound.confirm) SndPlayTileFx(SND_1F_CONSTRUCTION_OTHER, tile);
	} else {
		TileIndex err_tile = result.GetTile();
		if (err_tile == INVALID_TILE || IsValidTile(err_tile)) {
			SetRedErrorSquare(err_tile);
		}
	}
}


/**
 * Scenario editor command that generates desert areas.
 * @param end The end tile of the map drag.
 * @param start The start tile of the map drag.
 */
static void GenerateDesertArea(TileIndex end, TileIndex start)
{
	if (_game_mode != GameMode::Editor) return;

	Backup<bool> old_generating_world(_generating_world, true, FILE_LINE);

	TileArea ta(start, end);
	for (TileIndex tile : ta) {
		SetTropicZone(tile, (_ctrl_pressed) ? TropicZone::Normal : TropicZone::Desert);
		Command<Commands::LandscapeClear>::Post(tile);
		MarkTileDirtyByTile(tile);
	}
	old_generating_world.Restore();
	InvalidateWindowClassesData(WindowClass::TownView, 0);
}

/**
 * Scenario editor command that generates rocky areas.
 * @param end The end tile of the map drag.
 * @param start The start tile of the map drag.
 * @param remove If true, remove rocks instead of placing them.
 */
static void PlaceRockyArea(TileIndex end, TileIndex start, bool remove)
{
	if (_game_mode != GameMode::Editor) return;

	bool success = false;
	TileArea ta(start, end);

	for (TileIndex tile : ta) {
		switch (GetTileType(tile)) {
			case TileType::Trees:
				if (GetTreeGround(tile) == TreeGround::Shore) continue;
				if (!remove) {
					MakeClear(tile, ClearGround::Rocks, 3);
				}
				break;

			case TileType::Clear:
				if (remove) {
					if (GetClearGround(tile) == ClearGround::Rocks) {
						MakeClear(tile, ClearGround::Grass, 3);
					}
				} else {
					MakeClear(tile, ClearGround::Rocks, 3);
				}
				break;

			case TileType::Water:
				if (remove) {
					switch (GetWaterTileType(tile)) {
						case WaterTileType::ClearRocks: SetWaterTileType(tile, WaterTileType::Clear); break;
						case WaterTileType::CoastRocks: SetWaterTileType(tile, WaterTileType::Coast); break;
						default: continue;
					}
				} else {
					switch (GetWaterTileType(tile)) {
						case WaterTileType::Clear:
							if (GetTileSlope(tile) != SLOPE_FLAT) continue;
							SetWaterTileType(tile, WaterTileType::ClearRocks);
							break;

						case WaterTileType::Coast: SetWaterTileType(tile, WaterTileType::CoastRocks); break;
						default: continue;
					}
				}
				break;

			default:
				continue;
		}
		MarkTileDirtyByTile(tile);
		success = true;
	}

	if (success && _settings_client.sound.confirm) SndPlayTileFx(SND_1F_CONSTRUCTION_OTHER, end);
}

/** Checks if the area contains any structures that are important enough to query about first */
static bool IsQueryConfirmImportantStructureInArea(TileIndex start_tile, TileIndex end_tile, bool diagonal)
{
	if (_settings_client.gui.demolish_confirm_mode == DCM_OFF) return false;

	OrthogonalOrDiagonalTileIterator tile_iterator(end_tile, start_tile, diagonal);
	for (; *tile_iterator != INVALID_TILE; ++tile_iterator) {
		TileIndex tile = *tile_iterator;
		if (_cheats.magic_bulldozer.value && IsTileType(tile, TileType::Industry)) {
			return true;
		}
		if (_settings_client.gui.demolish_confirm_mode == DCM_INDUSTRY_RAIL_STATION && (IsRailStationTile(tile) || IsAirportTile(tile))) {
			/* Only warn when attempting to remove own stations */
			if (GetTileOwner(tile) == _local_company) return true;
		}
	}

	return false;
}

static CommandContainer<Commands::ClearArea> _demolish_area_command;

static std::optional<CommandContainer<Commands::ClearBuriedArea>> _buried_demolish_command;

static bool _auto_height_active = false; ///< Whether the view was moved to the height of a deck.
static int _auto_height_level = 0;       ///< Level to return to afterwards.
static bool _auto_height_elevated = false; ///< Elevated mode to return to afterwards.

/**
 * A tool is used while the surface is shown. When it points at an elevated railway or road, or at the
 * place next to its open end, work at that height until the drag ends or the cursor moves off.
 * @param tile Tile picked for the tool.
 * @param rail The tool works on railway.
 * @param road The tool works on road.
 * @param extend The tool may carry on from the end of a deck.
 * @param from_ground Without a deck, start an elevated structure from the ground.
 * @param beside The tool builds next to a deck, such as a depot or a stop.
 * @return The tile to work on.
 */
TileIndex BeginAutoHeight(TileIndex tile, bool rail, bool road, bool extend, bool from_ground, bool beside)
{
	/* A view chosen by the player is left as it is. */
	if (_underground_rail_view && !_auto_height_active) return tile;
	Point pt;
	{
		AutoRestoreBackup surface(_underground_rail_view, false);
		pt = GetTileBelowCursor();
	}
	const TileIndex ground = pt.x == -1 ? INVALID_TILE : TileVirtXY(pt.x, pt.y);
	const auto pick = PickElevatedBelowCursor(rail, road, extend, ground, beside);
	if (!pick.has_value() && !(from_ground && ground != INVALID_TILE)) {
		if (!_auto_height_active) return tile;
		EndAutoHeight();
		return ground != INVALID_TILE ? ground : tile;
	}
	if (!_auto_height_active) {
		_auto_height_active = true;
		_auto_height_level = _rail_slice_level;
		_auto_height_elevated = _elevated_rail_mode;
	}
	_elevated_rail_mode = true;
	if (!pick.has_value()) {
		/* The view stays at the surface. */
		SetUndergroundRailView(false, _auto_height_level);
		return ground;
	}
	SetUndergroundRailView(true, pick->first);
	return pick->second;
}

/**
 * The ramp tool is used while the surface is shown. At the open end of a deck it works from the height of
 * that deck, and the up slope tool otherwise starts an elevated ramp from the ground.
 * @param tile Tile picked for the tool.
 * @param rail The tool builds railway, otherwise road.
 * @param up Whether the up slope tool is used.
 * @return The tile to work on.
 */
TileIndex BeginAutoRamp(TileIndex tile, bool rail, bool up)
{
	return BeginAutoHeight(tile, rail, !rail, true, up);
}

/** Switch between construction below and above the surface. */
void SetElevatedMode(bool elevated)
{
	if (_elevated_rail_mode == elevated) return;
	_elevated_rail_mode = elevated;
	InvalidateWindowData(WindowClass::BuildToolbar, TransportType::Rail);
	InvalidateWindowData(WindowClass::BuildToolbar, TransportType::Road);
	MarkWholeScreenDirty();
}

/**
 * Decide from the selected height whether construction is elevated or underground:
 * above the ground of the tile it is elevated.
 * @param tile Tile which construction is about.
 */
void UpdateElevatedMode(TileIndex tile)
{
	if (!_underground_rail_view || _auto_height_active || tile == INVALID_TILE) return;
	SetElevatedMode(_rail_slice_level > int(GetTileMaxZ(tile)));
}

/** Whether the height of the tool in use was determined from what is under the cursor. */
bool IsAutoHeightActive()
{
	return _auto_height_active;
}

/** Return to the surface after working at the height of a deck. */
void EndAutoHeight()
{
	if (!_auto_height_active) return;
	_auto_height_active = false;
	_elevated_rail_mode = _auto_height_elevated;
	SetUndergroundRailView(false, _auto_height_level);
}

static void DemolishAreaConfirmationCallback(Window *, bool confirmed) {
	if (confirmed) {
		if (_buried_demolish_command) DoCommandPContainer(*_buried_demolish_command);
		else DoCommandPContainer(_demolish_area_command);
	}
}

/**
 * Scenario editor command that generates rough land areas.
 * @param end The end tile of the map drag.
 * @param start The start tile of the map drag.
 * @param remove If true, remove rough areas instead of placing them.
 */
static void PlaceRoughGround(TileIndex end, TileIndex start, bool remove)
{
	if (_game_mode != GameMode::Editor) return;

	bool success = false;
	TileArea ta(start, end);

	for (TileIndex tile : ta) {
		switch (GetTileType(tile)) {
			case TileType::Trees: {
				/* Preserve snowline density underneath trees, so the tile loop
				 * doesn't have to come back and fix it later. */
				uint density = GetTreeDensity(tile);
				if (remove) {
					switch (GetTreeGround(tile)) {
						case TreeGround::Rough:
							SetTreeGroundDensity(tile, TreeGround::Grass, density);
							break;
						case TreeGround::RoughSnow:
							SetTreeGroundDensity(tile, TreeGround::SnowOrDesert, density);
							break;
						default:
							continue;
					}
				} else {
					switch (GetTreeGround(tile)) {
						case TreeGround::Grass:
							SetTreeGroundDensity(tile, TreeGround::Rough, density);
							break;
						case TreeGround::SnowOrDesert:
							SetTreeGroundDensity(tile, TreeGround::RoughSnow, density);
							break;
						default:
							continue;
					}
				}
				break;
			}

			case TileType::Clear:
				if (remove) {
					if (GetClearGround(tile) == ClearGround::Rough) {
						SetClearGroundDensity(tile, ClearGround::Grass, 3);
					} else {
						continue;
					}
				} else {
					SetClearGroundDensity(tile, ClearGround::Rough, 3);
				}
				break;

			default:
				continue;
		}
		MarkTileDirtyByTile(tile);
		success = true;
	}

	if (success && _settings_client.sound.confirm) SndPlayTileFx(SND_1F_CONSTRUCTION_OTHER, end);
}

/**
 * A central place to handle all X_AND_Y dragged GUI functions.
 * @param proc       Procedure related to the dragging
 * @param start_tile Begin of the dragging
 * @param end_tile   End of the dragging
 * @return Returns true if the action was found and handled, and false otherwise. This
 * allows for additional implements that are more local. For example X_Y drag
 * of convertrail which belongs in rail_gui.cpp and not terraform_gui.cpp
 */
bool GUIPlaceProcDragXY(ViewportDragDropSelectionProcess proc, TileIndex start_tile, TileIndex end_tile)
{
	if (_underground_rail_view && IsValidTile(start_tile) && GetTileMaxZ(start_tile) > _rail_slice_level &&
			(proc == DDSP_RAISE_AND_LEVEL_AREA || proc == DDSP_LOWER_AND_LEVEL_AREA || proc == DDSP_LEVEL_AREA)) {
		const LevelMode mode = proc == DDSP_LEVEL_AREA ? LevelMode::Level : proc == DDSP_RAISE_AND_LEVEL_AREA ? LevelMode::Raise : LevelMode::Lower;
		return Command<Commands::LevelUnderground>::Post(STR_UNDERGROUND_GRADE_ERROR, end_tile, start_tile, _ctrl_pressed, mode, _rail_slice_level);
	}
	switch (proc) {
		case DDSP_DEMOLISH_AREA: {
			_buried_demolish_command.reset();
			/* What lies on the floor of dug tiles is removed without choosing its level first. */
			if (!_underground_rail_view) {
				std::vector<TileIndex> tiles;
				bool laid = false;
				for (OrthogonalOrDiagonalTileIterator it(start_tile, end_tile, _ctrl_pressed); *it != INVALID_TILE; ++it) {
					tiles.push_back(*it);
					if (!IsOpenCut(*it)) continue;
					const int low = int(GetTileZ(*it)) - 1;
					if (const auto rail = _buried_tracks.find({low, *it}); rail != _buried_tracks.end() && rail->second.bits != 0) laid = true;
					if (_buried_roads.contains({low, *it})) laid = true;
				}
				int floor = 0;
				if (laid && ClassifyOpenCutDrag(tiles, floor) == OpenCutDrag::Floor) {
					_buried_demolish_command.emplace(STR_ERROR_CAN_T_CLEAR_THIS_AREA, end_tile, CmdPayload<Commands::ClearBuriedArea>::Make(start_tile, floor, _ctrl_pressed), CommandCallback::PlaySound_EXPLOSION);
					DemolishAreaConfirmationCallback(nullptr, true);
					return true;
				}
			}
			if (_underground_rail_view) {
				bool buried = false, surface = false, confirm = false;
				for (OrthogonalOrDiagonalTileIterator it(start_tile, end_tile, _ctrl_pressed); *it != INVALID_TILE; ++it) {
					if (_elevated_rail_mode) {
						/* Only the decks at this height are selected, never what stands below them. */
						if (int(GetTileMaxZ(*it)) > _rail_slice_level) { surface = true; continue; }
						buried = true;
						const auto *deck = FindElevatedRailCell(_rail_slice_level, *it);
						if (deck == nullptr) continue;
						const auto rail = _buried_tracks.find({deck->level, *it});
						const auto road = _buried_roads.find({deck->level, *it});
						if ((rail != _buried_tracks.end() && rail->second.HasFacility()) || (road != _buried_roads.end() && road->second.HasFacility())) confirm = true;
						continue;
					}
					if (int(GetTileMaxZ(*it)) <= _rail_slice_level) { surface = true; continue; }
					buried = true;
					const auto rail = FindBuriedTile(GetUndergroundGround(_rail_slice_level, *it).second, *it);
					if (rail != _buried_tracks.end() && rail->second.HasFacility()) confirm = true;
					const auto road = FindBuriedRoadTile(GetUndergroundGround(_rail_slice_level, *it).second, *it);
					if (road != _buried_roads.end() && road->second.HasFacility()) confirm = true;
				}
				if (buried && surface) {
					ShowErrorMessage(GetEncodedString(STR_ERROR_CAN_T_CLEAR_THIS_AREA), GetEncodedString(STR_UNDERGROUND_CLEAR_MIXED), WarningLevel::Error);
					return false;
				}
				if (buried) {
					_buried_demolish_command.emplace(STR_ERROR_CAN_T_CLEAR_THIS_AREA, end_tile, CmdPayload<Commands::ClearBuriedArea>::Make(start_tile, _rail_slice_level, _ctrl_pressed), CommandCallback::PlaySound_EXPLOSION);
					if (!_shift_pressed && confirm && _settings_client.gui.demolish_confirm_mode == DCM_INDUSTRY_RAIL_STATION) {
						ShowQuery(GetEncodedString(STR_QUERY_CLEAR_AREA_CAPTION), GetEncodedString(STR_CLEAR_AREA_CONFIRMATION_TEXT), nullptr, DemolishAreaConfirmationCallback);
					} else {
						DemolishAreaConfirmationCallback(nullptr, true);
					}
					return true;
				}
			}
			_demolish_area_command = CommandContainer<Commands::ClearArea>(STR_ERROR_CAN_T_CLEAR_THIS_AREA, end_tile,
					CmdPayload<Commands::ClearArea>::Make(start_tile, _ctrl_pressed), CommandCallback::PlaySound_EXPLOSION);

			if (!_shift_pressed && IsQueryConfirmImportantStructureInArea(start_tile, end_tile, _ctrl_pressed)) {
				ShowQuery(GetEncodedString(STR_QUERY_CLEAR_AREA_CAPTION), GetEncodedString(STR_CLEAR_AREA_CONFIRMATION_TEXT), nullptr, DemolishAreaConfirmationCallback);
			} else {
				DemolishAreaConfirmationCallback(nullptr, true);
			}
			break;
		}
		case DDSP_RAISE_AND_LEVEL_AREA:
			Command<Commands::LevelLand>::Post(STR_ERROR_CAN_T_RAISE_LAND_HERE, CommandCallback::Terraform, end_tile, start_tile, _ctrl_pressed, LevelMode::Raise);
			break;
		case DDSP_LOWER_AND_LEVEL_AREA:
			Command<Commands::LevelLand>::Post(STR_ERROR_CAN_T_RAISE_LAND_HERE, CommandCallback::Terraform, end_tile, start_tile, _ctrl_pressed, LevelMode::Lower);
			break;
		case DDSP_LEVEL_AREA:
			Command<Commands::LevelLand>::Post(STR_ERROR_CAN_T_RAISE_LAND_HERE, CommandCallback::Terraform, end_tile, start_tile, _ctrl_pressed, LevelMode::Level);
			break;
		case DDSP_CREATE_ROCKS:
			PlaceRockyArea(end_tile, start_tile, _ctrl_pressed);
			break;
		case DDSP_CREATE_ROUGH:
			PlaceRoughGround(end_tile, start_tile, _ctrl_pressed);
			break;
		case DDSP_CREATE_DESERT:
			GenerateDesertArea(end_tile, start_tile);
			break;
		case DDSP_BUY_LAND:
			Command<Commands::PurchaseLandArea>::Post(STR_ERROR_CAN_T_PURCHASE_THIS_LAND, CommandCallback::PlaySound_CONSTRUCTION_RAIL, end_tile, start_tile, _ctrl_pressed);
			break;
		default:
			return false;
	}

	return true;
}

/**
 * Start a drag for demolishing an area.
 * @param tile Position of one corner.
 */
void PlaceProc_DemolishArea(TileIndex tile)
{
	VpStartPlaceSizing(tile, VPM_X_AND_Y, DDSP_DEMOLISH_AREA);
}

static void PlaceProc_Measure(TileIndex tile)
{
	VpStartPlaceSizing(tile, VPM_A_B_LINE, DDSP_MEASURE);
}

/** Terra form toolbar managing class. */
struct TerraformToolbarWindow : Window {
	WidgetID last_user_action = INVALID_WIDGET; ///< Last started user action.

	TerraformToolbarWindow(WindowDesc &desc, WindowNumber window_number) : Window(desc)
	{
		/* This is needed as we like to have the tree available on OnInit. */
		this->CreateNestedTree();
		this->FinishInitNested(window_number);
	}

	void OnInit() override
	{
		/* Don't show the place object button when there are no objects to place. */
		NWidgetStacked *show_object = this->GetWidget<NWidgetStacked>(WID_TT_SHOW_PLACE_OBJECT);
		show_object->SetDisplayedPlane(ShouldShowBuildObjectPicker() ? 0 : SZSP_NONE);
		SetWidgetDisabledState(WID_TT_BUY_LAND, _settings_game.construction.purchase_land_permitted == 0);
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		if (widget < WID_TT_BUTTONS_START) return;

		switch (widget) {
			case WID_TT_LOWER_LAND: // Lower land button
				HandlePlacePushButton(this, WID_TT_LOWER_LAND, ANIMCURSOR_LOWERLAND, HT_POINT | HT_DIAGONAL);
				this->last_user_action = widget;
				break;

			case WID_TT_RAISE_LAND: // Raise land button
				HandlePlacePushButton(this, WID_TT_RAISE_LAND, ANIMCURSOR_RAISELAND, HT_POINT | HT_DIAGONAL);
				this->last_user_action = widget;
				break;

			case WID_TT_LEVEL_LAND: // Level land button
				HandlePlacePushButton(this, WID_TT_LEVEL_LAND, SPR_CURSOR_LEVEL_LAND, HT_POINT | HT_DIAGONAL);
				this->last_user_action = widget;
				break;

			case WID_TT_DIG:
				HandlePlacePushButton(this, WID_TT_DIG, ANIMCURSOR_LOWERLAND, HT_RECT);
				this->last_user_action = widget;
				break;

			case WID_TT_DEMOLISH: // Demolish aka dynamite button
				HandlePlacePushButton(this, WID_TT_DEMOLISH, ANIMCURSOR_DEMOLISH, HT_RECT | HT_DIAGONAL);
				this->last_user_action = widget;
				break;

			case WID_TT_BUY_LAND: // Buy land button
				HandlePlacePushButton(this, WID_TT_BUY_LAND, SPR_CURSOR_BUY_LAND, HT_RECT | HT_DIAGONAL);
				this->last_user_action = widget;
				break;

			case WID_TT_PLANT_TREES: // Plant trees button
				ShowBuildTreesToolbar();
				break;

			case WID_TT_MEASUREMENT_TOOL:
				HandlePlacePushButton(this, WID_TT_MEASUREMENT_TOOL, SPR_CURSOR_QUERY, HT_RECT | HT_MAP);
				this->last_user_action = widget;
				break;

			case WID_TT_PLACE_SIGN: // Place sign button
				HandlePlacePushButton(this, WID_TT_PLACE_SIGN, SPR_CURSOR_SIGN, HT_RECT);
				this->last_user_action = widget;
				break;

			case WID_TT_PLACE_OBJECT: // Place object button
				ShowBuildObjectPicker();
				break;

			default: NOT_REACHED();
		}
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		if (widget != WID_TT_DIG) return;
		/* A tile with its floor one level down. */
		const Rect ir = r.Shrink(WidgetDimensions::scaled.fullbevel).Shrink(ScaleGUITrad(1));
		const int lowered = this->IsWidgetLowered(widget) ? ScaleGUITrad(1) : 0;
		const int cx = CentreBounds(ir.left, ir.right, 0) + lowered;
		const int cy = CentreBounds(ir.top, ir.bottom, 0) + lowered;
		const int w = std::min(ir.Width() / 2, ScaleGUITrad(9)), h = w / 2, d = ScaleGUITrad(5);
		const PixelColour colour = GetColourGradient(Colours::White, Shade::Lighter);
		const int width = ScaleGUITrad(1);
		const int top = cy - d / 2;
		for (const int dir : {-1, 1}) {
			GfxDrawLine(cx + dir * w, top, cx, top - h, colour, width);
			GfxDrawLine(cx + dir * w, top, cx, top + h, colour, width);
			GfxDrawLine(cx + dir * w, top, cx + dir * w, top + d, colour, width);
			GfxDrawLine(cx + dir * w, top + d, cx, top + d + h, colour, width);
		}
		GfxDrawLine(cx, top + h, cx, top + d + h, colour, width);
	}

	void OnPlaceObject(Point pt, TileIndex tile) override
	{
		switch (this->last_user_action) {
			case WID_TT_LOWER_LAND:
			case WID_TT_RAISE_LAND: {
				const bool raise = this->last_user_action == WID_TT_RAISE_LAND;
				VpStartPlaceSizing(tile, VPM_X_AND_Y, raise ? DDSP_RAISE_AND_LEVEL_AREA : DDSP_LOWER_AND_LEVEL_AREA);
				break;
			}

			case WID_TT_LEVEL_LAND: // Level land button
				VpStartPlaceSizing(tile, VPM_X_AND_Y, DDSP_LEVEL_AREA);
				break;

			case WID_TT_DIG:
				VpStartPlaceSizing(tile, VPM_X_AND_Y, DDSP_BUY_LAND);
				break;

			case WID_TT_DEMOLISH: // Demolish aka dynamite button
				PlaceProc_DemolishArea(this->AutoHeight(tile));
				break;

			case WID_TT_BUY_LAND: // Buy land button
				switch (_settings_game.construction.purchase_land_permitted) {
					case 0:
					case 1:
						Command<Commands::BuildObject>::Post(STR_ERROR_CAN_T_PURCHASE_THIS_LAND, CommandCallback::PlaySound_CONSTRUCTION_RAIL, tile, OBJECT_OWNED_LAND, 0);
						break;

					case 2:
						VpStartPlaceSizing(tile, VPM_X_AND_Y, DDSP_BUY_LAND);
						break;

					default:
						NOT_REACHED();
				}
				break;

			case WID_TT_MEASUREMENT_TOOL:
				PlaceProc_Measure(tile);
				break;

			case WID_TT_PLACE_SIGN: // Place sign button
				PlaceProc_Sign(tile);
				break;

			default: NOT_REACHED();
		}
	}

	void OnPlaceDrag(ViewportPlaceMethod select_method, [[maybe_unused]] ViewportDragDropSelectionProcess select_proc, [[maybe_unused]] Point pt) override
	{
		VpSelectTilesWithMethod(pt.x, pt.y, select_method);
	}

	Point OnInitialPosition(int16_t sm_width, int16_t sm_height, int window_number) override
	{
		Point pt = GetToolbarAlignedWindowPosition(sm_width);
		if (FindWindowByClass(WindowClass::BuildToolbar) != nullptr && !_settings_client.gui.link_terraform_toolbar) pt.y += sm_height;

		return pt;
	}

	void OnPlaceMouseUp([[maybe_unused]] ViewportPlaceMethod select_method, ViewportDragDropSelectionProcess select_proc, [[maybe_unused]] Point pt, TileIndex start_tile, TileIndex end_tile) override
	{
		const auto auto_height = scope_guard([]() { EndAutoHeight(); });
		if (pt.x != -1 && this->last_user_action == WID_TT_DIG) {
			Command<Commands::OpenCut>::Post(STR_ERROR_CAN_T_DIG_OPEN_CUT, CommandCallback::PlaySound_CONSTRUCTION_RAIL, end_tile, start_tile);
		} else if (pt.x != -1) {
			switch (select_proc) {
				default: NOT_REACHED();
				case DDSP_DEMOLISH_AREA:
				case DDSP_RAISE_AND_LEVEL_AREA:
				case DDSP_LOWER_AND_LEVEL_AREA:
				case DDSP_LEVEL_AREA:
				case DDSP_BUY_LAND:
					GUIPlaceProcDragXY(select_proc, start_tile, end_tile);
					break;
				case DDSP_MEASURE:
					//nothing to do, just draw a tooltip
					break;
			}
		}
	}

	/**
	 * Dynamite works on elevated railway and road from the surface view as well.
	 * @param tile Tile picked for the tool.
	 * @return The tile to work on.
	 */
	TileIndex AutoHeight(TileIndex tile)
	{
		if (this->last_user_action != WID_TT_DEMOLISH) return tile;
		return BeginAutoHeight(tile, true, true, false);
	}

	void OnPlaceHover() override
	{
		this->AutoHeight(INVALID_TILE);
	}

	void OnPlaceObjectAbort() override
	{
		EndAutoHeight();
		this->RaiseButtons();
	}


	/**
	 * Handler for global hotkeys of the TerraformToolbarWindow.
	 * @param hotkey Hotkey
	 * @return EventState::Handled if hotkey was accepted.
	 */
	static EventState TerraformToolbarGlobalHotkeys(int hotkey)
	{
		if (_game_mode != GameMode::Normal) return EventState::NotHandled;
		Window *w = ShowTerraformToolbar(nullptr);
		if (w == nullptr) return EventState::NotHandled;
		return w->OnHotkey(hotkey);
	}

	static inline HotkeyList hotkeys{"terraform", {
		Hotkey('Q' | WKC_GLOBAL_HOTKEY, "lower", WID_TT_LOWER_LAND),
		Hotkey('W' | WKC_GLOBAL_HOTKEY, "raise", WID_TT_RAISE_LAND),
		Hotkey('E' | WKC_GLOBAL_HOTKEY, "level", WID_TT_LEVEL_LAND),
		Hotkey('D' | WKC_GLOBAL_HOTKEY, "dynamite", WID_TT_DEMOLISH),
		Hotkey('U', "buyland", WID_TT_BUY_LAND),
		Hotkey('I', "trees", WID_TT_PLANT_TREES),
		Hotkey('R' | WKC_SHIFT, "ruler", WID_TT_MEASUREMENT_TOOL),
		Hotkey('O', "placesign", WID_TT_PLACE_SIGN),
		Hotkey('P', "placeobject", WID_TT_PLACE_OBJECT),
	}, TerraformToolbarGlobalHotkeys};
};

static constexpr std::initializer_list<NWidgetPart> _nested_terraform_widgets = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::DarkGreen),
		NWidget(WWT_CAPTION, Colours::DarkGreen), SetStringTip(STR_LANDSCAPING_TOOLBAR, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
		NWidget(WWT_STICKYBOX, Colours::DarkGreen),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_IMGBTN, Colours::DarkGreen, WID_TT_LOWER_LAND), SetToolbarMinimalSize(1),
								SetFill(0, 1), SetSpriteTip(SPR_IMG_TERRAFORM_DOWN, STR_LANDSCAPING_TOOLTIP_LOWER_A_CORNER_OF_LAND),
		NWidget(WWT_IMGBTN, Colours::DarkGreen, WID_TT_RAISE_LAND), SetToolbarMinimalSize(1),
								SetFill(0, 1), SetSpriteTip(SPR_IMG_TERRAFORM_UP, STR_LANDSCAPING_TOOLTIP_RAISE_A_CORNER_OF_LAND),
		NWidget(WWT_IMGBTN, Colours::DarkGreen, WID_TT_LEVEL_LAND), SetToolbarMinimalSize(1),
								SetFill(0, 1), SetSpriteTip(SPR_IMG_LEVEL_LAND, STR_LANDSCAPING_LEVEL_LAND_TOOLTIP),

		NWidget(WWT_IMGBTN, Colours::DarkGreen, WID_TT_DIG), SetToolbarMinimalSize(1),
								SetFill(0, 1), SetSpriteTip(SPR_EMPTY, STR_LANDSCAPING_TOOLTIP_DIG_OPEN_CUT),

		NWidget(WWT_PANEL, Colours::DarkGreen), SetToolbarSpacerMinimalSize(), EndContainer(),

		NWidget(WWT_IMGBTN, Colours::DarkGreen, WID_TT_DEMOLISH), SetToolbarMinimalSize(1),
								SetFill(0, 1), SetSpriteTip(SPR_IMG_DYNAMITE, STR_TOOLTIP_DEMOLISH_BUILDINGS_ETC),
		NWidget(WWT_IMGBTN, Colours::DarkGreen, WID_TT_BUY_LAND), SetToolbarMinimalSize(1),
								SetFill(0, 1), SetSpriteTip(SPR_IMG_BUY_LAND, STR_LANDSCAPING_TOOLTIP_PURCHASE_LAND),
		NWidget(WWT_PUSHIMGBTN, Colours::DarkGreen, WID_TT_PLANT_TREES), SetToolbarMinimalSize(1),
								SetFill(0, 1), SetSpriteTip(SPR_IMG_PLANTTREES, STR_SCENEDIT_TOOLBAR_PLANT_TREES_TOOLTIP),
		NWidget(WWT_IMGBTN, Colours::DarkGreen, WID_TT_MEASUREMENT_TOOL), SetToolbarMinimalSize(1),
								SetFill(0, 1), SetSpriteTip(SPR_IMG_QUERY, STR_LANDSCAPING_TOOLTIP_RULER_TOOL),
		NWidget(WWT_IMGBTN, Colours::DarkGreen, WID_TT_PLACE_SIGN), SetToolbarMinimalSize(1),
								SetFill(0, 1), SetSpriteTip(SPR_IMG_SIGN, STR_SCENEDIT_TOOLBAR_PLACE_SIGN_TOOLTIP),
		NWidget(NWID_SELECTION, Colours::Invalid, WID_TT_SHOW_PLACE_OBJECT),
			NWidget(WWT_PUSHIMGBTN, Colours::DarkGreen, WID_TT_PLACE_OBJECT), SetToolbarMinimalSize(1),
								SetFill(0, 1), SetSpriteTip(SPR_IMG_TRANSMITTER, STR_SCENEDIT_TOOLBAR_PLACE_OBJECT_TOOLTIP),
		EndContainer(),
	EndContainer(),
};

static WindowDesc _terraform_desc(__FILE__, __LINE__,
	WindowPosition::Manual, "toolbar_landscape", 0, 0,
	WindowClass::ScenarioGenerateLandscape, WindowClass::None,
	WindowDefaultFlag::Construction,
	_nested_terraform_widgets,
	&TerraformToolbarWindow::hotkeys
);

/**
 * Show the toolbar for terraforming in the game.
 * @param link The toolbar we might want to link to.
 * @return The allocated toolbar if the window was newly opened, else \c nullptr.
 */
Window *ShowTerraformToolbar(Window *link)
{
	if (!Company::IsValidID(_local_company)) return nullptr;

	/* Delete the terraform toolbar to place it again. */
	CloseWindowById(WindowClass::ScenarioGenerateLandscape, 0, true);

	if (link == nullptr) return AllocateWindowDescFront<TerraformToolbarWindow>(_terraform_desc, 0);

	Window *w = AllocateWindowDescFront<TerraformToolbarWindow>(_terraform_desc, 0);
	/* Put the linked toolbar to the left / right of the main toolbar. */
	link->left = w->left + (_current_text_dir == TD_RTL ? w->width : -link->width);
	link->top  = w->top;
	link->SetDirty();

	return w;
}

static uint8_t _terraform_size = 1;

/**
 * Raise/Lower a bigger chunk of land at the same time in the editor. When
 * raising get the lowest point, when lowering the highest point, and set all
 * tiles in the selection to that height.
 * @todo : Incorporate into game itself to allow for ingame raising/lowering of
 *         larger chunks at the same time OR remove altogether, as we have 'level land' ?
 * @param tile The top-left tile where the terraforming will start
 * @param mode true for raising, false for lowering land
 */
static void CommonRaiseLowerBigLand(TileIndex tile, bool mode)
{
	if (_terraform_size == 1) {
		StringID msg =
			mode ? STR_ERROR_CAN_T_RAISE_LAND_HERE : STR_ERROR_CAN_T_LOWER_LAND_HERE;

		Command<Commands::TerraformLand>::Post(msg, CommandCallback::Terraform, tile, SLOPE_N, mode);
	} else {
		assert(_terraform_size != 0);
		TileArea ta(tile, _terraform_size, _terraform_size);
		ta.ClampToMap();

		if (ta.w == 0 || ta.h == 0) return;

		if (_settings_client.sound.confirm) SndPlayTileFx(SND_1F_CONSTRUCTION_OTHER, tile);

		uint h;
		if (mode) {
			/* Raise land */
			h = MAX_TILE_HEIGHT;
			for (TileIndex tile2 : ta) {
				h = std::min(h, TileHeight(tile2));
			}
		} else {
			/* Lower land */
			h = 0;
			for (TileIndex tile2 : ta) {
				h = std::max(h, TileHeight(tile2));
			}
		}

		for (TileIndex tile2 : ta) {
			if (TileHeight(tile2) == h) {
				Command<Commands::TerraformLand>::Post(tile2, SLOPE_N, mode);
			}
		}
	}
}

static RoadType _selected_public_road_type = INVALID_ROADTYPE; ///< Public road type. This is static to preserve the selected road type between window openings.

void ClearPublicRoadsWindowSelectedPublicRoadsType()
{
	_selected_public_road_type = INVALID_ROADTYPE;
}

/** Public roads selector and builder mini-window. */
struct PublicRoadsWindow : Window {

	PublicRoadsWindow(WindowDesc &desc, WindowNumber window_number) : Window(desc)
	{
		this->CreateNestedTree();
		this->FinishInitNested(window_number);
	}

	void OnInit() override
	{
		if (_selected_public_road_type == INVALID_ROADTYPE) _selected_public_road_type = GetTownRoadType();
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		switch (widget) {
			case WID_PR_PUBLIC_ROADS: { // Build public roads
				extern void GeneratePublicRoads(PublicRoadsConstruction build_mode, RoadType road_type);
				PublicRoadsConstruction build_mode = _settings_game.game_creation.build_public_roads;
				if (build_mode == PRC_NONE) build_mode = PRC_WITH_CURVES;
				RoadType road_type = _selected_public_road_type;
				ScheduleExecuteWithGenerateWorld([=]() {
					GeneratePublicRoads(build_mode, road_type);
				});
				break;
			}

			case WID_PR_PUBLIC_ROADS_TYPE_LABEL: // Don't crash when you click on the label
				break;

			case WID_PR_PUBLIC_ROADS_TYPE_DROPDOWN: { // Select public road type
				auto road_types = GetScenRoadTypeDropDownList(RoadTramType::Road, false, true);
				auto road_types_list = DropDownList{};
				auto town_road = GetTownRoadType();
				/* Check if the town road is an available road type. */
				bool has_town_road = false;
				for (auto rt_iter = road_types.begin(); rt_iter < road_types.end(); rt_iter++) {
					if ((RoadType)rt_iter->get()->result == town_road) {
						has_town_road = true;
						break;
					}
				}
				if (!has_town_road) {
					const RoadTypeInfo *rti = GetRoadTypeInfo(town_road);
					std::string str;
					if (rti->max_speed > 0) {
						str = GetString(STR_TOOLBAR_RAILTYPE_VELOCITY, rti->strings.name, rti->max_speed / 2);
					} else {
						str = GetString(rti->strings.name);
					}
					road_types.push_back(MakeDropDownListIconItem(GetSpriteSize(rti->gui_sprites.build_x_road), rti->gui_sprites.build_x_road, PAL_NONE, std::move(str), town_road, false));
				}

				ShowDropDownList(this, std::move(road_types), _selected_public_road_type, widget);
				break;
			}
		}
	}

	void OnDropdownSelect(WidgetID widget, int index, int) override
	{
		if (widget == WID_PR_PUBLIC_ROADS_TYPE_DROPDOWN) {
			_selected_public_road_type = (RoadType)index;
		}

		this->SetDirty();
	}

	void OnInvalidateData(int data = 0, bool gui_scope = true) override
	{
		if (!gui_scope) return;

		this->ReInit();
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		switch (widget) {
			case WID_PR_PUBLIC_ROADS_TYPE_DROPDOWN:
			{
				// instead of using a string put the dropdownlist entry in there instead
				// @see DropdownWindow::DrawWidget()
				const RoadTypeInfo *rti = GetRoadTypeInfo(_selected_public_road_type);

				Dimension d = { 0, 0 };
				d = maxdim(d, GetSpriteSize(rti->gui_sprites.build_x_road));
				std::string str;
				if (rti->max_speed > 0) {
					str = GetString(STR_TOOLBAR_RAILTYPE_VELOCITY, rti->strings.name, rti->max_speed / 2);
				} else {
					str = GetString(rti->strings.name);
				}
				auto item = MakeDropDownListIconItem(d, rti->gui_sprites.build_x_road, PAL_NONE, std::move(str), _selected_public_road_type);
				auto item_height = item->Height();

				Rect ir = r.Shrink(WidgetDimensions::scaled.dropdownlist);
				int y = ir.top;
				Rect full{ ir.left, y, ir.right, y + (int)item_height - 1 };
				item->Draw(full, full.Shrink(WidgetDimensions::scaled.dropdowntext, RectPadding::zero), false, -1, this->GetWidget<NWidgetCore>(widget)->colour);
				break;
			}
		}
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, [[maybe_unused]] const Dimension &padding, [[maybe_unused]] Dimension &fill, [[maybe_unused]] Dimension &resize) override
	{
		if (widget != WID_PR_PUBLIC_ROADS_TYPE_DROPDOWN) return;

		// max height of each roadtype
		auto entries = GetScenRoadTypeDropDownList(RoadTramType::Road, false, true);
		for (auto e = entries.begin(); e < entries.end(); e++)
			size.height = std::max(size.height, e->get()->Height());
		// just use the width of the dropdown list
		auto d = GetDropDownListDimension(entries);
		size.width = std::max(size.width, d.width + padding.width);
	}
};

static constexpr NWidgetPart _nested_scen_edit_public_roads_widgets[] = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::DarkGreen),
		NWidget(WWT_CAPTION, Colours::DarkGreen), SetStringTip(STR_TERRAFORM_PUBLIC_ROADS_GENERATION_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
		NWidget(WWT_SHADEBOX, Colours::DarkGreen),
		NWidget(WWT_STICKYBOX, Colours::DarkGreen),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::DarkGreen),
			NWidget(WWT_LABEL, Colours::Invalid, WID_PR_PUBLIC_ROADS_TYPE_LABEL), SetMinimalSize(160, 12), SetStringTip(STR_TERRAFORM_PUBLIC_ROADS_TYPE, STR_NULL), SetFill(1, 0), SetPadding(1, 2, 0, 2),
			NWidget(WWT_DROPDOWN, Colours::Grey, WID_PR_PUBLIC_ROADS_TYPE_DROPDOWN), SetMinimalSize(160, 24), SetStringTip(STR_EMPTY, STR_NULL), SetPadding(1, 2, 0, 2),
			NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_PR_PUBLIC_ROADS), SetMinimalSize(160, 12),
				SetFill(1, 0), SetStringTip(STR_TERRAFORM_PUBLIC_ROADS, STR_TERRAFORM_PUBLIC_ROADS_TOOLTIP), SetPadding(1, 2, 0, 2),
			NWidget(NWID_SPACER), SetMinimalSize(0, 2),
	EndContainer(),
};

static WindowDesc _public_roads_window_desc(__FILE__, __LINE__,
	WindowPosition::Automatic, "public_roads_window", 0, 0,
	WindowClass::ScenarioPublicRoads, WindowClass::None,
	WindowDefaultFlag::Construction,
	_nested_scen_edit_public_roads_widgets
);

Window *ShowEditorPublicRoadsWindow()
{
	return AllocateWindowDescFront<PublicRoadsWindow>(_public_roads_window_desc, 0);
}

static const int8_t _multi_terraform_coords[][2] = {
	{  0, -2},
	{  4,  0}, { -4,  0}, {  0,  2},
	{ -8,  2}, { -4,  4}, {  0,  6}, {  4,  4}, {  8,  2},
	{-12,  0}, { -8, -2}, { -4, -4}, {  0, -6}, {  4, -4}, {  8, -2}, { 12,  0},
	{-16,  2}, {-12,  4}, { -8,  6}, { -4,  8}, {  0, 10}, {  4,  8}, {  8,  6}, { 12,  4}, { 16,  2},
	{-20,  0}, {-16, -2}, {-12, -4}, { -8, -6}, { -4, -8}, {  0,-10}, {  4, -8}, {  8, -6}, { 12, -4}, { 16, -2}, { 20,  0},
	{-24,  2}, {-20,  4}, {-16,  6}, {-12,  8}, { -8, 10}, { -4, 12}, {  0, 14}, {  4, 12}, {  8, 10}, { 12,  8}, { 16,  6}, { 20,  4}, { 24,  2},
	{-28,  0}, {-24, -2}, {-20, -4}, {-16, -6}, {-12, -8}, { -8,-10}, { -4,-12}, {  0,-14}, {  4,-12}, {  8,-10}, { 12, -8}, { 16, -6}, { 20, -4}, { 24, -2}, { 28,  0},
};

static constexpr std::initializer_list<NWidgetPart> _nested_scen_edit_land_gen_widgets = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::DarkGreen),
		NWidget(WWT_CAPTION, Colours::DarkGreen), SetStringTip(STR_TERRAFORM_TOOLBAR_LAND_GENERATION_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
		NWidget(WWT_SHADEBOX, Colours::DarkGreen),
		NWidget(WWT_STICKYBOX, Colours::DarkGreen),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::DarkGreen),
		NWidget(NWID_HORIZONTAL), SetPadding(2, 2, 7, 2),
			NWidget(NWID_SPACER), SetFill(1, 0),
			NWidget(WWT_IMGBTN, Colours::Grey, WID_ETT_DEMOLISH), SetToolbarMinimalSize(1),
										SetFill(0, 1), SetSpriteTip(SPR_IMG_DYNAMITE, STR_TOOLTIP_DEMOLISH_BUILDINGS_ETC),
			NWidget(WWT_IMGBTN, Colours::Grey, WID_ETT_LOWER_LAND), SetToolbarMinimalSize(1),
										SetFill(0, 1), SetSpriteTip(SPR_IMG_TERRAFORM_DOWN, STR_TERRAFORM_TOOLTIP_LOWER_A_CORNER_OF_LAND),
			NWidget(WWT_IMGBTN, Colours::Grey, WID_ETT_RAISE_LAND), SetToolbarMinimalSize(1),
										SetFill(0, 1), SetSpriteTip(SPR_IMG_TERRAFORM_UP, STR_TERRAFORM_TOOLTIP_RAISE_A_CORNER_OF_LAND),
			NWidget(WWT_IMGBTN, Colours::Grey, WID_ETT_LEVEL_LAND), SetToolbarMinimalSize(1),
										SetFill(0, 1), SetSpriteTip(SPR_IMG_LEVEL_LAND, STR_LANDSCAPING_LEVEL_LAND_TOOLTIP),
			NWidget(WWT_IMGBTN, Colours::Grey, WID_ETT_PLACE_ROCKS), SetToolbarMinimalSize(1),
										SetFill(0, 1), SetSpriteTip(SPR_IMG_ROCKS, STR_TERRAFORM_TOOLTIP_PLACE_ROCKY_AREAS_ON_LANDSCAPE),
			NWidget(WWT_IMGBTN, Colours::Grey, WID_ETT_PLACE_ROUGH), SetToolbarMinimalSize(1),
										SetFill(0, 1), SetSpriteTip(SPR_IMG_SHOW_COUNTOURS, STR_TERRAFORM_TOOLTIP_PLACE_ROUGH_AREAS_ON_LANDSCAPE),
			NWidget(NWID_SELECTION, Colours::Invalid, WID_ETT_SHOW_PLACE_DESERT),
				NWidget(WWT_IMGBTN, Colours::Grey, WID_ETT_PLACE_DESERT), SetToolbarMinimalSize(1),
											SetFill(0, 1), SetSpriteTip(SPR_IMG_DESERT, STR_TERRAFORM_TOOLTIP_DEFINE_DESERT_AREA),
			EndContainer(),
			NWidget(WWT_PUSHIMGBTN, Colours::Grey, WID_ETT_PLACE_OBJECT), SetToolbarMinimalSize(1),
										SetFill(0, 1), SetSpriteTip(SPR_IMG_TRANSMITTER, STR_SCENEDIT_TOOLBAR_PLACE_OBJECT_TOOLTIP),
			NWidget(NWID_SPACER), SetFill(1, 0),
		EndContainer(),
		NWidget(NWID_HORIZONTAL),
			NWidget(NWID_SPACER), SetFill(1, 0),
			NWidget(WWT_EMPTY, Colours::Invalid, WID_ETT_DOTS), SetMinimalSize(59, 31), SetStringTip(STR_EMPTY),
			NWidget(NWID_SPACER), SetFill(1, 0),
			NWidget(NWID_VERTICAL),
				NWidget(NWID_SPACER), SetFill(0, 1),
				NWidget(WWT_IMGBTN, Colours::Grey, WID_ETT_INCREASE_SIZE), SetAspect(WidgetDimensions::ASPECT_UP_DOWN_BUTTON), SetSpriteTip(SPR_ARROW_UP, STR_TERRAFORM_TOOLTIP_INCREASE_SIZE_OF_LAND_AREA),
				NWidget(NWID_SPACER), SetMinimalSize(0, 1),
				NWidget(WWT_IMGBTN, Colours::Grey, WID_ETT_DECREASE_SIZE), SetAspect(WidgetDimensions::ASPECT_UP_DOWN_BUTTON), SetSpriteTip(SPR_ARROW_DOWN, STR_TERRAFORM_TOOLTIP_DECREASE_SIZE_OF_LAND_AREA),
				NWidget(NWID_SPACER), SetFill(0, 1),
			EndContainer(),
			NWidget(NWID_SPACER), SetMinimalSize(2, 0),
		EndContainer(),
		NWidget(NWID_SPACER), SetMinimalSize(0, 6),
		NWidget(WWT_TEXTBTN, Colours::Grey, WID_ETT_NEW_SCENARIO), SetMinimalSize(160, 12),
								SetFill(1, 0), SetStringTip(STR_TERRAFORM_SE_NEW_WORLD, STR_TERRAFORM_TOOLTIP_GENERATE_RANDOM_LAND), SetPadding(0, 2, 0, 2),
		NWidget(WWT_TEXTBTN, Colours::Grey, WID_ETT_RESET_LANDSCAPE), SetMinimalSize(160, 12),
								SetFill(1, 0), SetStringTip(STR_TERRAFORM_RESET_LANDSCAPE, STR_TERRAFORM_RESET_LANDSCAPE_TOOLTIP), SetPadding(1, 2, 0, 2),
		NWidget(NWID_SPACER), SetMinimalSize(0, 2),
	EndContainer(),
};

/**
 * Callback function for the scenario editor 'reset landscape' confirmation window
 * @param confirmed boolean value, true when yes was clicked, false otherwise
 */
static void ResetLandscapeConfirmationCallback(Window *, bool confirmed)
{
	if (confirmed) {
		/* Set generating_world to true to get instant-green grass after removing
		 * company property. */
		Backup<bool> old_generating_world(_generating_world, true, FILE_LINE);

		/* Delete all companies */
		for (Company *c : Company::Iterate()) {
			ChangeOwnershipOfCompanyItems(c->index, INVALID_OWNER);
			delete c;
		}

		old_generating_world.Restore();

		/* Delete all station signs */
		for (BaseStation *st : BaseStation::Iterate()) {
			/* There can be buoys, remove them */
			if (IsBuoyTile(st->xy)) Command<Commands::LandscapeClear>::Do({DoCommandFlag::Execute, DoCommandFlag::Bankrupt}, st->xy);
			if (!st->IsInUse()) delete st;
		}

		/* Now that all vehicles are gone, we can reset the engine pool. Maybe it reduces some NewGRF changing-mess */
		EngineOverrideManager::ResetToCurrentNewGRFConfig();

		MarkWholeScreenDirty();
	}
}

/** Landscape generation window handler in the scenario editor. */
struct ScenarioEditorLandscapeGenerationWindow : Window {
	WidgetID last_user_action = INVALID_WIDGET; ///< Last started user action.

	ScenarioEditorLandscapeGenerationWindow(WindowDesc &desc, WindowNumber window_number) : Window(desc)
	{
		this->CreateNestedTree();
		this->SetButtonStates();
		this->FinishInitNested(window_number);
	}

	void OnPaint() override
	{
		this->DrawWidgets();

		if (this->IsWidgetLowered(WID_ETT_LOWER_LAND) || this->IsWidgetLowered(WID_ETT_RAISE_LAND)) { // change area-size if raise/lower corner is selected
			SetTileSelectSize(_terraform_size, _terraform_size);
		}
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, [[maybe_unused]] const Dimension &padding, [[maybe_unused]] Dimension &fill, [[maybe_unused]] Dimension &resize) override
	{
		if (widget != WID_ETT_DOTS) return;

		size.width  = std::max<uint>(size.width,  ScaleGUITrad(59));
		size.height = std::max<uint>(size.height, ScaleGUITrad(31));
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		if (widget != WID_ETT_DOTS) return;

		int center_x = RoundDivSU(r.left + r.right, 2);
		int center_y = RoundDivSU(r.top + r.bottom, 2);

		int n = _terraform_size * _terraform_size;
		const int8_t *coords = &_multi_terraform_coords[0][0];

		assert(n != 0);
		do {
			DrawSprite(SPR_WHITE_POINT, PAL_NONE, center_x + ScaleGUITrad(coords[0]), center_y + ScaleGUITrad(coords[1]));
			coords += 2;
		} while (--n);
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		if (widget < WID_ETT_BUTTONS_START) return;

		switch (widget) {
			case WID_ETT_DEMOLISH: // Demolish aka dynamite button
				HandlePlacePushButton(this, WID_ETT_DEMOLISH, ANIMCURSOR_DEMOLISH, HT_RECT | HT_DIAGONAL);
				this->last_user_action = widget;
				break;

			case WID_ETT_LOWER_LAND: // Lower land button
				HandlePlacePushButton(this, WID_ETT_LOWER_LAND, ANIMCURSOR_LOWERLAND, HT_POINT | HT_DIAGONAL);
				this->last_user_action = widget;
				break;

			case WID_ETT_RAISE_LAND: // Raise land button
				HandlePlacePushButton(this, WID_ETT_RAISE_LAND, ANIMCURSOR_RAISELAND, HT_POINT | HT_DIAGONAL);
				this->last_user_action = widget;
				break;

			case WID_ETT_LEVEL_LAND: // Level land button
				HandlePlacePushButton(this, WID_ETT_LEVEL_LAND, SPR_CURSOR_LEVEL_LAND, HT_POINT | HT_DIAGONAL);
				this->last_user_action = widget;
				break;

			case WID_ETT_PLACE_ROCKS: // Place rocks button
				HandlePlacePushButton(this, WID_ETT_PLACE_ROCKS, SPR_CURSOR_ROCKY_AREA, HT_RECT);
				this->last_user_action = widget;
				break;

			case WID_ETT_PLACE_ROUGH: // Place rough land button
				HandlePlacePushButton(this, WID_ETT_PLACE_ROUGH, SPR_CURSOR_ROCKY_AREA, HT_RECT);
				this->last_user_action = widget;
				break;

			case WID_ETT_PLACE_DESERT: // Place desert button (in tropical climate)
				HandlePlacePushButton(this, WID_ETT_PLACE_DESERT, SPR_CURSOR_DESERT, HT_RECT);
				this->last_user_action = widget;
				break;

			case WID_ETT_PLACE_OBJECT: // Place transmitter button
				ShowBuildObjectPicker();
				break;

			case WID_ETT_INCREASE_SIZE:
			case WID_ETT_DECREASE_SIZE: { // Increase/Decrease terraform size
				int size = (widget == WID_ETT_INCREASE_SIZE) ? 1 : -1;
				this->HandleButtonClick(widget);
				size += _terraform_size;

				if (!IsInsideMM(size, 1, 8 + 1)) return;
				_terraform_size = size;

				this->SetDirty();
				break;
			}

			case WID_ETT_NEW_SCENARIO: // gen random land
				this->HandleButtonClick(widget);
				ShowCreateScenario();
				break;

			case WID_ETT_RESET_LANDSCAPE: // Reset landscape
				ShowQuery(
					GetEncodedString(STR_QUERY_RESET_LANDSCAPE_CAPTION),
					GetEncodedString(STR_RESET_LANDSCAPE_CONFIRMATION_TEXT),
					nullptr, ResetLandscapeConfirmationCallback);
				break;

			default: NOT_REACHED();
		}
	}

	void OnTimeout() override
	{
		for (const auto &pair : this->widget_lookup) {
			if (pair.first < WID_ETT_START || (pair.first >= WID_ETT_BUTTONS_START && pair.first < WID_ETT_BUTTONS_END)) continue; // skip the buttons
			this->RaiseWidgetWhenLowered(pair.first);
		}
	}

	void OnPlaceObject([[maybe_unused]] Point pt, TileIndex tile) override
	{
		switch (this->last_user_action) {
			case WID_ETT_DEMOLISH: // Demolish aka dynamite button
				PlaceProc_DemolishArea(tile);
				break;

			case WID_ETT_LOWER_LAND: // Lower land button
				if (_terraform_size == 1) {
					VpStartPlaceSizing(tile, VPM_X_AND_Y, DDSP_LOWER_AND_LEVEL_AREA);
				} else {
					CommonRaiseLowerBigLand(tile, false);
				}
				break;

			case WID_ETT_RAISE_LAND: // Raise land button
				if (_terraform_size == 1) {
					VpStartPlaceSizing(tile, VPM_X_AND_Y, DDSP_RAISE_AND_LEVEL_AREA);
				} else {
					CommonRaiseLowerBigLand(tile, true);
				}
				break;

			case WID_ETT_LEVEL_LAND: // Level land button
				VpStartPlaceSizing(tile, VPM_X_AND_Y, DDSP_LEVEL_AREA);
				break;

			case WID_ETT_PLACE_ROCKS: // Place rocks button
				VpStartPlaceSizing(tile, VPM_X_AND_Y, DDSP_CREATE_ROCKS);
				break;

			case WID_ETT_PLACE_ROUGH: // Place rough land button
				VpStartPlaceSizing(tile, VPM_X_AND_Y, DDSP_CREATE_ROUGH);
				break;

			case WID_ETT_PLACE_DESERT: // Place desert button (in tropical climate)
				VpStartPlaceSizing(tile, VPM_X_AND_Y, DDSP_CREATE_DESERT);
				break;

			default: NOT_REACHED();
		}
	}

	void OnPlaceDrag(ViewportPlaceMethod select_method, [[maybe_unused]] ViewportDragDropSelectionProcess select_proc, [[maybe_unused]] Point pt) override
	{
		VpSelectTilesWithMethod(pt.x, pt.y, select_method);
	}

	void OnPlaceMouseUp([[maybe_unused]] ViewportPlaceMethod select_method, ViewportDragDropSelectionProcess select_proc, [[maybe_unused]] Point pt, TileIndex start_tile, TileIndex end_tile) override
	{
		if (pt.x != -1) {
			switch (select_proc) {
				default: NOT_REACHED();
				case DDSP_CREATE_ROCKS:
				case DDSP_CREATE_ROUGH:
				case DDSP_CREATE_DESERT:
				case DDSP_RAISE_AND_LEVEL_AREA:
				case DDSP_LOWER_AND_LEVEL_AREA:
				case DDSP_LEVEL_AREA:
				case DDSP_DEMOLISH_AREA:
				case DDSP_BUY_LAND:
					GUIPlaceProcDragXY(select_proc, start_tile, end_tile);
					break;
			}
		}
	}

	EventState OnCTRLStateChange() override
	{
		switch (this->last_user_action) {
			case WID_ETT_PLACE_ROCKS:
			case WID_ETT_PLACE_DESERT:
			case WID_ETT_PLACE_ROUGH:
				if (this->IsWidgetLowered(this->last_user_action)) {
					SetSelectionRed(_ctrl_pressed);
					return EventState::Handled;
				}
				break;
		}
		return EventState::NotHandled;
	}

	void OnPlaceObjectAbort() override
	{
		this->RaiseButtons();
		this->SetDirty();
	}

	/**
	 * Some data on this window has become invalid.
	 * @param data Information about the changed data.
	 * @param gui_scope Whether the call is done from GUI scope. You may not do everything when not in GUI scope. See #InvalidateWindowData() for details.
	 */
	void OnInvalidateData(int data = 0, bool gui_scope = true) override
	{
		if (!gui_scope) return;

		this->SetButtonStates();
		this->ReInit();
	}

	void SetButtonStates()
	{
		NWidgetStacked *show_desert = this->GetWidget<NWidgetStacked>(WID_ETT_SHOW_PLACE_DESERT);
		show_desert->SetDisplayedPlane(_settings_game.game_creation.landscape == LandscapeType::Tropic ? 0 : SZSP_NONE);
	}

	/**
	 * Handler for global hotkeys of the ScenarioEditorLandscapeGenerationWindow.
	 * @param hotkey Hotkey
	 * @return EventState::Handled if hotkey was accepted.
	 */
	static EventState TerraformToolbarEditorGlobalHotkeys(int hotkey)
	{
		if (_game_mode != GameMode::Editor) return EventState::NotHandled;
		Window *w = ShowEditorTerraformToolbar();
		if (w == nullptr) return EventState::NotHandled;
		return w->OnHotkey(hotkey);
	}

	static inline HotkeyList hotkeys{"terraform_editor", {
		Hotkey('D' | WKC_GLOBAL_HOTKEY, "dynamite", WID_ETT_DEMOLISH),
		Hotkey('Q' | WKC_GLOBAL_HOTKEY, "lower", WID_ETT_LOWER_LAND),
		Hotkey('W' | WKC_GLOBAL_HOTKEY, "raise", WID_ETT_RAISE_LAND),
		Hotkey('E' | WKC_GLOBAL_HOTKEY, "level", WID_ETT_LEVEL_LAND),
		Hotkey('R', "rocky", WID_ETT_PLACE_ROCKS),
		Hotkey('T', "desert", WID_ETT_PLACE_DESERT),
		Hotkey('O', "object", WID_ETT_PLACE_OBJECT),
	}, TerraformToolbarEditorGlobalHotkeys};
};

static WindowDesc _scen_edit_land_gen_desc(__FILE__, __LINE__,
	WindowPosition::Automatic, "toolbar_landscape_scen", 0, 0,
	WindowClass::ScenarioGenerateLandscape, WindowClass::None,
	WindowDefaultFlag::Construction,
	_nested_scen_edit_land_gen_widgets,
	&ScenarioEditorLandscapeGenerationWindow::hotkeys
);

/**
 * Show the toolbar for terraforming in the scenario editor.
 * @return The allocated toolbar if the window was newly opened, else \c nullptr.
 */
Window *ShowEditorTerraformToolbar()
{
	return AllocateWindowDescFront<ScenarioEditorLandscapeGenerationWindow>(_scen_edit_land_gen_desc, 0);
}
