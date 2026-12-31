/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file script_layer.hpp Everything to build and query roads and railways above or below the surface. */

#ifndef SCRIPT_LAYER_HPP
#define SCRIPT_LAYER_HPP

#include "script_bridge.hpp"
#include "script_order.hpp"
#include "script_rail.hpp"
#include "script_road.hpp"
#include "script_vehicle.hpp"

/**
 * Class that handles roads and railways on elevated decks and below the ground.
 *
 * Every function works at a level: a height in the same unit as ScriptTile::GetMinHeight.
 * A level above the ground builds an elevated deck with its pillars, a level below it builds underground.
 * Road and rail types are those selected with ScriptRoad::SetCurrentRoadType and ScriptRail::SetCurrentRailType.
 *
 * At the level of flat ground BuildRoad and BuildRail build ordinary surface pieces, one tile at a time.
 *
 * Nothing else built here changes the surface tile, except for slopes that start on the ground, portals and dug tiles.
 * Functions of other classes that take a tile therefore do not see it.
 * @api ai
 */
class ScriptLayer : public ScriptObject {
public:
	/** Returned by GetVehicleLevel when there is no such vehicle. */
	static const SQInteger LEVEL_INVALID = -32768;

	/**
	 * Whether construction at this level is above the ground.
	 * @param tile The tile to check.
	 * @param level The level to check.
	 * @pre ScriptMap::IsValidTile(tile).
	 * @return True for the open air and for existing decks, false for a level at or below the ground.
	 */
	static bool IsElevated(TileIndex tile, SQInteger level);

	/**
	 * Whether there is a layered road or tram track of any owner. A slope between two layers counts at both of its levels, a slope or portal on the ground does not.
	 * @param tile The tile to check.
	 * @param level The level to check.
	 * @return True if and only if there is one.
	 */
	static bool HasRoad(TileIndex tile, SQInteger level);

	/**
	 * Whether there is a layered railway of any owner. A slope between two layers counts at both of its levels.
	 * @param tile The tile to check.
	 * @param level The level to check.
	 * @return True if and only if there is one.
	 */
	static bool HasRail(TileIndex tile, SQInteger level);

	/**
	 * Whether the tile was dug one level down between vertical walls, see DigTiles.
	 * @param tile The tile to check.
	 * @return True if and only if it is a dug tile.
	 */
	static bool IsDugTile(TileIndex tile);

	/**
	 * Get the station that has a platform or a stop on a layer.
	 * @param tile The tile to check.
	 * @param level The level to check.
	 * @return The station, or an invalid ID if there is none.
	 */
	static StationID GetStationID(TileIndex tile, SQInteger level);

	/**
	 * Whether there is a road or rail depot on a layer.
	 * @param tile The tile to check.
	 * @param level The level to check.
	 * @return True if and only if there is one.
	 */
	static bool IsDepot(TileIndex tile, SQInteger level);

	/**
	 * Get the level a vehicle is at.
	 * @param vehicle_id The vehicle.
	 * @pre ScriptVehicle::IsPrimaryVehicle(vehicle_id).
	 * @return The level, or LEVEL_INVALID.
	 */
	static SQInteger GetVehicleLevel(VehicleID vehicle_id);

	/**
	 * Get the tile that the front of a vehicle is over, under or on.
	 * ScriptVehicle::GetLocation gives the place where a train got onto a deck or underground instead.
	 * @param vehicle_id The vehicle.
	 * @pre ScriptVehicle::IsPrimaryVehicle(vehicle_id).
	 * @return The tile, or INVALID_TILE.
	 */
	static TileIndex GetVehicleTile(VehicleID vehicle_id);

	/**
	 * Build a road on a layer: a straight road from \a tile up to but excluding \a to, joined to \a from,
	 * or a curve on \a tile alone when \a to is not in line with it.
	 * @param from The tile before the first tile to build on.
	 * @param tile The first tile to build on.
	 * @param to The tile after the last tile to build on.
	 * @param level The level to build at.
	 * @pre from is next to tile, and to is next to tile or further away in the same direction.
	 * @return Whether the road has been/can be built.
	 */
	static bool BuildRoad(TileIndex from, TileIndex tile, TileIndex to, SQInteger level);

	/**
	 * Build a road slope of one level on one tile. It joins two decks, two underground levels,
	 * the ground and a deck, or flat ground and the level below it.
	 * @param tile The tile to build on.
	 * @param uphill The tile next to it towards which the slope rises.
	 * @param upper_level The level of the upper end.
	 * @pre uphill is next to tile.
	 * @return Whether the slope has been/can be built.
	 */
	static bool BuildRoadSlope(TileIndex tile, TileIndex uphill, SQInteger upper_level);

	/**
	 * Build a stop on a layer, together with the road it needs.
	 * @param tile The tile to build on.
	 * @param front The tile next to it in front of the stop.
	 * @param level The level to build at.
	 * @param road_veh_type Whether to build a bus or a lorry stop.
	 * @param drive_through Whether vehicles can pass through it. Tram stops always are.
	 * @param station_id The station to join, ScriptStation::STATION_NEW or ScriptStation::STATION_JOIN_ADJACENT.
	 * @pre front is next to tile.
	 * @return Whether the stop has been/can be built.
	 */
	static bool BuildRoadStation(TileIndex tile, TileIndex front, SQInteger level, ScriptRoad::RoadVehicleType road_veh_type, bool drive_through, StationID station_id);

	/**
	 * Build a road depot on a layer. The road in front of it has to be joined separately with BuildRoad.
	 * @param tile The tile to build on.
	 * @param front The tile next to it that the depot faces.
	 * @param level The level to build at.
	 * @pre front is next to tile.
	 * @return Whether the depot has been/can be built.
	 */
	static bool BuildRoadDepot(TileIndex tile, TileIndex front, SQInteger level);

	/**
	 * Build a road bridge without a road at its ends, so that an elevated road one level above
	 * the ground can run onto it without a slope. ScriptBridge::BuildBridge adds a road on the ground.
	 * @param bridge_type The type of bridge.
	 * @param start The first end.
	 * @param end The other end.
	 * @pre start and end are different and in one line.
	 * @return Whether the bridge has been/can be built.
	 */
	static bool BuildRoadBridge(BridgeType bridge_type, TileIndex start, TileIndex end);

	/**
	 * Build rail on a layer. The parameters are those of ScriptRail::BuildRail.
	 * @param from The tile before the first tile to build on.
	 * @param tile The first tile to build on.
	 * @param to The tile after the last tile to build on.
	 * @param level The level to build at.
	 * @return Whether the rail has been/can be built.
	 */
	static bool BuildRail(TileIndex from, TileIndex tile, TileIndex to, SQInteger level);

	/**
	 * Build a railway slope of one level on one tile, see BuildRoadSlope.
	 * @param tile The tile to build on.
	 * @param uphill The tile next to it towards which the slope rises.
	 * @param upper_level The level of the upper end.
	 * @pre uphill is next to tile.
	 * @return Whether the slope has been/can be built.
	 */
	static bool BuildRailSlope(TileIndex tile, TileIndex uphill, SQInteger upper_level);

	/**
	 * Build platforms on a layer, together with their rails.
	 * @param tile The northern corner of the platforms.
	 * @param direction ScriptRail::RAILTRACK_NE_SW or ScriptRail::RAILTRACK_NW_SE.
	 * @param num_platforms The number of platforms.
	 * @param platform_length The length of each platform.
	 * @param level The level to build at.
	 * @param station_id The station to join, ScriptStation::STATION_NEW or ScriptStation::STATION_JOIN_ADJACENT.
	 * @return Whether the platforms have been/can be built.
	 */
	static bool BuildRailStation(TileIndex tile, ScriptRail::RailTrack direction, SQInteger num_platforms, SQInteger platform_length, SQInteger level, StationID station_id);

	/**
	 * Build a rail depot on a layer.
	 * @param tile The tile to build on.
	 * @param front The tile next to it that the depot faces.
	 * @param level The level to build at.
	 * @pre front is next to tile.
	 * @return Whether the depot has been/can be built.
	 */
	static bool BuildRailDepot(TileIndex tile, TileIndex front, SQInteger level);

	/**
	 * Build a path signal on straight layered rail. It is for trains that go from  tile to  ahead.
	 * @param tile The tile to build on.
	 * @param ahead The next tile, which the rail continues to in the same direction.
	 * @param level The level to build at.
	 * @param one_way Whether to stop trains from passing it the other way.
	 * @pre ahead is next to tile.
	 * @return Whether the signal has been/can be built.
	 */
	static bool BuildSignal(TileIndex tile, TileIndex ahead, SQInteger level, bool one_way);

	/**
	 * Open an entrance to the underground in a natural slope. The road or rail below starts at the foot of the slope.
	 * @param vehicle_type ScriptVehicle::VT_ROAD or ScriptVehicle::VT_RAIL.
	 * @param tile The inclined tile to build on.
	 * @return Whether the entrance has been/can be built.
	 */
	static bool BuildPortal(ScriptVehicle::VehicleType vehicle_type, TileIndex tile);

	/**
	 * Dig flat land one level down between vertical walls. The land around it keeps its shape.
	 * Roads and rails that already run one level down come into the open.
	 * @param start One corner of the area.
	 * @param end The opposite corner.
	 * @return Whether at least one tile has been/can be dug.
	 */
	static bool DigTiles(TileIndex start, TileIndex end);

	/**
	 * Remove everything you own on a layer. The surface and other layers stay.
	 * @param start One corner of the area.
	 * @param end The opposite corner.
	 * @param level The level to clear.
	 * @return Whether anything has been/can be removed.
	 */
	static bool Demolish(TileIndex start, TileIndex end, SQInteger level);

	/**
	 * Build a vehicle in a depot on a layer.
	 * @param depot The tile of the depot.
	 * @param level The level of the depot.
	 * @param engine_id The engine to build.
	 * @param cargo_type The cargo to refit to, or an invalid cargo type to keep the default.
	 * @pre IsDepot(depot, level) and ScriptEngine::IsBuildable(engine_id).
	 * @return The vehicle, or an invalid ID.
	 */
	static VehicleID BuildVehicle(TileIndex depot, SQInteger level, EngineID engine_id, CargoType cargo_type);

	/**
	 * Add an order to go to a station, which may be on any level.
	 * @param vehicle_id The vehicle.
	 * @param station_id The station.
	 * @param order_flags The flags that apply to stations.
	 * @pre ScriptVehicle::IsPrimaryVehicle(vehicle_id) and ScriptStation::IsValidStation(station_id).
	 * @return Whether the order has been/can be added.
	 */
	static bool AppendStationOrder(VehicleID vehicle_id, StationID station_id, ScriptOrder::ScriptOrderFlags order_flags);

	/**
	 * Add an order to be serviced in a depot on a layer.
	 * @param vehicle_id The vehicle.
	 * @param depot The tile of the depot.
	 * @param level The level of the depot.
	 * @pre ScriptVehicle::IsPrimaryVehicle(vehicle_id) and IsDepot(depot, level).
	 * @return Whether the order has been/can be added.
	 */
	static bool AppendDepotOrder(VehicleID vehicle_id, TileIndex depot, SQInteger level);
};

#endif /* SCRIPT_LAYER_HPP */
