/* SPDX-License-Identifier: GPL-2.0-or-later */
/** @file elevated_rail.cpp Construction rules for railways and roads on free-standing pillars above the terrain. */

#include "stdafx.h"
#include "elevated_rail.h"

#include <algorithm>
#include <vector>
#include "base_station_base.h"
#include "bridge_map.h"
#include "command_func.h"
#include "blueprint.h"
#include "company_base.h"
#include "company_func.h"
#include "depot_map.h"
#include "economy_func.h"
#include "landscape_cmd.h"
#include "window_type.h"
#include "object.h"
#include "object_base.h"
#include "object_map.h"
#include "rail.h"
#include "rail_map.h"
#include "road_func.h"
#include "road_map.h"
#include "settings_type.h"
#include "station_map.h"
#include "track_func.h"
#include "tunnelbridge_cmd.h"
#include "tunnelbridge_map.h"
#include "underground_rail.h"
#include "underground_reservation.h"
#include "underground_road.h"
#include "vehicle_base.h"
#include "view_rotation.h"
#include "viewport_func.h"
#include "water_map.h"
#include "gfx_func.h"

#include "table/strings.h"

#include "safeguards.h"

/** Whether an elevated railway of any kind, including a ramp standing on the ground, uses this tile. */
bool IsElevatedRailAbove(TileIndex tile)
{
	return !_elevated_rail_levels.empty() && _elevated_rail_levels.contains(tile);
}

/** Highest rail elevation on this tile, or INT_MIN without an elevated railway. */
int GetHighestElevatedRailLevel(TileIndex tile)
{
	const auto it = _elevated_rail_levels.find(tile);
	if (it == _elevated_rail_levels.end()) return INT_MIN;
	const int level = *it->second.rbegin();
	const auto *cell = FindExtraplanarInfraCell(level, tile);
	return level + (cell != nullptr && cell->kind == ExtraplanarInfraKind::ViaductRamp);
}

/** Find the elevated structure touching this elevation. A ramp between two decks touches both of them. */
const ExtraplanarInfraCell *FindElevatedRailCell(int level, TileIndex tile)
{
	if (!IsElevatedRailAbove(tile)) return nullptr;
	if (const auto *cell = FindExtraplanarInfraCell(level, tile); cell != nullptr && cell->IsElevated()) return cell;
	const auto *below = FindExtraplanarInfraCell(level - 1, tile);
	if (below != nullptr && below->kind == ExtraplanarInfraKind::ViaductRamp) return below;
	/* A ground ramp is stored at its upper end. */
	const auto *above = FindExtraplanarInfraCell(level + 1, tile);
	return above != nullptr && above->IsElevated() && above->kind == ExtraplanarInfraKind::BridgeHeadRamp ? above : nullptr;
}

/** Highest elevation shown on a tile while a level is selected: one above it on a ramp which starts there, see #DrawElevatedRail. */
int GetElevatedViewCeiling(TileIndex tile)
{
	if (!_elevated_rail_mode) return _rail_slice_level;
	const auto *cell = FindElevatedRailCell(_rail_slice_level, tile);
	if (cell == nullptr) return _rail_slice_level;
	const bool foot = (cell->kind == ExtraplanarInfraKind::ViaductRamp && cell->level == _rail_slice_level) ||
			(cell->kind == ExtraplanarInfraKind::BridgeHeadRamp && cell->level == _rail_slice_level + 1);
	return _rail_slice_level + (foot ? 1 : 0);
}

/** Whether the surface of this tile carries the foot of an elevated railway. */
bool IsElevatedGroundRamp(TileIndex tile)
{
	if (!IsElevatedRailAbove(tile)) return false;
	const auto *head = FindExtraplanarBridgeHead(tile);
	return head != nullptr && head->IsElevated();
}

/**
 * Whether this is the head of a road bridge which an elevated road can carry on from without a slope:
 * on flat ground, with the bridge at the height of that road.
 * @param head Tile which may be the head.
 * @param dir Direction from the elevated road into the head.
 * @param level Height of the elevated road.
 */
bool IsBridgeHeadForDeck(TileIndex head, DiagDirection dir, int level)
{
	return IsBridgeTile(head) && GetTunnelBridgeTransportType(head) == TransportType::Road && !IsCustomBridgeHeadTile(head) &&
			GetTileSlope(head) == SLOPE_FLAT && GetTunnelBridgeDirection(head) == dir && GetBridgeHeight(head) == level;
}

/**
 * Whether this is the flat head of a road bridge: one on flat ground which an elevated road reaches at
 * the height of the bridge. It stands level with that road instead of sloping down to the ground.
 * This follows from what lies next to it, so it needs no record of its own.
 */
bool IsRaisedBridgeHead(TileIndex tile)
{
	if (_elevated_rail_levels.empty() || !IsBridgeTile(tile) || GetTunnelBridgeTransportType(tile) != TransportType::Road) return false;
	if (IsCustomBridgeHeadTile(tile) || GetTileSlope(tile) != SLOPE_FLAT) return false;
	const DiagDirection dir = GetTunnelBridgeDirection(tile);
	const TileIndex from = AddTileIndexDiffCWrap(tile, TileIndexDiffCByDiagDir(ReverseDiagDir(dir)));
	if (from == INVALID_TILE || IsTileType(from, TileType::Station) || IsTileType(from, TileType::TunnelBridge)) return false;
	/* A road on the ground that leads to the head keeps the ramp down to it. One that only passes below the elevated road does not. */
	if (IsTileType(from, TileType::Road) && (GetAnyRoadBits(from, RoadTramType::Road) | GetAnyRoadBits(from, RoadTramType::Tram)).Any(DiagDirToRoadBits(dir))) return false;
	const int level = GetTileZ(tile) + 1;
	const auto *cell = FindElevatedRailCell(level, from);
	if (cell == nullptr || cell->kind != ExtraplanarInfraKind::Viaduct) return false;
	const auto road = _buried_roads.find({level, from});
	return road != _buried_roads.end() && static_cast<RoadBits>(road->second.bits).Any(DiagDirToRoadBits(dir));
}

/** Find the elevated ramp by which a road leaves the surface of this tile. */
const ExtraplanarInfraCell *FindElevatedRoadRamp(TileIndex tile)
{
	return IsElevatedGroundRamp(tile) && _unfinished_road_portals.contains(tile) ? FindExtraplanarBridgeHead(tile) : nullptr;
}

/**
 * Direction in which the entrance on a flat tile descends from the surface to the level below it.
 * The entrance is a mouth like that on a slope, but it stands on flat ground and holds a ramp of its own,
 * stored like every underground ramp at its lower end.
 * @return The direction, or DiagDirection::Invalid when there is no such entrance.
 */
std::set<TileIndex> _open_cuts;

DiagDirection GetWalledEntranceDirection(TileIndex tile)
{
	if (!IsValidTile(tile)) return DiagDirection::Invalid;
	const bool rail = _unfinished_portals.contains(tile);
	if (!rail && !_unfinished_road_portals.contains(tile)) return DiagDirection::Invalid;
	const auto [slope, z] = GetTileSlopeZ(tile);
	if (slope != SLOPE_FLAT) return DiagDirection::Invalid;
	DiagDirection uphill = DiagDirection::Invalid;
	if (rail) {
		if (const auto it = _buried_tracks.find({z - 1, tile}); it != _buried_tracks.end()) uphill = it->second.uphill;
	} else if (const auto it = _buried_roads.find({z - 1, tile}); it != _buried_roads.end()) {
		uphill = it->second.uphill;
	}
	return uphill == DiagDirection::Invalid ? uphill : ReverseDiagDir(uphill);
}

/** Whether a flat tile holds an entrance to the level below the surface. */
bool IsWalledEntrance(TileIndex tile)
{
	return GetWalledEntranceDirection(tile) != DiagDirection::Invalid;
}

/**
 * Whether the floor level below a flat tile carries on without a wall across one of its sides:
 * the neighbour is a dug tile, or an entrance which descends towards this tile.
 */
bool IsOpenCutJoined(TileIndex tile, DiagDirection side)
{
	const TileIndex next = AddTileIndexDiffCWrap(tile, TileIndexDiffCByDiagDir(side));
	if (next == INVALID_TILE || GetTileZ(next) != GetTileZ(tile)) return false;
	return IsOpenCut(next) || GetWalledEntranceDirection(next) == ReverseDiagDir(side);
}

/**
 * Decide whether dragging track or road over some tiles lays it on the floor of dug tiles.
 * @param tiles Tiles of the drag.
 * @param[out] level Elevation of the floor, when the result is OpenCutDrag::Floor.
 */
OpenCutDrag ClassifyOpenCutDrag(const std::vector<TileIndex> &tiles, int &level)
{
	const auto cut = std::ranges::find_if(tiles, [](TileIndex t) { return IsOpenCut(t); });
	if (cut == tiles.end()) return OpenCutDrag::None;
	const int ground = GetTileZ(*cut);
	for (const TileIndex t : tiles) {
		if ((!IsOpenCut(t) && !IsWalledEntrance(t)) || int(GetTileZ(t)) != ground) return OpenCutDrag::Mixed;
	}
	level = ground - 1;
	return OpenCutDrag::Floor;
}

/** Whether a vehicle on the ramp of an entrance has passed below its roof, seen from above the ground. */
bool IsVehicleBelowEntranceRoof(const Vehicle *v)
{
	if (_unfinished_portals.empty() && _unfinished_road_portals.empty()) return false;
	const TileIndex tile = TileVirtXY(v->x_pos, v->y_pos);
	const DiagDirection dir = GetWalledEntranceDirection(tile);
	if (dir == DiagDirection::Invalid || (_underground_rail_view && _rail_slice_level < int(GetTileZ(tile)))) return false;
	if (const TileIndex below = AddTileIndexDiffCWrap(tile, TileIndexDiffCByDiagDir(dir)); below != INVALID_TILE && IsOpenCut(below) && GetTileZ(below) == GetTileZ(tile)) return false;
	if (v->z_pos < (int(GetTileZ(tile)) - 1) * int(TILE_HEIGHT) || v->z_pos > int(GetTileZ(tile)) * int(TILE_HEIGHT)) return false;
	const int along = (DiagDirToAxis(dir) == Axis::X ? v->x_pos : v->y_pos) & TILE_UNIT_MASK;
	const int progress = dir == AxisToDiagDir(DiagDirToAxis(dir)) ? along : int(TILE_SIZE) - 1 - along;
	/* As in a tunnel, the near side of the roof hides the front of a vehicle earlier than the far side. */
	const DiagDirection seen = ToView(dir);
	return progress >= (seen == DiagDirection::SE || seen == DiagDirection::SW ? 8 : 12);
}

/** Whether this piece of a train's route lies on an elevated railway. */
bool IsElevatedRailStep(const ExtraplanarRouteStep &step)
{
	return FindElevatedRailCell(std::max(step.entry_level, step.exit_level), step.tile) != nullptr;
}

/**
 * Lowest rail elevation permitted by whatever stands on the surface.
 * @return The elevation, or INT_MAX when the structure must not be built over.
 */
static int GetLowestElevatedRailLevel(TileIndex tile)
{
	const int top = GetTileMaxZ(tile);
	switch (GetTileType(tile)) {
		case TileType::Clear:
		case TileType::Trees:
			return top + 1;

		case TileType::Water:
			return IsWater(tile) || IsCoast(tile) ? top + 1 : INT_MAX;

		case TileType::Railway:
			return IsRailDepot(tile) ? top + 2 : top + 1;

		case TileType::Road:
			return IsRoadDepot(tile) ? top + 2 : top + 1;

		case TileType::TunnelBridge:
			return IsTunnel(tile) ? top + 1 : GetBridgeHeight(tile) + 1;

		case TileType::Station:
			return HasStationRail(tile) || IsAnyRoadStop(tile) || IsRoadWaypoint(tile) ? top + 2 : INT_MAX;

		case TileType::Object:
			if (IsElevatedGroundRamp(tile)) return top + 2;
			return IsObjectType(tile, OBJECT_OWNED_LAND) ? top + 1 : INT_MAX;

		default:
			return INT_MAX;
	}
}

/**
 * Check, and where needed clear, the space for a new elevated piece.
 * @param flags Command flags. Trees below the deck are removed on execution.
 * @param tile Tile to build over.
 * @param low Lowest rail elevation of the piece.
 * @param high Highest rail elevation of the piece.
 * @return Cost of clearing the space, or an error.
 */
CommandCost CheckElevatedRailSite(DoCommandFlags flags, TileIndex tile, int low, int high)
{
	if (!IsValidTile(tile)) return CMD_ERROR;
	const int lowest = GetLowestElevatedRailLevel(tile);
	if (lowest == INT_MAX) return CommandCost(STR_ERROR_ELEVATED_RAIL_OBSTRUCTED);
	if (low < lowest) return CommandCost(STR_ERROR_ELEVATED_RAIL_TOO_LOW);
	if (high > int(GetTileZ(tile)) + _settings_game.construction.max_bridge_height) return CommandCost(STR_ERROR_BRIDGE_TOO_HIGH_FOR_TERRAIN);
	for (int level = low; level <= high; ++level) {
		if (FindElevatedRailCell(level, tile) != nullptr || FindExtraplanarInfraCell(level, tile) != nullptr) return CommandCost(STR_ERROR_ELEVATED_RAIL_IN_THE_WAY);
	}
	if (IsBridgeAbove(tile)) {
		const int bridge = GetBridgeHeight(GetNorthernBridgeEnd(tile));
		if (bridge >= low && bridge <= high) return CommandCost(STR_ERROR_MUST_DEMOLISH_BRIDGE_FIRST);
	}
	if (IsElevatedPlatformBelow(low, tile)) return CommandCost(STR_ERROR_ELEVATED_RAIL_TOO_LOW);
	if (IsTileType(tile, TileType::Trees)) return Command<Commands::LandscapeClear>::Do(flags, tile);
	return CommandCost(ExpensesType::Construction);
}

/** Whether construction at this level stands in the open air, or on an existing deck, instead of below the ground. */
bool IsElevatedLevel(int level, TileIndex tile)
{
	return QueryExtraplanarVoxel(level, tile).domain == ExtraplanarVoxelDomain::AerialEmpty || FindElevatedRailCell(level, tile) != nullptr;
}

/** Whether a station platform stands too close below something new at this level. Its roof needs two levels. */
bool IsElevatedPlatformBelow(int level, TileIndex tile)
{
	if (!IsElevatedRailAbove(tile)) return false;
	if (FindElevatedRailCell(level - 1, tile) == nullptr) return false;
	if (const auto *rail = GetExtraplanarRailPieceExact(level - 1, tile); rail != nullptr && rail->HasFacility()) return true;
	const auto road = _buried_roads.find({level - 1, tile});
	return road != _buried_roads.end() && road->second.HasFacility();
}

/**
 * Check whether a deck may carry a platform or a waypoint.
 * @param level Elevation of the rails.
 * @param tile Tile of the facility.
 * @param waypoint Whether to build a waypoint instead of a station.
 */
CommandCost CheckElevatedPlatformSite(int level, TileIndex tile, bool waypoint)
{
	const auto *cell = FindElevatedRailCell(level, tile);
	if (cell != nullptr && cell->kind != ExtraplanarInfraKind::Viaduct) return CommandCost(STR_ERROR_LAND_SLOPED_IN_WRONG_DIRECTION);
	if (waypoint) return CommandCost();
	if (FindElevatedRailCell(level + 1, tile) != nullptr) return CommandCost(STR_ERROR_ELEVATED_RAIL_IN_THE_WAY);
	if (IsBridgeAbove(tile) && GetBridgeHeight(GetNorthernBridgeEnd(tile)) == level + 1) return CommandCost(STR_ERROR_MUST_DEMOLISH_BRIDGE_FIRST);
	return CommandCost();
}

/** Height in pixels by which the sign of a station is raised to stand above its elevated platforms. */
int GetElevatedFacilitySignHeight(const BaseStation *st)
{
	if (!IsValidTile(st->xy) || !IsElevatedRailAbove(st->xy)) return 0;
	for (auto it = _elevated_rail_levels.at(st->xy).rbegin(); it != _elevated_rail_levels.at(st->xy).rend(); ++it) {
		const auto *rail = GetExtraplanarRailPieceExact(*it, st->xy);
		const auto road = _buried_roads.find({*it, st->xy});
		if ((rail != nullptr && rail->facility == st->index.base()) ||
				(road != _buried_roads.end() && road->second.facility == st->index.base())) return (*it - int(GetTileZ(st->xy))) * int(TILE_HEIGHT);
	}
	return 0;
}

/**
 * Check a new surface structure against the elevated railway above it.
 * @param tile Tile of the new structure.
 * @param clearance Levels needed between the highest corner and the rails.
 */
CommandCost CheckBuildBelowElevatedRail(TileIndex tile, int clearance)
{
	if (!IsElevatedRailAbove(tile)) return CommandCost();
	if (clearance == ELEVATED_RAIL_NEVER_BELOW || IsElevatedGroundRamp(tile) ||
			*_elevated_rail_levels.at(tile).begin() < int(GetTileMaxZ(tile)) + clearance) return CommandCost(STR_ERROR_ELEVATED_RAIL_IN_THE_WAY);
	return CommandCost();
}

/** Check whether the terrain below an elevated railway can take this new shape. */
CommandCost CheckElevatedRailTerraform(TileIndex tile, int z_min, int z_max)
{
	if (!IsElevatedRailAbove(tile)) return CommandCost();
	/* Whatever stands on the ground keeps the headroom it had. */
	const int lowest = GetLowestElevatedRailLevel(tile);
	const int headroom = lowest == INT_MAX ? 1 : lowest - int(GetTileMaxZ(tile));
	if (IsElevatedGroundRamp(tile) || *_elevated_rail_levels.at(tile).begin() < z_max + headroom) return CommandCost(STR_ERROR_ELEVATED_RAIL_IN_THE_WAY);
	if (GetHighestElevatedRailLevel(tile) > z_min + _settings_game.construction.max_bridge_height) return CommandCost(STR_ERROR_BRIDGE_TOO_HIGH_AFTER_LOWER_LAND);
	return CommandCost();
}

/** Price of one deck tile together with the pillars down to the ground. */
Money ElevatedRailCost(TileIndex tile, int level)
{
	return _price[Price::BuildBridge] * std::max(1, level - int(GetTileZ(tile)));
}

/** Refuse to remove a ground ramp which a train is using or has reserved. */
CommandCost CheckElevatedRampRemoval(TileIndex tile)
{
	const auto *head = FindExtraplanarBridgeHead(tile);
	if (head == nullptr) return CMD_ERROR;
	if (_underground_reservations.GetReservedTracks(tile, head->level) != TRACK_BIT_NONE) return CommandCost(STR_ERROR_TRAIN_IN_THE_WAY);
	const auto rail = _buried_tracks.find({head->level, tile});
	if (rail != _buried_tracks.end() && rail->second.signals != 0) return CommandCost(STR_ERROR_MUST_REMOVE_SIGNALS_FIRST);
	return CommandCost();
}

/** Forget the rail and structure of a ground ramp whose surface tile is being cleared. */
void RemoveElevatedGroundRamp(TileIndex tile)
{
	const auto *head = FindExtraplanarBridgeHead(tile);
	if (head == nullptr) return;
	const int level = head->level;
	_buried_tracks.erase({level, tile});
	RemoveElevatedRailCell(level, tile);
	NotifyBuriedTrackLayoutChange();
}

void ChangeOwnerOfElevatedRail(Owner old_owner, Owner new_owner)
{
	std::vector<std::pair<int, TileIndex>> removed;
	for (auto &[key, cell] : _extraplanar_infra) {
		if (!cell.IsElevated() || cell.owner != old_owner) continue;
		if (new_owner == INVALID_OWNER) {
			removed.push_back(key);
		} else {
			cell.owner = new_owner;
		}
	}
	for (const auto &[level, tile] : removed) RemoveElevatedRailCell(level, tile);
}

/**
 * Check, and on execution clear, the site of a ramp rising by one level.
 * @param flags Command flags.
 * @param tile Tile of the ramp.
 * @param level Elevation of the upper end.
 * @param uphill Direction in which the ramp rises.
 * @param[out] on_ground Whether the lower end stands on the surface, instead of joining another deck.
 * @return Cost of the structure and of clearing its site, or an error.
 */
static CommandCost PrepareElevatedRampSite(DoCommandFlags flags, TileIndex tile, int level, DiagDirection uphill, bool &on_ground)
{
	const auto [slope, ground] = GetTileSlopeZ(tile);
	on_ground = ground == level - 1 && (slope == SLOPE_FLAT || slope == InclinedSlope(uphill));
	CommandCost cost(ExpensesType::Construction, ElevatedRailCost(tile, level));

	if (on_ground) {
		if (IsElevatedGroundRamp(tile)) return CommandCost(STR_ERROR_ALREADY_BUILT);
		if (HasTileWaterGround(tile) || !Object::CanAllocateItem()) return CommandCost(STR_ERROR_CAN_T_BUILD_ON_WATER);
		if (IsElevatedRailAbove(tile) && *_elevated_rail_levels.at(tile).begin() <= level) return CommandCost(STR_ERROR_ELEVATED_RAIL_IN_THE_WAY);
		if (IsBridgeAbove(tile) && GetBridgeHeight(GetNorthernBridgeEnd(tile)) <= level) return CommandCost(STR_ERROR_MUST_DEMOLISH_BRIDGE_FIRST);
		CommandCost clear = Command<Commands::LandscapeClear>::Do(flags, tile);
		if (clear.Failed()) return clear;
		cost.AddCost(clear.GetCost());
	} else {
		if (int(GetTileMaxZ(tile)) >= level - 1) return CommandCost(STR_ERROR_LAND_SLOPED_IN_WRONG_DIRECTION);
		CommandCost site = CheckElevatedRailSite(flags, tile, level - 1, level);
		if (site.Failed()) return site;
		cost.AddCost(site.GetCost());
	}
	return cost;
}

/** Whether a ramp with its upper end at this elevation lies below the surface of the tile. */
static bool IsUndergroundRampSite(TileIndex tile, int level)
{
	return int(GetTileZ(tile)) >= level;
}

/**
 * Check the site of an underground ramp rising by one level.
 * The ramp carries its own slope, so the floor shared with the neighbouring tiles stays flat.
 * @param tile Tile of the ramp.
 * @param level Elevation of the upper end.
 * @return Cost of the excavation, or an error.
 */
static CommandCost CheckUndergroundRampSite(TileIndex tile, int level)
{
	if (int(GetTileZ(tile)) <= level) return CommandCost(STR_ERROR_UNDERGROUND_COVER);
	if (GetUndergroundGround(level + 1, tile).second <= level) return CommandCost(STR_ERROR_UNDERGROUND_NO_CLEARANCE);
	for (int z : {level - 1, level}) {
		if (GetUndergroundGround(z, tile) != std::pair{SLOPE_FLAT, z}) return CommandCost(STR_ERROR_FLAT_LAND_REQUIRED);
		if (const auto rail = FindBuriedTile(z, tile); rail != _buried_tracks.end()) {
			/* Older saves kept a trackless grade after demolishing its rail. */
			if (rail->second.bits != 0) return CommandCost(STR_ERROR_MUST_REMOVE_RAILROAD_TRACK);
			if (auto owner = CheckOwnership(static_cast<Owner>(rail->second.owner)); owner.Failed()) return owner;
		}
		if (FindBuriedRoadTile(z, tile) != _buried_roads.end()) return CommandCost(STR_ERROR_MUST_REMOVE_ROAD_FIRST);
		if (IsTunnelInWay(tile, z, ITIWF_IGNORE_BURIED_TRACK | ITIWF_IGNORE_BURIED_ROAD)) return CommandCost(STR_ERROR_ANOTHER_TUNNEL_IN_THE_WAY);
	}
	return CommandCost(ExpensesType::Construction, TunnelExcavationCost(1));
}

/** Whether a ramp with its upper end at this elevation leads down from the flat surface of the tile. */
static bool IsWalledEntranceSite(TileIndex tile, int level)
{
	const auto [slope, z] = GetTileSlopeZ(tile);
	return slope == SLOPE_FLAT && z == level;
}

/**
 * Check, and on execution clear, the site of an entrance from flat ground to the level below.
 * The surrounding land keeps its shape: vertical walls enclose the ramp.
 * @param flags Command flags.
 * @param tile Tile of the entrance.
 * @param level Elevation of the surface.
 * @param uphill Direction in which the ramp rises to the surface.
 * @return Cost of the excavation and of clearing the site, or an error.
 */
static CommandCost PrepareWalledEntranceSite(DoCommandFlags flags, TileIndex tile, int level, DiagDirection uphill)
{
	if (IsOpenCut(tile) || _unfinished_portals.contains(tile) || _unfinished_road_portals.contains(tile)) return CommandCost(STR_ERROR_ALREADY_BUILT);
	if (HasTileWaterGround(tile) || !Object::CanAllocateItem()) return CommandCost(STR_ERROR_CAN_T_BUILD_ON_WATER);
	if (IsTileType(tile, TileType::TunnelBridge) || !HasUndergroundPortalBridgeClearance(tile, uphill)) return CommandCost(STR_ERROR_MUST_DEMOLISH_BRIDGE_FIRST);
	const int low = level - 1;
	if (GetUndergroundGround(low, tile) != std::pair{SLOPE_FLAT, low}) return CommandCost(STR_ERROR_FLAT_LAND_REQUIRED);
	if (const auto rail = FindBuriedTile(low, tile); rail != _buried_tracks.end()) {
		if (rail->second.bits != 0) return CommandCost(STR_ERROR_MUST_REMOVE_RAILROAD_TRACK);
		if (auto owner = CheckOwnership(static_cast<Owner>(rail->second.owner)); owner.Failed()) return owner;
	}
	if (FindBuriedRoadTile(low, tile) != _buried_roads.end()) return CommandCost(STR_ERROR_MUST_REMOVE_ROAD_FIRST);
	if (IsTunnelInWay(tile, low, ITIWF_IGNORE_BURIED_TRACK | ITIWF_IGNORE_BURIED_ROAD)) return CommandCost(STR_ERROR_ANOTHER_TUNNEL_IN_THE_WAY);
	CommandCost cost = Command<Commands::LandscapeClear>::Do(flags, tile);
	if (cost.Succeeded()) cost.AddCost(_price[Price::BuildTunnel]);
	return cost;
}

/**
 * Check, and on execution dig, one tile down by one level between vertical walls.
 * @param flags Command flags.
 * @param tile Tile to dig.
 * @return Cost of the excavation and of clearing the site, or an error.
 */
static CommandCost DigOpenCutTile(DoCommandFlags flags, TileIndex tile)
{
	if (IsOpenCut(tile) || _unfinished_portals.contains(tile) || _unfinished_road_portals.contains(tile)) return CommandCost(STR_ERROR_ALREADY_BUILT);
	if (HasTileWaterGround(tile) || !Object::CanAllocateItem()) return CommandCost(STR_ERROR_CAN_T_BUILD_ON_WATER);
	if (IsTileType(tile, TileType::TunnelBridge) || IsBridgeAbove(tile)) return CommandCost(STR_ERROR_MUST_DEMOLISH_BRIDGE_FIRST);
	const auto [slope, z] = GetTileSlopeZ(tile);
	const int low = z - 1;
	if (slope != SLOPE_FLAT || GetUndergroundGround(low, tile) != std::pair{SLOPE_FLAT, low}) return CommandCost(STR_ERROR_FLAT_LAND_REQUIRED);
	/* Plain track which already runs here is uncovered; stations, depots and ramps must go first. */
	if (const auto rail = FindBuriedTile(low, tile); rail != _buried_tracks.end()) {
		if (rail->second.HasFacility() || rail->second.uphill != DiagDirection::Invalid) return CommandCost(STR_ERROR_MUST_REMOVE_RAILROAD_TRACK);
		if (auto owner = CheckOwnership(static_cast<Owner>(rail->second.owner)); owner.Failed()) return owner;
	}
	if (const auto road = FindBuriedRoadTile(low, tile); road != _buried_roads.end()) {
		if (road->second.HasFacility() || road->second.uphill != DiagDirection::Invalid) return CommandCost(STR_ERROR_MUST_REMOVE_ROAD_FIRST);
		if (auto owner = CheckOwnership(static_cast<Owner>(road->second.owner)); owner.Failed()) return owner;
	}
	if (IsTunnelInWay(tile, low, ITIWF_IGNORE_BURIED_TRACK | ITIWF_IGNORE_BURIED_ROAD)) return CommandCost(STR_ERROR_ANOTHER_TUNNEL_IN_THE_WAY);
	CommandCost cost = Command<Commands::LandscapeClear>::Do(DoCommandFlags{flags}.Set(DoCommandFlag::Auto), tile);
	if (cost.Failed()) return cost;
	cost.AddCost(_price[Price::BuildTunnel]);
	if (flags.Test(DoCommandFlag::Execute)) {
		BuildObject(OBJECT_OWNED_LAND, tile, _current_company);
		_open_cuts.insert(tile);
		MarkWholeScreenDirty();
	}
	return cost;
}

/**
 * Dig an area of flat land one level down, without changing the shape of the land around it.
 * @param flags Command flags.
 * @param tile End of the dragged area.
 * @param start_tile Start of the dragged area.
 */
CommandCost CmdOpenCut(DoCommandFlags flags, TileIndex tile, TileIndex start_tile)
{
	if (!Company::IsValidID(_current_company) || !IsValidTile(tile) || !IsValidTile(start_tile)) return CMD_ERROR;
	CommandCost total(ExpensesType::Construction);
	CommandCost error(STR_ERROR_ALREADY_BUILT);
	bool any = false;
	for (const TileIndex t : TileArea(start_tile, tile)) {
		const CommandCost cost = DigOpenCutTile(flags, t);
		if (cost.Failed()) {
			error = cost;
			continue;
		}
		any = true;
		total.AddCost(cost.GetCost());
	}
	return any ? total : error;
}

/** Whether a ramp may be built with these basic parameters. */
static bool IsValidElevatedRamp(TileIndex tile, int level, DiagDirection uphill)
{
	return Company::IsValidID(_current_company) && IsValidTile(tile) && IsValidDiagDirection(uphill) &&
			level > -16 && level <= std::min<int>(_settings_game.construction.map_height_limit + 1, MAX_TILE_HEIGHT);
}

/**
 * Build a railway ramp rising by one level: from the ground to a deck or down from flat ground, between two decks, or between two levels underground.
 * @param flags Command flags.
 * @param tile Tile of the ramp.
 * @param type Rail type.
 * @param level Elevation of the upper end.
 * @param uphill Direction in which the ramp rises.
 */
CommandCost CmdElevatedRamp(DoCommandFlags flags, TileIndex tile, uint8_t type, int16_t level, DiagDirection uphill)
{
	const RailType rt = static_cast<RailType>(type);
	if (!ValParamRailType(rt) || !IsValidElevatedRamp(tile, level, uphill)) return CMD_ERROR;

	if (IsOpenCut(tile) && level > int(GetTileZ(tile))) return CommandCost(STR_ERROR_OBJECT_IN_THE_WAY);
	const bool entrance = IsWalledEntranceSite(tile, level);
	const bool underground = !entrance && IsUndergroundRampSite(tile, level);
	bool on_ground = false;
	CommandCost cost = entrance ? PrepareWalledEntranceSite(flags, tile, level, uphill) : underground ? CheckUndergroundRampSite(tile, level) : PrepareElevatedRampSite(flags, tile, level, uphill, on_ground);
	if (cost.Failed()) return cost;
	cost.AddCost(RailBuildCost(rt));

	if (flags.Test(DoCommandFlag::Execute)) {
		const uint32_t label = FlattenNewGRFLabel(GetRailTypeInfo(rt)->label);
		const uint8_t bits = TrackToTrackBits(DiagDirToDiagTrack(uphill));
		if (on_ground) {
			BuildObject(OBJECT_OWNED_LAND, tile, _current_company);
			AddElevatedRailCell(level, tile, ExtraplanarInfraKind::BridgeHeadRamp, _current_company, uphill);
			_buried_tracks[{level, tile}] = {tile, level, label, bits, static_cast<uint8_t>(_current_company.base())};
		} else if (entrance) {
			const int16_t low = level - 1;
			BuildObject(OBJECT_OWNED_LAND, tile, _current_company);
			if (const auto old = FindBuriedTile(low, tile); old != _buried_tracks.end()) _buried_tracks.erase(old);
			_buried_tracks[{low, tile}] = {tile, low, label, bits, static_cast<uint8_t>(_current_company.base()), uphill};
			_unfinished_portals.emplace(tile, label);
			RecordBlueprintUndoPortal(tile, INT16_MIN);
			MarkWholeScreenDirty();
		} else {
			if (underground) {
				if (const auto old = FindBuriedTile(level - 1, tile); old != _buried_tracks.end()) _buried_tracks.erase(old);
				if (const auto old = FindBuriedTile(level, tile); old != _buried_tracks.end()) _buried_tracks.erase(old);
			} else {
				AddElevatedRailCell(level - 1, tile, ExtraplanarInfraKind::ViaductRamp, _current_company, uphill);
			}
			_buried_tracks[{level - 1, tile}] = {tile, static_cast<int16_t>(level - 1), label, bits, static_cast<uint8_t>(_current_company.base()), uphill};
			if (underground) {
				MarkWholeScreenDirty();
				SetBlueprintUndoGroupLevel(level);
				RecordBlueprintUndoRailTrack(tile, DiagDirToDiagTrack(uphill), rt);
			}
		}
		NotifyBuriedTrackLayoutChange();
		MarkAllViewportMapLandscapesDirty();
		MarkTileDirtyByTile(tile, VMDF_NONE, level - int(GetTileZ(tile)));
	}
	return cost;
}

/**
 * Build a road ramp rising by one level: from the ground to a deck or down from flat ground, between two decks, or between two levels underground.
 * @param flags Command flags.
 * @param tile Tile of the ramp.
 * @param type Road type.
 * @param level Elevation of the upper end.
 * @param uphill Direction in which the ramp rises.
 */
CommandCost CmdElevatedRoadRamp(DoCommandFlags flags, TileIndex tile, RoadType type, int16_t level, DiagDirection uphill)
{
	if (!ValParamRoadType(type) || !IsValidElevatedRamp(tile, level, uphill)) return CMD_ERROR;

	if (IsOpenCut(tile) && level > int(GetTileZ(tile))) return CommandCost(STR_ERROR_OBJECT_IN_THE_WAY);
	const bool entrance = IsWalledEntranceSite(tile, level);
	const bool underground = !entrance && IsUndergroundRampSite(tile, level);
	bool on_ground = false;
	if (entrance && RoadNoTunnels(type)) return CommandCost(STR_ERROR_TUNNEL_DISALLOWED_ROAD);
	CommandCost cost = entrance ? PrepareWalledEntranceSite(flags, tile, level, uphill) : underground ? CheckUndergroundRampSite(tile, level) : PrepareElevatedRampSite(flags, tile, level, uphill, on_ground);
	if (cost.Failed()) return cost;
	cost.AddCost(RoadBuildCost(type) * 2);

	if (flags.Test(DoCommandFlag::Execute)) {
		if (on_ground) {
			/* The foot is a mouth like that of a tunnel, but it leads up to the deck. */
			BuildObject(OBJECT_OWNED_LAND, tile, _current_company);
			AddElevatedRailCell(level, tile, ExtraplanarInfraKind::BridgeHeadRamp, _current_company, uphill);
			_unfinished_road_portals.emplace(tile, static_cast<uint8_t>(type));
		} else if (entrance) {
			const int16_t low = level - 1;
			BuildObject(OBJECT_OWNED_LAND, tile, _current_company);
			_buried_roads.emplace(std::make_pair(low, tile), BuriedRoad{tile, low, AxisToRoadBits(DiagDirToAxis(uphill)).base(),
					static_cast<uint8_t>(_current_company.base()), static_cast<uint8_t>(type), uphill});
			_unfinished_road_portals.emplace(tile, static_cast<uint8_t>(type));
			RecordBlueprintUndoPortal(tile, INT16_MIN);
			MarkWholeScreenDirty();
		} else {
			const int16_t low = level - 1;
			if (!underground) AddElevatedRailCell(low, tile, ExtraplanarInfraKind::ViaductRamp, _current_company, uphill);
			_buried_roads.emplace(std::make_pair(low, tile), BuriedRoad{tile, low, AxisToRoadBits(DiagDirToAxis(uphill)).base(),
					static_cast<uint8_t>(_current_company.base()), static_cast<uint8_t>(type), uphill});
			if (underground) {
				SetBlueprintUndoGroupLevel(level);
				RecordBlueprintUndoBuriedRoad(tile, level, type, AxisToRoadBits(DiagDirToAxis(uphill)), DRD_NONE, DRD_NONE);
			}
		}
		NotifyBuriedRoadLayoutChange();
		MarkTileDirtyByTile(tile, VMDF_NONE, level - int(GetTileZ(tile)));
	}
	return cost;
}
