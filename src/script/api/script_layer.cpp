/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file script_layer.cpp Implementation of ScriptLayer. */

#include "../../stdafx.h"
#include "script_layer.hpp"
#include "script_cargo.hpp"
#include "script_engine.hpp"
#include "script_error.hpp"
#include "script_gamesettings.hpp"
#include "script_rail.hpp"
#include "script_station.hpp"
#include "../script_instance.hpp"
#include "../../buried_rail_depot.h"
#include "../../depot_base.h"
#include "../../elevated_rail.h"
#include "../../engine_base.h"
#include "../../landscape.h"
#include "../../network/network_type.h"
#include "../../newgrf_roadstop.h"
#include "../../newgrf_station.h"
#include "../../order_cmd.h"
#include "../../rail_cmd.h"
#include "../../road_cmd.h"
#include "../../settings_type.h"
#include "../../station_base.h"
#include "../../station_cmd.h"
#include "../../track_func.h"
#include "../../tunnelbridge_cmd.h"
#include "../../underground_rail.h"
#include "../../underground_road.h"
#include "../../underground_road_cmd.h"
#include "../../vehicle_base.h"
#include "../../vehicle_cmd.h"

#include "../../safeguards.h"

/** Whether the commands can take this level at all. They check the exact limits themselves. */
static bool IsValidLevel(SQInteger level)
{
	return level >= -16 && level <= MAX_TILE_HEIGHT;
}

static bool AreNeighbours(TileIndex a, TileIndex b)
{
	return ::IsValidTile(a) && ::IsValidTile(b) && ::DistanceManhattan(a, b) == 1;
}

static bool IsInLine(TileIndex a, TileIndex b)
{
	return ::TileX(a) == ::TileX(b) || ::TileY(a) == ::TileY(b);
}

/** Whether this is the level of flat ground. */
static bool IsSurfaceLevel(TileIndex tile, SQInteger level)
{
	return ::GetTileSlope(tile) == SLOPE_FLAT && ::GetTileZ(tile) == level;
}

/** Find layered rail of a tile. Slopes are stored at one of their levels, ground slopes at the upper one. */
static const BuriedTrack *FindRail(TileIndex tile, SQInteger level)
{
	if (const auto it = ::FindBuriedTile(level, tile); it != _buried_tracks.end() && it->second.bits != 0) return &it->second;
	return nullptr;
}

static const BuriedRoad *FindRoad(TileIndex tile, SQInteger level)
{
	const auto it = ::FindBuriedRoadTile(level, tile);
	return it != _buried_roads.end() ? &it->second : nullptr;
}

static const Depot *FindDepot(TileIndex tile, SQInteger level)
{
	if (!::IsValidTile(tile) || !IsValidLevel(level)) return nullptr;
	const Depot *depot = ::FindBuriedRoadDepot(tile, level);
	return depot != nullptr ? depot : ::FindBuriedRailDepot(tile, level);
}

/* static */ bool ScriptLayer::IsElevated(TileIndex tile, SQInteger level)
{
	return ::IsValidTile(tile) && IsValidLevel(level) && ::IsElevatedLevel(level, tile);
}

/* static */ bool ScriptLayer::HasRoad(TileIndex tile, SQInteger level)
{
	return ::IsValidTile(tile) && IsValidLevel(level) && FindRoad(tile, level) != nullptr;
}

/* static */ bool ScriptLayer::HasRail(TileIndex tile, SQInteger level)
{
	return ::IsValidTile(tile) && IsValidLevel(level) && FindRail(tile, level) != nullptr;
}

/* static */ bool ScriptLayer::IsDugTile(TileIndex tile)
{
	return ::IsValidTile(tile) && ::IsOpenCut(tile);
}

/* static */ StationID ScriptLayer::GetStationID(TileIndex tile, SQInteger level)
{
	if (!::IsValidTile(tile) || !IsValidLevel(level)) return StationID::Invalid();
	uint16_t facility = UINT16_MAX;
	if (const BuriedTrack *rail = FindRail(tile, level); rail != nullptr) facility = rail->facility;
	if (const BuriedRoad *road = FindRoad(tile, level); road != nullptr && facility == UINT16_MAX) facility = road->facility;
	const StationID station{facility};
	return ::Station::IsValidID(station) ? station : StationID::Invalid();
}

/* static */ bool ScriptLayer::IsDepot(TileIndex tile, SQInteger level)
{
	return FindDepot(tile, level) != nullptr;
}

/* static */ SQInteger ScriptLayer::GetVehicleLevel(VehicleID vehicle_id)
{
	if (!ScriptVehicle::IsPrimaryVehicle(vehicle_id)) return LEVEL_INVALID;
	return ::GetUndergroundDisplayLevel(::Vehicle::Get(vehicle_id)->GetMovingFront()->z_pos);
}

/* static */ TileIndex ScriptLayer::GetVehicleTile(VehicleID vehicle_id)
{
	if (!ScriptVehicle::IsPrimaryVehicle(vehicle_id)) return INVALID_TILE;
	const ::Vehicle *v = ::Vehicle::Get(vehicle_id)->GetMovingFront();
	return ::TileVirtXYClampedToMap(v->x_pos, v->y_pos);
}

/* static */ bool ScriptLayer::BuildRoad(TileIndex from, TileIndex tile, TileIndex to, SQInteger level)
{
	EnforceCompanyModeValid(false);
	EnforcePrecondition(false, IsValidLevel(level));
	EnforcePrecondition(false, AreNeighbours(from, tile) && ::IsValidTile(to) && to != tile && to != from);
	EnforcePrecondition(false, ScriptRoad::IsRoadTypeAvailable(ScriptRoad::GetCurrentRoadType()));

	const DiagDirection back = ::DiagdirBetweenTiles(tile, from);
	const DiagDirection ahead = ::DiagdirBetweenTiles(tile, to);
	EnforcePrecondition(false, ahead != DiagDirection::Invalid && ahead != back);
	const bool straight = ahead == ::ReverseDiagDir(back);
	EnforcePrecondition(false, straight || ::DistanceManhattan(tile, to) == 1);

	const RoadBits bits = ::DiagDirToRoadBits(back) | ::DiagDirToRoadBits(ahead);
	if (IsSurfaceLevel(tile, level)) {
		EnforcePrecondition(false, AreNeighbours(tile, to));
		return ScriptObject::Command<Commands::BuildRoad>::Do(tile, bits, static_cast<::RoadType>(ScriptRoad::GetCurrentRoadType()), {}, TownID::Invalid(), BuildRoadFlags::NoCustomBridgeHeads);
	}
	const TileIndex end = to - ::TileOffsByDiagDir(ahead);
	return ScriptObject::Command<Commands::BuriedRoad>::Do(end, tile, ScriptRoad::GetCurrentRoadType(), bits.base(), level, false, DisallowedRoadDirections{});
}

/* static */ bool ScriptLayer::BuildRoadSlope(TileIndex tile, TileIndex uphill, SQInteger upper_level)
{
	EnforceCompanyModeValid(false);
	EnforcePrecondition(false, IsValidLevel(upper_level));
	EnforcePrecondition(false, AreNeighbours(tile, uphill));
	EnforcePrecondition(false, ScriptRoad::IsRoadTypeAvailable(ScriptRoad::GetCurrentRoadType()));

	return ScriptObject::Command<Commands::ElevatedRoadRamp>::Do(tile, static_cast<::RoadType>(ScriptRoad::GetCurrentRoadType()), upper_level, ::DiagdirBetweenTiles(tile, uphill));
}

/* static */ bool ScriptLayer::BuildRoadStation(TileIndex tile, TileIndex front, SQInteger level, ScriptRoad::RoadVehicleType road_veh_type, bool drive_through, StationID station_id)
{
	EnforceCompanyModeValid(false);
	EnforcePrecondition(false, IsValidLevel(level));
	EnforcePrecondition(false, AreNeighbours(tile, front));
	EnforcePrecondition(false, station_id == ScriptStation::STATION_NEW || station_id == ScriptStation::STATION_JOIN_ADJACENT || ScriptStation::IsValidStation(station_id));
	EnforcePrecondition(false, road_veh_type == ScriptRoad::ROADVEHTYPE_BUS || road_veh_type == ScriptRoad::ROADVEHTYPE_TRUCK);
	EnforcePrecondition(false, ScriptRoad::IsRoadTypeAvailable(ScriptRoad::GetCurrentRoadType()));

	/* The command joins a neighbouring station when no station is named. */
	const StationID join = station_id == ScriptStation::STATION_JOIN_ADJACENT ? StationID::Invalid() : station_id;
	const RoadStopType stop_type = road_veh_type == ScriptRoad::ROADVEHTYPE_TRUCK ? RoadStopType::Truck : RoadStopType::Bus;
	return ScriptObject::Command<Commands::BuriedRoadStation>::Do(tile, tile, level, drive_through ? 1 : 2, ScriptRoad::GetCurrentRoadType(),
			to_underlying(stop_type), to_underlying(::DiagdirBetweenTiles(tile, front)), false, ROADSTOP_CLASS_DFLT, 0, join);
}

/* static */ bool ScriptLayer::BuildRoadDepot(TileIndex tile, TileIndex front, SQInteger level)
{
	EnforceCompanyModeValid(false);
	EnforcePrecondition(false, IsValidLevel(level));
	EnforcePrecondition(false, AreNeighbours(tile, front));
	EnforcePrecondition(false, ScriptRoad::IsRoadTypeAvailable(ScriptRoad::GetCurrentRoadType()));

	return ScriptObject::Command<Commands::BuildBuriedRoadDepot>::Do(tile, level, static_cast<::RoadType>(ScriptRoad::GetCurrentRoadType()), ::DiagdirBetweenTiles(tile, front));
}

/* static */ bool ScriptLayer::BuildRoadBridge(BridgeType bridge_type, TileIndex start, TileIndex end)
{
	EnforceCompanyModeValid(false);
	EnforcePrecondition(false, ::IsValidTile(start) && ::IsValidTile(end) && start != end && IsInLine(start, end));
	EnforcePrecondition(false, ScriptBridge::IsValidBridge(bridge_type));
	EnforcePrecondition(false, ScriptRoad::IsRoadTypeAvailable(ScriptRoad::GetCurrentRoadType()));

	return ScriptObject::Command<Commands::BuildBridge>::Do(end, start, TransportType::Road, bridge_type, ScriptRoad::GetCurrentRoadType(), BuildBridgeFlags::ScriptCommand);
}

/* static */ bool ScriptLayer::BuildRail(TileIndex from, TileIndex tile, TileIndex to, SQInteger level)
{
	EnforceCompanyModeValid(false);
	EnforcePrecondition(false, IsValidLevel(level));
	EnforcePrecondition(false, AreNeighbours(from, tile) && ::IsValidTile(to) && to != tile && to != from);
	EnforcePrecondition(false, ScriptRail::IsRailTypeAvailable(ScriptRail::GetCurrentRailType()));

	const DiagDirection back = ::DiagdirBetweenTiles(tile, from);
	const DiagDirection ahead = ::DiagdirBetweenTiles(tile, to);
	EnforcePrecondition(false, ahead != DiagDirection::Invalid && ahead != back);
	const bool straight = ahead == ::ReverseDiagDir(back);
	EnforcePrecondition(false, straight || ::DistanceManhattan(tile, to) == 1);

	/* A curve enters at one side and leaves at the next one. */
	const Track track = straight ? ::DiagDirToDiagTrack(ahead) : ::TrackBitsToTrack(::DiagdirReachesTracks(::ReverseDiagDir(back)) & ::DiagdirReachesTracks(::ReverseDiagDir(ahead)));
	if (IsSurfaceLevel(tile, level)) {
		EnforcePrecondition(false, AreNeighbours(tile, to));
		return ScriptObject::Command<Commands::BuildRail>::Do(tile, static_cast<::RailType>(ScriptRail::GetCurrentRailType()), track, BuildRailTrackFlags::NoCustomBridgeHeads | BuildRailTrackFlags::NoDualRailType);
	}
	const TileIndex end = to - ::TileOffsByDiagDir(ahead);
	return ScriptObject::Command<Commands::BuriedTrack>::Do(end, tile, ScriptRail::GetCurrentRailType(), to_underlying(track), level, false);
}

/* static */ bool ScriptLayer::BuildRailSlope(TileIndex tile, TileIndex uphill, SQInteger upper_level)
{
	EnforceCompanyModeValid(false);
	EnforcePrecondition(false, IsValidLevel(upper_level));
	EnforcePrecondition(false, AreNeighbours(tile, uphill));
	EnforcePrecondition(false, ScriptRail::IsRailTypeAvailable(ScriptRail::GetCurrentRailType()));

	return ScriptObject::Command<Commands::ElevatedRamp>::Do(tile, ScriptRail::GetCurrentRailType(), upper_level, ::DiagdirBetweenTiles(tile, uphill));
}

/* static */ bool ScriptLayer::BuildRailStation(TileIndex tile, ScriptRail::RailTrack direction, SQInteger num_platforms, SQInteger platform_length, SQInteger level, StationID station_id)
{
	EnforceCompanyModeValid(false);
	EnforcePrecondition(false, ::IsValidTile(tile) && IsValidLevel(level));
	EnforcePrecondition(false, num_platforms > 0 && num_platforms <= 0xFF);
	EnforcePrecondition(false, platform_length > 0 && platform_length <= 0xFF);
	EnforcePrecondition(false, direction == ScriptRail::RAILTRACK_NE_SW || direction == ScriptRail::RAILTRACK_NW_SE);
	EnforcePrecondition(false, station_id == ScriptStation::STATION_NEW || station_id == ScriptStation::STATION_JOIN_ADJACENT || ScriptStation::IsValidStation(station_id));
	EnforcePrecondition(false, ScriptRail::IsRailTypeAvailable(ScriptRail::GetCurrentRailType()));

	const Axis axis = direction == ScriptRail::RAILTRACK_NE_SW ? Axis::X : Axis::Y;
	const TileIndex end = ::TileAddWrap(tile, (axis == Axis::X ? platform_length : num_platforms) - 1, (axis == Axis::X ? num_platforms : platform_length) - 1);
	EnforcePrecondition(false, ::IsValidTile(end));

	const StationID join = station_id == ScriptStation::STATION_JOIN_ADJACENT ? StationID::Invalid() : station_id;
	return ScriptObject::Command<Commands::BuriedFacility>::Do(tile, end, level, axis, STAT_CLASS_DFLT, 0, static_cast<::RailType>(ScriptRail::GetCurrentRailType()), join, false, INVALID_TRACK);
}

/* static */ bool ScriptLayer::BuildRailDepot(TileIndex tile, TileIndex front, SQInteger level)
{
	EnforceCompanyModeValid(false);
	EnforcePrecondition(false, IsValidLevel(level));
	EnforcePrecondition(false, AreNeighbours(tile, front));
	EnforcePrecondition(false, ScriptRail::IsRailTypeAvailable(ScriptRail::GetCurrentRailType()));

	return ScriptObject::Command<Commands::BuildBuriedRailDepot>::Do(tile, level, static_cast<::RailType>(ScriptRail::GetCurrentRailType()), ::DiagdirBetweenTiles(tile, front));
}

/* static */ bool ScriptLayer::BuildSignal(TileIndex tile, TileIndex ahead, SQInteger level, bool one_way)
{
	EnforceCompanyModeValid(false);
	EnforcePrecondition(false, IsValidLevel(level));
	EnforcePrecondition(false, AreNeighbours(tile, ahead));

	/* A signal on a single tile takes a fixed direction. Dragging sets it, and the spacing keeps the second tile free. */
	const Track track = ::DiagDirToDiagTrack(::DiagdirBetweenTiles(tile, ahead));
	return ScriptObject::Command<Commands::BuriedSignal>::Do(ahead, tile, level, to_underlying(track), to_underlying(one_way ? SignalType::PathOneWay : SignalType::Path),
			to_underlying(SignalVariant::Electric), 8, false, 0, false, SignalDragFlags{});
}

/* static */ bool ScriptLayer::BuildPortal(ScriptVehicle::VehicleType vehicle_type, TileIndex tile)
{
	EnforceCompanyModeValid(false);
	EnforcePrecondition(false, ::IsValidTile(tile));
	EnforcePrecondition(false, vehicle_type == ScriptVehicle::VT_ROAD || vehicle_type == ScriptVehicle::VT_RAIL);

	/* INT16_MIN stands for an entrance from the surface. */
	if (vehicle_type == ScriptVehicle::VT_RAIL) {
		EnforcePrecondition(false, ScriptRail::IsRailTypeAvailable(ScriptRail::GetCurrentRailType()));
		return ScriptObject::Command<Commands::UndergroundPortal>::Do(tile, ScriptRail::GetCurrentRailType(), INT16_MIN);
	}
	EnforcePrecondition(false, ScriptRoad::IsRoadTypeAvailable(ScriptRoad::GetCurrentRoadType()));
	return ScriptObject::Command<Commands::RoadUndergroundPortal>::Do(tile, ScriptRoad::GetCurrentRoadType(), INT16_MIN);
}

/* static */ bool ScriptLayer::DigTiles(TileIndex start, TileIndex end)
{
	EnforceCompanyModeValid(false);
	EnforcePrecondition(false, ::IsValidTile(start) && ::IsValidTile(end));

	return ScriptObject::Command<Commands::OpenCut>::Do(end, start);
}

/* static */ bool ScriptLayer::Demolish(TileIndex start, TileIndex end, SQInteger level)
{
	EnforceCompanyModeValid(false);
	EnforcePrecondition(false, ::IsValidTile(start) && ::IsValidTile(end) && IsValidLevel(level));

	return ScriptObject::Command<Commands::ClearBuriedArea>::Do(end, start, level, false);
}

/* static */ VehicleID ScriptLayer::BuildVehicle(TileIndex depot, SQInteger level, EngineID engine_id, CargoType cargo_type)
{
	EnforceCompanyModeValid(VehicleID::Invalid());
	const Depot *d = FindDepot(depot, level);
	EnforcePrecondition(VehicleID::Invalid(), d != nullptr);
	EnforcePrecondition(VehicleID::Invalid(), ScriptEngine::IsBuildable(engine_id));
	EnforcePrecondition(VehicleID::Invalid(), cargo_type == INVALID_CARGO || ScriptCargo::IsValidCargo(cargo_type));

	const ::VehicleType type = ::Engine::Get(engine_id)->type;
	EnforcePrecondition(VehicleID::Invalid(), type == ::VehicleType::Train || type == ::VehicleType::Road);
	EnforcePreconditionCustomError(VehicleID::Invalid(), !ScriptGameSettings::IsDisabledVehicleType(static_cast<ScriptVehicle::VehicleType>(type)), ScriptVehicle::ERR_VEHICLE_BUILD_DISABLED);

	const bool ok = type == ::VehicleType::Train ?
			ScriptObject::Command<Commands::BuildBuriedRailVehicle>::Do(&ScriptInstance::DoCommandReturnVehicleID, depot, level, d->index, engine_id, true, cargo_type, ClientID::Invalid) :
			ScriptObject::Command<Commands::BuildBuriedRoadVehicle>::Do(&ScriptInstance::DoCommandReturnVehicleID, depot, level, d->index, engine_id, true, cargo_type, ClientID::Invalid);
	if (!ok) return VehicleID::Invalid();

	/* In case of test-mode, we return VehicleID 0 */
	return VehicleID::Begin();
}

/* static */ bool ScriptLayer::AppendStationOrder(VehicleID vehicle_id, StationID station_id, ScriptOrder::ScriptOrderFlags order_flags)
{
	EnforceCompanyModeValid(false);
	EnforcePrecondition(false, ScriptVehicle::IsPrimaryVehicle(vehicle_id));
	EnforcePrecondition(false, ScriptStation::IsValidStation(station_id));
	EnforcePrecondition(false, (order_flags & ~(ScriptOrder::OF_NON_STOP_FLAGS | ScriptOrder::OF_UNLOAD_FLAGS | ScriptOrder::OF_LOAD_FLAGS)) == 0);

	const ::Vehicle *v = ::Vehicle::Get(vehicle_id);
	Order order;
	order.MakeGoToStation(station_id);
	order.SetLoadType(static_cast<OrderLoadType>(GB(order_flags, 5, 3)));
	order.SetUnloadType(static_cast<OrderUnloadType>(GB(order_flags, 2, 3)));
	order.SetStopLocation(OrderStopLocation::FarEnd);
	order.SetNonStopType(static_cast<OrderNonStopFlags>(GB(order_flags, 0, 2) | ((_settings_game.order.nonstop_only && v->IsGroundVehicle()) ? ScriptOrder::OF_NON_STOP_INTERMEDIATE : 0)));
	return ScriptObject::DoCommand<Commands::InsertOrder>({}, InsertOrderCmdData(vehicle_id, v->GetNumOrders(), order));
}

/* static */ bool ScriptLayer::AppendDepotOrder(VehicleID vehicle_id, TileIndex depot, SQInteger level)
{
	EnforceCompanyModeValid(false);
	EnforcePrecondition(false, ScriptVehicle::IsPrimaryVehicle(vehicle_id));
	const Depot *d = FindDepot(depot, level);
	EnforcePrecondition(false, d != nullptr);

	Order order;
	order.MakeGoToDepot(d->index, OrderDepotTypeFlag::PartOfOrders, ONSF_NO_STOP_AT_INTERMEDIATE_STATIONS, ODATF_SERVICE_ONLY);
	return ScriptObject::DoCommand<Commands::InsertOrder>({}, InsertOrderCmdData(vehicle_id, ::Vehicle::Get(vehicle_id)->GetNumOrders(), order));
}
