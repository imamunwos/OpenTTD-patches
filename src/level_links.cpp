/* SPDX-License-Identifier: GPL-2.0-or-later */
/** @file level_links.cpp Where track and road at different elevations can be joined, and what lies above each other on a tile. */

#include "stdafx.h"
#include "level_links.h"

#include <algorithm>
#include <map>
#include <tuple>
#include "bridge_map.h"
#include "command_func.h"
#include "company_base.h"
#include "company_func.h"
#include "elevated_rail.h"
#include "extraplanar_infra.h"
#include "rail.h"
#include "road.h"
#include "road_func.h"
#include "settings_type.h"
#include "tile_map.h"
#include "track_func.h"
#include "tunnel_map.h"
#include "tunnelbridge_cmd.h"
#include "tunnelbridge_map.h"
#include "underground_rail.h"
#include "underground_road.h"
#include "station_base.h"
#include "viewport_func.h"
#include "window_func.h"

#include "table/strings.h"

#include "safeguards.h"

LevelLinks _level_links;

/** Whether the end of a piece at this elevation is on the ground, where the ordinary view shows how it continues. */
static bool IsLevelOnGround(TileIndex tile, int level, bool elevated)
{
	return elevated ? level <= int(GetTileMaxZ(tile)) : level >= int(GetTileZ(tile));
}

/**
 * Whether something on the tile next to this one is joined to it.
 * @param tile Tile with laid track or road.
 * @param side Side of that tile.
 * @param level Elevation at that side.
 * @param road Look for road instead of track.
 */
static bool ContinuesOnNextTile(TileIndex tile, DiagDirection side, int level, bool road)
{
	const TileIndex next = AddTileIndexDiffCWrap(tile, TileIndexDiffCByDiagDir(side));
	if (!IsValidTile(next)) return true;
	const DiagDirection back = ReverseDiagDir(side);
	const auto *cell = FindElevatedRailCell(level, next);
	if (road) {
		if (IsRaisedBridgeHead(next) && int(GetTileZ(next)) + 1 == level && GetTunnelBridgeDirection(next) == side) return true;
		if (_unfinished_road_portals.contains(next) && GetRoadPortalLevel(next) == level && GetRoadPortalDirection(next) == back) return true;
		const auto it = cell != nullptr ? _buried_roads.find({cell->level, next}) : FindBuriedRoadTile(level, next);
		if (it == _buried_roads.end()) return false;
		const BuriedRoad &piece = it->second;
		return (cell != nullptr || piece.level + (piece.uphill == back) == level) && static_cast<RoadBits>(piece.bits).Any(DiagDirToRoadBits(back));
	}
	if (const auto portal = GetExtraplanarPortalInfo(next); portal.has_value() && portal->kind == ExtraplanarPortalKind::UndergroundTunnel &&
			portal->level == level && portal->inward_dir == back) return true;
	const auto it = cell != nullptr ? _buried_tracks.find({cell->level, next}) : FindBuriedTile(level, next);
	if (it == _buried_tracks.end()) return false;
	const BuriedTrack &piece = it->second;
	return (cell != nullptr || piece.level + (piece.uphill == back) == level) && (static_cast<TrackBits>(piece.bits) & DiagdirReachesTracks(side)) != TRACK_BIT_NONE;
}

/** Call a function for every side at which a piece of track ends. */
template <typename F>
static void ForEachLooseEnd(const BuriedTrack &rail, bool elevated, F visit)
{
	DiagDirections sides{};
	if (rail.IsDepot()) {
		sides.Set(rail.depot_facing);
	} else {
		for (Track track : SetTrackBitIterator(static_cast<TrackBits>(rail.bits))) {
			const Trackdir td = TrackToTrackdir(track);
			sides.Set(TrackdirToExitdir(td));
			sides.Set(TrackdirToExitdir(ReverseTrackdir(td)));
		}
	}
	for (DiagDirection side : EnumRange(DiagDirection::End)) {
		if (!sides.Test(side)) continue;
		const int level = rail.level + (rail.uphill == side);
		if (!IsLevelOnGround(rail.tile, level, elevated) && !ContinuesOnNextTile(rail.tile, side, level, false)) visit(side, level);
	}
}

/** Call a function for every side at which a piece of road ends. */
template <typename F>
static void ForEachLooseEnd(const BuriedRoad &road, bool elevated, F visit)
{
	const RoadBits bits = static_cast<RoadBits>(road.bits);
	for (DiagDirection side : EnumRange(DiagDirection::End)) {
		const int level = road.level + (road.uphill == side);
		if (IsLevelOnGround(road.tile, level, elevated)) continue;
		if (bits.Any(DiagDirToRoadBits(side))) {
			if (!ContinuesOnNextTile(road.tile, side, level, true)) visit(side, level);
		} else if (!road.HasFacility() && bits == DiagDirToRoadBits(ReverseDiagDir(side))) {
			/* A road with a single half goes on through the missing one. */
			visit(side, level);
		}
	}
}

/** Whether a slope between two ends can be built. */
static bool CanJoinLevels(TileIndex tile, const LevelLinkEnd &end, int upper, DiagDirection uphill)
{
	if (_elevated_rail_mode && int(GetTileZ(tile)) >= upper) return false;
	if (end.road) return Command<Commands::ElevatedRoadRamp>::Do(DoCommandFlag::Auto, tile, static_cast<RoadType>(end.type), int16_t(upper), uphill).Succeeded();
	const RailType type = GetRailTypeByLabel(UnflattenNewGRFLabel<RailTypeLabel>(end.type));
	return type != INVALID_RAILTYPE && Command<Commands::ElevatedRamp>::Do(DoCommandFlag::Auto, tile, type, int16_t(upper), uphill).Succeeded();
}

/** Find the marked places again, and redraw the view if they changed. */
void UpdateLevelLinks()
{
	LevelLinks links;
	if (_underground_rail_view && _underground_other_levels != OtherLevelsView::Hidden) {
		for (const auto &[key, rail] : _buried_tracks) {
			if (rail.bits == 0 || (FindElevatedRailCell(rail.level, rail.tile) != nullptr) != _elevated_rail_mode) continue;
			ForEachLooseEnd(rail, _elevated_rail_mode, [&](DiagDirection side, int level) { links.ends.emplace_back(rail.tile, level, side, false, rail.label); });
		}
		for (const auto &[key, road] : _buried_roads) {
			if (road.bits == 0 || (FindElevatedRailCell(road.level, road.tile) != nullptr) != _elevated_rail_mode) continue;
			ForEachLooseEnd(road, _elevated_rail_mode, [&](DiagDirection side, int level) { links.ends.emplace_back(road.tile, level, side, true, road.roadtype); });
		}

		if (Company::IsValidID(_local_company) && _current_company == _local_company) {
			std::multimap<std::tuple<TileIndex, DiagDirection, bool>, const LevelLinkEnd *> others;
			for (const LevelLinkEnd &end : links.ends) {
				if (end.level != _rail_slice_level) others.emplace(std::tuple{end.tile, end.side, end.road}, &end);
			}
			for (const LevelLinkEnd &end : links.ends) {
				if (end.level != _rail_slice_level) continue;
				const auto offset = TileIndexDiffCByDiagDir(end.side);
				const TileIndex tile = AddTileIndexDiffCWrap(end.tile, offset);
				const TileIndex far = IsValidTile(tile) ? AddTileIndexDiffCWrap(tile, offset) : INVALID_TILE;
				if (!IsValidTile(far)) continue;
				const auto [first, last] = others.equal_range({far, ReverseDiagDir(end.side), end.road});
				for (auto it = first; it != last; ++it) {
					const LevelLinkEnd &other = *it->second;
					if (std::abs(other.level - end.level) != 1) continue;
					if (end.road && GetRoadTramType(static_cast<RoadType>(end.type)) != GetRoadTramType(static_cast<RoadType>(other.type))) continue;
					const bool up = other.level > end.level;
					if (!CanJoinLevels(tile, end, std::max(end.level, other.level), up ? end.side : ReverseDiagDir(end.side))) continue;
					if (std::ranges::find(links.joints, tile) == links.joints.end()) links.joints.push_back(tile);
				}
			}
		}
	}
	if (links == _level_links) return;
	_level_links = std::move(links);
	MarkWholeScreenDirty();
}

/** What the surface of a tile is used for. */
static StringID GetGroundContent(TileIndex tile)
{
	if (_unfinished_portals.contains(tile) || _unfinished_road_portals.contains(tile)) return STR_LEVEL_LIST_PORTAL;
	switch (GetTileType(tile)) {
		case TileType::Railway: return STR_LEVEL_LIST_GROUND_RAIL;
		case TileType::Road: return STR_LEVEL_LIST_GROUND_ROAD;
		case TileType::House:
		case TileType::Industry: return STR_LEVEL_LIST_GROUND_BUILDING;
		case TileType::Station: return STR_LEVEL_LIST_GROUND_STATION;
		case TileType::Water: return STR_LEVEL_LIST_GROUND_WATER;
		case TileType::TunnelBridge: return IsTunnel(tile) ? STR_LEVEL_LIST_PORTAL : STR_LEVEL_LIST_GROUND_BRIDGE;
		default: return STR_LEVEL_LIST_GROUND;
	}
}

/** What lies at one elevation of a tile. */
static StringID GetLevelContent(TileIndex tile, int level)
{
	if (const auto it = FindBuriedTile(level, tile); it != _buried_tracks.end() && it->second.bits != 0) {
		const BuriedTrack &rail = it->second;
		if (rail.IsDepot()) return STR_LEVEL_LIST_RAIL_DEPOT;
		if (rail.HasFacility()) {
			const BaseStation *st = BaseStation::GetIfValid(StationID{rail.facility});
			return st != nullptr && !Station::IsExpected(st) ? STR_LEVEL_LIST_WAYPOINT : STR_LEVEL_LIST_STATION;
		}
		const auto *cell = FindElevatedRailCell(rail.level, tile);
		if (rail.uphill != DiagDirection::Invalid || (cell != nullptr && cell->kind == ExtraplanarInfraKind::BridgeHeadRamp)) return STR_LEVEL_LIST_RAIL_SLOPE;
		bool loose = false;
		ForEachLooseEnd(rail, cell != nullptr, [&](DiagDirection, int) { loose = true; });
		return loose ? STR_LEVEL_LIST_RAIL_END : STR_LEVEL_LIST_RAIL;
	}
	if (const auto it = FindBuriedRoadTile(level, tile); it != _buried_roads.end() && it->second.bits != 0) {
		const BuriedRoad &road = it->second;
		const bool tram = road.roadtype != INVALID_ROADTYPE && RoadTypeIsTram(static_cast<RoadType>(road.roadtype));
		if (road.IsDepot()) return STR_LEVEL_LIST_ROAD_DEPOT;
		if (road.HasFacility()) return STR_LEVEL_LIST_ROAD_STOP;
		const auto *cell = FindElevatedRailCell(road.level, tile);
		if (road.uphill != DiagDirection::Invalid || (cell != nullptr && cell->kind == ExtraplanarInfraKind::BridgeHeadRamp)) return tram ? STR_LEVEL_LIST_TRAM_SLOPE : STR_LEVEL_LIST_ROAD_SLOPE;
		bool loose = false;
		ForEachLooseEnd(road, cell != nullptr, [&](DiagDirection, int) { loose = true; });
		return tram ? (loose ? STR_LEVEL_LIST_TRAM_END : STR_LEVEL_LIST_TRAM) : (loose ? STR_LEVEL_LIST_ROAD_END : STR_LEVEL_LIST_ROAD);
	}
	if (level == int(GetTileZ(tile))) return GetGroundContent(tile);
	if (level < int(GetTileZ(tile)) && IsTunnelInWay(tile, level)) return STR_LEVEL_LIST_TUNNEL;
	if (IsBridgeAbove(tile) && GetBridgeHeight(GetSouthernBridgeEnd(tile)) == level) return STR_LEVEL_LIST_BRIDGE;
	return STR_LEVEL_LIST_EMPTY;
}

/**
 * List what lies above each other on a tile, from top to bottom.
 * The ground, the selected level and everything built come first; the levels nearest to the selected one fill the rest.
 * @param tile The tile.
 * @param count Number of rows.
 */
std::vector<LevelListRow> GetLevelList(TileIndex tile, size_t count)
{
	const int ground = GetTileZ(tile);
	int top = std::max(ground, _rail_slice_level + (_elevated_rail_mode ? 1 : 0));
	if (IsBridgeAbove(tile)) top = std::max(top, GetBridgeHeight(GetSouthernBridgeEnd(tile)));
	if (IsElevatedRailAbove(tile)) top = std::max(top, GetHighestElevatedRailLevel(tile));

	std::vector<LevelListRow> rows;
	for (int level = top; level >= -16; --level) rows.push_back({level, GetLevelContent(tile, level)});

	/* Leave out the least useful rows. */
	auto rank = [&](const LevelListRow &row) {
		const bool keep = row.level == ground || row.level == _rail_slice_level;
		return std::pair{keep ? 0 : row.content != STR_LEVEL_LIST_EMPTY ? 1 : 2, std::abs(row.level - _rail_slice_level)};
	};
	while (rows.size() > count) rows.erase(std::ranges::max_element(rows, {}, rank));
	return rows;
}
