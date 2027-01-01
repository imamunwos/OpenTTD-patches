/* SPDX-License-Identifier: GPL-2.0-or-later */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "../blueprint_cmd.h"
#include "../bridge.h"
#include "../command_func.h"
#include "../company_base.h"
#include "../company_func.h"
#include "../core/backup_type.hpp"
#include "../core/pool_func.hpp"
#include "../depot_base.h"
#include "../economy_func.h"
#include "../elevated_rail.h"
#include "../engine_base.h"
#include "../landscape_cmd.h"
#include "../extraplanar_infra.h"
#include "../extraplanar_rail.h"
#include "../extraplanar_reservation.h"
#include "../map_func.h"
#include "../network/network.h"
#include "../newgrf_object.h"
#include "../newgrf_roadstop.h"
#include "../newgrf_station.h"
#include "../order_base.h"
#include "../order_func.h"
#include "../pbs.h"
#include "../rail.h"
#include "../rail_cmd.h"
#include "../rail_map.h"
#include "../road.h"
#include "../road_cmd.h"
#include "../scope.h"
#include "../settings_type.h"
#include "../signal_func.h"
#include "../station_base.h"
#include "../station_cmd.h"
#include "../station_kdtree.h"
#include "../station_map.h"
#include "../table/strings.h"
#include "../tile_map.h"
#include "../town.h"
#include "../town_kdtree.h"
#include "../train.h"
#include "../tunnelbridge_cmd.h"
#include "../terraform_cmd.h"
#include "../underground_rail.h"
#include "../underground_road.h"
#include "../vehicle_func.h"

#include <set>

#include "../safeguards.h"

extern VehicleRailFlags GetMissingTrainConsistFlags(const Train *part);
extern void UpdateVehicleTileHash(Vehicle *v, bool remove);

static void SetFlatMapHeight(uint height)
{
	for (TileIndex t(0); t < Map::Size(); ++t) {
		SetTileHeight(t, height);
	}
}

TEST_CASE("ExtraplanarInfra - 3D voxel query classifies underground, surface, empty air, and bridge", "[extraplanar-infra]")
{
	AllocateMap(64, 64);
	auto cleanup = scope_guard([] {
		ClearExtraplanarInfra();
		_buried_tracks.clear();
		_unfinished_portals.clear();
		DeallocateMap();
	});

	SetFlatMapHeight(3);
	const TileIndex mid = TileXY(12, 10);

	/* Strictly below terrain (level 1 < z=3) without rail: UndergroundSolid, auto-excavatable. */
	const auto solid = QueryExtraplanarVoxel(1, mid);
	CHECK(solid.domain == ExtraplanarVoxelDomain::UndergroundSolid);
	CHECK(solid.infra_kind == ExtraplanarInfraKind::UndergroundCavity);
	CHECK(solid.can_build_rail);
	CHECK(solid.restricted_track_dir == DiagDirection::Invalid);
	CHECK(CanExtraplanarVoxelAcceptTrack(solid, TRACK_X));
	CHECK(CanExtraplanarVoxelAcceptTrack(solid, TRACK_UPPER));

	/* Add buried rail at level 1 -> domain becomes UndergroundTunnel. */
	_buried_tracks[{1, mid}] = ExtraplanarRailPiece{mid, 1, 0x5241494CU, TRACK_BIT_X, 0};
	const auto tunnel = QueryExtraplanarVoxel(1, mid);
	CHECK(tunnel.domain == ExtraplanarVoxelDomain::UndergroundTunnel);
	CHECK(tunnel.infra_kind == ExtraplanarInfraKind::UndergroundCavity);
	CHECK(tunnel.rail != nullptr);
	CHECK(tunnel.can_build_rail);

	/* On terrain surface (level 3 == z=3) without portal/bridgehead -> Surface, not extraplanar rail. */
	const auto ground = QueryExtraplanarVoxel(3, mid);
	CHECK(ground.domain == ExtraplanarVoxelDomain::Surface);
	CHECK(ground.infra_kind == ExtraplanarInfraKind::None);
	CHECK_FALSE(ground.can_build_rail);
	CHECK_FALSE(CanExtraplanarVoxelAcceptTrack(ground, TRACK_X));

	/* Strictly above terrain (level 5 > z=3) without bridge -> AerialEmpty, rail forbidden. */
	const auto air = QueryExtraplanarVoxel(5, mid);
	CHECK(air.domain == ExtraplanarVoxelDomain::AerialEmpty);
	CHECK(air.infra_kind == ExtraplanarInfraKind::None);
	CHECK_FALSE(air.can_build_rail);
	CHECK_FALSE(CanExtraplanarVoxelAcceptTrack(air, TRACK_X));

	/* Add an elevated bridge span at level 5 spanning x=10..15, y=10 (north flat, south ramp). */
	ExtraplanarBridgeSpan span{};
	span.north_end = TileXY(10, 10);
	span.south_end = TileXY(15, 10);
	span.deck_level = 5;
	span.axis = Axis::X;
	span.bridge_type = 0;
	span.owner = Owner{0};
	span.north_flat = true;
	span.south_flat = false;
	const uint32_t span_id = AddExtraplanarBridgeSpan(span);
	REQUIRE(span_id != 0);

	/* Middle deck cell allows all 6 track directions and reports bridge speed limit. */
	const auto deck = QueryExtraplanarVoxel(5, mid);
	CHECK(deck.domain == ExtraplanarVoxelDomain::AerialBridge);
	CHECK(deck.infra_kind == ExtraplanarInfraKind::BridgeDeck);
	REQUIRE(deck.infra != nullptr);
	CHECK(deck.infra->span_id == span_id);
	CHECK(deck.can_build_rail);
	CHECK(deck.restricted_track_dir == DiagDirection::Invalid);
	CHECK(deck.max_speed == GetBridgeSpec(0)->speed);
	CHECK(CanExtraplanarVoxelAcceptTrack(deck, TRACK_X));
	CHECK(CanExtraplanarVoxelAcceptTrack(deck, TRACK_Y));
	CHECK(CanExtraplanarVoxelAcceptTrack(deck, TRACK_UPPER));
	CHECK(CanExtraplanarVoxelAcceptTrack(deck, TRACK_LOWER));
	CHECK(CanExtraplanarVoxelAcceptTrack(deck, TRACK_LEFT));
	CHECK(CanExtraplanarVoxelAcceptTrack(deck, TRACK_RIGHT));
	CHECK_FALSE(ShouldExtraplanarHideVehicle(mid, 5));

	/* Flat north bridgehead: unrestricted portal, hides_vehicle == false, is_ramp == false. */
	const auto north_q = QueryExtraplanarVoxel(5, span.north_end);
	CHECK(north_q.domain == ExtraplanarVoxelDomain::AerialBridge);
	CHECK(north_q.infra_kind == ExtraplanarInfraKind::BridgeHeadFlat);
	CHECK(north_q.can_build_rail);
	CHECK(north_q.restricted_track_dir == DiagDirection::Invalid);
	REQUIRE(north_q.portal.has_value());
	CHECK(north_q.portal->kind == ExtraplanarPortalKind::BridgeHeadFlat);
	CHECK(north_q.portal->inward_dir == DiagDirection::SW);
	CHECK(north_q.portal->outward_dir == DiagDirection::NE);
	CHECK(north_q.portal->level == 5);
	CHECK(north_q.portal->surface_level == 5);
	CHECK_FALSE(north_q.portal->hides_vehicle);
	CHECK_FALSE(north_q.portal->is_ramp);
	CHECK(CanExtraplanarVoxelAcceptTrack(north_q, TRACK_X));
	CHECK(CanExtraplanarVoxelAcceptTrack(north_q, TRACK_UPPER));
	CHECK(FindExtraplanarPortalApproach(TileXY(9, 10), TRACKDIR_X_SW) == span.north_end);

	/* Sloped south bridgehead: restricted to normal inward track (TRACK_X), is_ramp == true. */
	const auto south_q = QueryExtraplanarVoxel(5, span.south_end);
	CHECK(south_q.domain == ExtraplanarVoxelDomain::AerialBridge);
	CHECK(south_q.infra_kind == ExtraplanarInfraKind::BridgeHeadRamp);
	CHECK(south_q.can_build_rail);
	CHECK(south_q.restricted_track_dir == DiagDirection::NE);
	REQUIRE(south_q.portal.has_value());
	CHECK(south_q.portal->kind == ExtraplanarPortalKind::BridgeHeadRamp);
	CHECK(south_q.portal->inward_dir == DiagDirection::NE);
	CHECK(south_q.portal->outward_dir == DiagDirection::SW);
	CHECK(south_q.portal->level == 5);
	CHECK(south_q.portal->surface_level == 4);
	CHECK_FALSE(south_q.portal->hides_vehicle);
	CHECK(south_q.portal->is_ramp);
	CHECK(CanExtraplanarVoxelAcceptTrack(south_q, TRACK_X));
	CHECK_FALSE(CanExtraplanarVoxelAcceptTrack(south_q, TRACK_Y));
	CHECK_FALSE(CanExtraplanarVoxelAcceptTrack(south_q, TRACK_UPPER));
	CHECK_FALSE(CanExtraplanarVoxelAcceptTrack(south_q, TRACK_LOWER));

	/* Ramp portal step checks entry/exit elevation transition cleanly. */
	const auto ramp_in = GetExtraplanarPortalStep(span.south_end);
	REQUIRE(ramp_in.has_value());
	CHECK(ramp_in->entry_level == 4);
	CHECK(ramp_in->exit_level == 5);
	CHECK(IsExtraplanarPortal(*ramp_in));
	CHECK_FALSE(IsExtraplanarPortalExit(*ramp_in));

	const ExtraplanarRouteStep ramp_out{span.south_end, TRACKDIR_X_SW, 5, 4};
	CHECK(IsExtraplanarPortal(ramp_out));
	CHECK(IsExtraplanarPortalExit(ramp_out));

	/* Removing the span restores AerialEmpty and removes bridgeheads cleanly. */
	REQUIRE(RemoveExtraplanarBridgeSpan(span_id));
	CHECK(QueryExtraplanarVoxel(5, mid).domain == ExtraplanarVoxelDomain::AerialEmpty);
	CHECK_FALSE(HasExtraplanarPortal(span.north_end));
	CHECK_FALSE(HasExtraplanarPortal(span.south_end));
	CHECK_FALSE(HasAnyExtraplanarPortals());
}

TEST_CASE("ExtraplanarInfra - stacked multi-level bridges and bridge piece table", "[extraplanar-infra]")
{
	AllocateMap(64, 64);
	auto cleanup = scope_guard([] {
		ClearExtraplanarInfra();
		_buried_tracks.clear();
		_unfinished_portals.clear();
		DeallocateMap();
	});

	SetFlatMapHeight(2);

	/* Lower bridge along X at level 4: x=8..14, y=10 (5 middle tiles). */
	ExtraplanarBridgeSpan lower{};
	lower.north_end = TileXY(8, 10);
	lower.south_end = TileXY(14, 10);
	lower.deck_level = 4;
	lower.axis = Axis::X;
	lower.bridge_type = 0;
	lower.owner = Owner{0};
	lower.north_flat = true;
	lower.south_flat = true;
	const uint32_t lower_id = AddExtraplanarBridgeSpan(lower);
	REQUIRE(lower_id != 0);

	/* Upper crossing bridge along Y at level 6: x=11, y=7..13 (crosses lower bridge at (11,10)!). */
	ExtraplanarBridgeSpan upper{};
	upper.north_end = TileXY(11, 7);
	upper.south_end = TileXY(11, 13);
	upper.deck_level = 6;
	upper.axis = Axis::Y;
	upper.bridge_type = 1;
	upper.owner = Owner{0};
	upper.north_flat = true;
	upper.south_flat = true;
	const uint32_t upper_id = AddExtraplanarBridgeSpan(upper);
	REQUIRE(upper_id != 0);

	/* Duplicate span at the exact same level & tile must be rejected. */
	ExtraplanarBridgeSpan conflict = upper;
	conflict.deck_level = 4;
	conflict.north_end = TileXY(11, 8);
	conflict.south_end = TileXY(11, 12);
	CHECK(AddExtraplanarBridgeSpan(conflict) == 0);

	/* Verify stacked crossing at (11, 10): level 4 -> lower X bridge, level 5 -> empty air, level 6 -> upper Y bridge. */
	const TileIndex cross = TileXY(11, 10);
	const auto q4 = QueryExtraplanarVoxel(4, cross);
	const auto q5 = QueryExtraplanarVoxel(5, cross);
	const auto q6 = QueryExtraplanarVoxel(6, cross);
	CHECK(q4.domain == ExtraplanarVoxelDomain::AerialBridge);
	REQUIRE(q4.infra != nullptr);
	CHECK(q4.infra->span_id == lower_id);
	CHECK(q4.infra->bridge_axis == Axis::X);
	CHECK(q5.domain == ExtraplanarVoxelDomain::AerialEmpty);
	CHECK(q6.domain == ExtraplanarVoxelDomain::AerialBridge);
	REQUIRE(q6.infra != nullptr);
	CHECK(q6.infra->span_id == upper_id);
	CHECK(q6.infra->bridge_axis == Axis::Y);

	/* Verify vanilla BridgePieces sequence for 5 middle tiles: NORTH, INNER_NORTH, MIDDLE_EVEN, INNER_SOUTH, SOUTH. */
	CHECK(FindExtraplanarInfraCell(4, TileXY(8, 10))->bridge_piece == BRIDGE_PIECE_HEAD);
	CHECK(FindExtraplanarInfraCell(4, TileXY(9, 10))->bridge_piece == BRIDGE_PIECE_NORTH);
	CHECK(FindExtraplanarInfraCell(4, TileXY(10, 10))->bridge_piece == BRIDGE_PIECE_INNER_NORTH);
	CHECK(FindExtraplanarInfraCell(4, TileXY(11, 10))->bridge_piece == BRIDGE_PIECE_MIDDLE_EVEN);
	CHECK(FindExtraplanarInfraCell(4, TileXY(12, 10))->bridge_piece == BRIDGE_PIECE_INNER_SOUTH);
	CHECK(FindExtraplanarInfraCell(4, TileXY(13, 10))->bridge_piece == BRIDGE_PIECE_SOUTH);
	CHECK(FindExtraplanarInfraCell(4, TileXY(14, 10))->bridge_piece == BRIDGE_PIECE_HEAD);

	/* Removing lower bridge leaves upper bridge completely intact. */
	REQUIRE(RemoveExtraplanarBridgeSpan(lower_id));
	CHECK(QueryExtraplanarVoxel(4, cross).domain == ExtraplanarVoxelDomain::AerialEmpty);
	CHECK(QueryExtraplanarVoxel(6, cross).domain == ExtraplanarVoxelDomain::AerialBridge);
}

TEST_CASE("ExtraplanarInfra - tunnel portal enforces normal track restriction", "[extraplanar-infra]")
{
	AllocateMap(64, 64);
	auto cleanup = scope_guard([] {
		ClearExtraplanarInfra();
		_buried_tracks.clear();
		_unfinished_portals.clear();
		DeallocateMap();
	});

	/* Build a SW-facing inclined slope at (10, 10) at z=2 (N/E=2, S/W=3 -> SLOPE_SW -> inward NE). */
	SetFlatMapHeight(2);
	SetTileHeight(TileXY(10, 11), 3);
	SetTileHeight(TileXY(11, 11), 3);
	const TileIndex mouth = TileXY(10, 10);
	const auto slope = GetTileSlope(mouth);
	const auto inward = GetInclinedSlopeDirection(slope);
	REQUIRE(inward != DiagDirection::Invalid);

	_unfinished_portals[mouth] = 0x5241494CU;

	const auto q = QueryExtraplanarVoxel(2, mouth);
	CHECK(q.domain == ExtraplanarVoxelDomain::Surface);
	CHECK(q.infra_kind == ExtraplanarInfraKind::TunnelPortal);
	CHECK(q.can_build_rail);
	CHECK(q.restricted_track_dir == inward);
	REQUIRE(q.portal.has_value());
	CHECK(q.portal->kind == ExtraplanarPortalKind::UndergroundTunnel);
	CHECK(q.portal->hides_vehicle);
	CHECK(CanExtraplanarVoxelAcceptTrack(q, DiagDirToDiagTrack(inward)));
	CHECK_FALSE(CanExtraplanarVoxelAcceptTrack(q, TRACK_UPPER));
	CHECK_FALSE(CanExtraplanarVoxelAcceptTrack(q, TRACK_LOWER));
}

namespace {

class ExtraplanarBridgeE2EFixture {
protected:
	AutoRestoreBackup<bool> headless{_network_dedicated, true};
	AutoRestoreBackup<CompanyID> current{_current_company, AutoRestoreBackupNoNewValueTag{}};
	AutoRestoreBackup<CompanyID> local{_local_company, AutoRestoreBackupNoNewValueTag{}};
	AutoRestoreBackup<uint8_t> max_height{_settings_game.construction.map_height_limit, 15};
	AutoRestoreBackup<uint8_t> max_bridge{_settings_game.construction.max_bridge_height, uint8_t{12}};
	AutoRestoreBackup<uint8_t> length_limit{_settings_game.vehicle.max_train_length, uint8_t{8}};
	AutoRestoreBackup<uint8_t> backoff{_settings_game.pf.path_backoff_interval, 20};
	AutoRestoreBackup<uint8_t> pbs_wait{_settings_game.pf.wait_for_pbs_path, 20};
	AutoRestoreBackup<bool> forbid_90{_settings_game.pf.forbid_90_deg, true};
	AutoRestoreBackup<bool> reserve_paths{_settings_game.pf.reserve_paths, true};
	AutoRestoreBackup<AccelerationModel> accel_model{_settings_game.vehicle.train_acceleration_model, AccelerationModel::Realistic};
	AutoRestoreBackup<uint8_t> braking_model{_settings_game.vehicle.train_braking_model, TBM_REALISTIC};
	AutoRestoreBackup<uint8_t> acc_braking{_settings_game.vehicle.train_acc_braking_percent, 100};
	AutoRestoreBackup<uint8_t> slope_steepness{_settings_game.vehicle.train_slope_steepness, 3};
	AutoRestoreBackup<uint32_t> yapf_nodes{_settings_game.pf.yapf.max_search_nodes, 10000};
	AutoRestoreBackup<BridgeSpec> bridge_spec_0{_bridge[0], AutoRestoreBackupNoNewValueTag{}};
	AutoRestoreBackup<RailTypes> rail_direct{const_cast<RailTypeInfo *>(GetRailTypeInfo(RAILTYPE_RAIL))->compatible_railtypes, RailTypes{RAILTYPE_RAIL}};
	AutoRestoreBackup<RailTypes> rail_power{const_cast<RailTypeInfo *>(GetRailTypeInfo(RAILTYPE_RAIL))->powered_railtypes, RailTypes{RAILTYPE_RAIL}};
	AutoRestoreBackup<RailTypes> rail_compat{const_cast<RailTypeInfo *>(GetRailTypeInfo(RAILTYPE_RAIL))->indirect_compatible_railtypes, RailTypes{RAILTYPE_RAIL}};

	Company *company = nullptr;
	Engine *engine = nullptr;

	ExtraplanarBridgeE2EFixture()
	{
		REQUIRE(Company::GetNumItems() == 0);
		REQUIRE(Station::GetNumItems() == 0);
		REQUIRE(Vehicle::GetNumItems() == 0);
		REQUIRE(Engine::GetNumItems() == 0);

		ResetVehicleHash();
		AllocateMap(64, 64);
		if (GetRailTypeInfo(RAILTYPE_RAIL)->label.Empty()) ResetRailTypes();
		auto *rti = const_cast<RailTypeInfo *>(GetRailTypeInfo(RAILTYPE_RAIL));
		rti->compatible_railtypes = RailTypes{RAILTYPE_RAIL};
		rti->powered_railtypes = RailTypes{RAILTYPE_RAIL};
		rti->indirect_compatible_railtypes = RailTypes{RAILTYPE_RAIL};
		ResetBridges();
		ClearBlueprintUndoStack();
		ClearExtraplanarInfra();
		_buried_tracks.clear();
		_buried_roads.clear();
		_underground_corners.clear();
		_unfinished_portals.clear();
		_underground_reservations = {};

		company = Company::Create();
		_current_company = _local_company = company->index;
		company->money = 100000000;
		company->avail_railtypes.Set(RAILTYPE_RAIL);

		_bridge[0].avail_year = CalTime::MIN_YEAR;
		_bridge[0].min_length = 1;
		_bridge[0].max_length = 32;
		_bridge[0].speed = 32;

		engine = Engine::Create(VehicleType::Train, 0);
	}

	~ExtraplanarBridgeE2EFixture()
	{
		_vehicle_pool.CleanPool();
		ResetVehicleHash();
		_orderlist_pool.CleanPool();
		_station_pool.CleanPool();
		_engine_pool.CleanPool();
		_company_pool.CleanPool();
		ClearOrderDestinationRefcountMap();
		ClearBlueprintUndoStack();
		ClearExtraplanarInfra();
		_buried_tracks.clear();
		_buried_roads.clear();
		_underground_corners.clear();
		_unfinished_portals.clear();
		_underground_reservations = {};
		DeallocateMap();
	}

	Station *BuildSurfaceStation(TileIndex tile)
	{
		Station *st = Station::Create(tile);
		st->owner = _current_company;
		st->facilities = {StationFacility::Train};
		st->train_station = TileArea(tile, 1, 1);
		st->rect.BeforeAddTile(tile, StationRect::ADD_FORCE);
		MakeRailStation(tile, _current_company, st->index, Axis::X, 0, RAILTYPE_RAIL);
		return st;
	}

	Train *SpawnTrain(uint x, uint y, int z_level, StationID destination, uint16_t max_speed = 120)
	{
		Train *v = Train::Create();
		v->SetEngine();
		v->SetFrontEngine();
		v->owner = _current_company;
		v->engine_type = engine->index;
		v->track = TRACK_BIT_X;
		v->direction = Direction::SW;
		v->compatible_railtypes.Set(RAILTYPE_RAIL);
		v->railtypes.Set(RAILTYPE_RAIL);
		v->tile = TileXY(x, y);
		v->x_pos = static_cast<int>(x * TILE_SIZE + TILE_SIZE / 2);
		v->y_pos = static_cast<int>(y * TILE_SIZE + TILE_SIZE / 2);
		v->z_pos = z_level * int(TILE_HEIGHT);
		v->vcache.cached_max_speed = max_speed;
		v->gcache.cached_max_track_speed = max_speed;
		v->tcache.cached_max_curve_speed = max_speed;
		v->gcache.cached_veh_length = VEHICLE_LENGTH;
		v->gcache.cached_total_length = VEHICLE_LENGTH;
		v->gcache.cached_power = 2000;
		v->gcache.cached_weight = 40;
		v->gcache.cached_max_te = 40000;
		v->tcache.cached_veh_weight = 40;
		v->UpdateAcceleration();
		UpdateVehicleTileHash(v, false);

		Order order{};
		order.MakeGoToStation(destination);
		order.SetStopLocation(OrderStopLocation::FarEnd);
		v->orders = OrderList::Create(Order(order), v);
		v->primary_order = v->orders->index;
		v->current_order = order;
		v->dest_tile = Station::Get(destination)->xy;
		REQUIRE(TryReserveRailTrack(v->tile, TRACK_X));
		return v;
	}
};

} /* namespace */

TEST_CASE_METHOD(ExtraplanarBridgeE2EFixture, "ExtraplanarBridge - CmdBuriedTrack and CmdBuriedSignal enforce Infra constraints and billing", "[extraplanar-infra][extraplanar-bridge]")
{
	SetFlatMapHeight(3);

	/* Elevated bridge at deck_level=4 over z=3 terrain: north flat head, south ramp head. */
	ExtraplanarBridgeSpan span{};
	span.north_end = TileXY(10, 10);
	span.south_end = TileXY(15, 10);
	span.deck_level = 4;
	span.axis = Axis::X;
	span.bridge_type = 0;
	span.owner = _current_company;
	span.north_flat = true;
	span.south_flat = false;
	const uint32_t span_id = AddExtraplanarBridgeSpan(span);
	REQUIRE(span_id != 0);

	/* Open air has no structure to carry a signal, and nothing to remove. */
	const TileIndex empty_air = TileXY(12, 12);
	CHECK(CmdBuriedTrack(DoCommandFlag::Execute, empty_air, empty_air, RAILTYPE_RAIL, TRACK_X, 4, true).Failed());
	CHECK(CmdBuriedSignal(DoCommandFlag::Execute, empty_air, empty_air, 4, TRACK_X, to_underlying(SignalType::Path), to_underlying(SignalVariant::Electric), 1, false, 0, false, {}).Failed());

	/* BridgeDeck accepts all 6 tracks (mid-bridge junctions/crossovers) with rail-only billing (no tunnel excavation). */
	const TileIndex deck = TileXY(12, 10);
	const auto deck_x = CmdBuriedTrack(DoCommandFlag::Execute, deck, deck, RAILTYPE_RAIL, TRACK_X, 4, false);
	REQUIRE(deck_x.Succeeded());
	CHECK(deck_x.GetCost() == RailBuildCost(RAILTYPE_RAIL));
	REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, deck, deck, RAILTYPE_RAIL, TRACK_RIGHT, 4, false).Succeeded());
	REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, deck, deck, RAILTYPE_RAIL, TRACK_Y, 4, false).Succeeded());

	/* BridgeHeadFlat accepts both straight and diagonal tracks. */
	REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, span.north_end, span.north_end, RAILTYPE_RAIL, TRACK_X, 4, false).Succeeded());
	REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, span.north_end, span.north_end, RAILTYPE_RAIL, TRACK_UPPER, 4, false).Succeeded());

	/* BridgeHeadRamp accepts only normal inward track (TRACK_X) and rejects diagonal/perpendicular tracks. */
	REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, span.south_end, span.south_end, RAILTYPE_RAIL, TRACK_X, 4, false).Succeeded());
	CHECK(CmdBuriedTrack(DoCommandFlag::Execute, span.south_end, span.south_end, RAILTYPE_RAIL, TRACK_UPPER, 4, false).GetErrorMessage() == STR_ERROR_LAND_SLOPED_IN_WRONG_DIRECTION);
	CHECK(CmdBuriedTrack(DoCommandFlag::Execute, span.south_end, span.south_end, RAILTYPE_RAIL, TRACK_Y, 4, false).GetErrorMessage() == STR_ERROR_LAND_SLOPED_IN_WRONG_DIRECTION);

	/* PBS signal allowed on BridgeDeck (place, cycle/flip, remove) and rejected on BridgeHeadRamp. */
	REQUIRE(CmdBuriedSignal(DoCommandFlag::Execute, deck, deck, 4, TRACK_X, to_underlying(SignalType::Path), to_underlying(SignalVariant::Electric), 1, false, 0, false, {}).Succeeded());
	const uint16_t sig_before = GetExtraplanarRailPieceExact(4, deck)->signals;
	CHECK(sig_before != 0);
	REQUIRE(CmdBuriedSignal(DoCommandFlag::Execute, deck, deck, 4, TRACK_X, to_underlying(SignalType::Path), to_underlying(SignalVariant::Electric), 1, false, 0, false, {}).Succeeded());
	CHECK(GetExtraplanarRailPieceExact(4, deck)->signals != sig_before);
	REQUIRE(CmdBuriedSignal(DoCommandFlag::Execute, deck, deck, 4, TRACK_X, to_underlying(SignalType::Path), to_underlying(SignalVariant::Electric), 1, true, 0, false, {}).Succeeded());
	CHECK(GetExtraplanarRailPieceExact(4, deck)->signals == 0);
	CHECK(CmdBuriedSignal(DoCommandFlag::Execute, span.south_end, span.south_end, 4, TRACK_X, to_underlying(SignalType::Path), to_underlying(SignalVariant::Electric), 1, false, 0, false, {}).GetErrorMessage() == STR_ERROR_CAN_T_BUILD_SIGNALS_HERE);

	/* Removing all rails from BridgeDeck leaves Infra shell intact and charges clear-rail only (no clear-tunnel). */
	REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, deck, deck, RAILTYPE_RAIL, TRACK_RIGHT, 4, true).Succeeded());
	REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, deck, deck, RAILTYPE_RAIL, TRACK_Y, 4, true).Succeeded());
	const auto clear_last = CmdBuriedTrack(DoCommandFlag::Execute, deck, deck, RAILTYPE_RAIL, TRACK_X, 4, true);
	REQUIRE(clear_last.Succeeded());
	CHECK(clear_last.GetCost() == _price[Price::ClearRail]);
	CHECK(GetExtraplanarRailPieceExact(4, deck) == nullptr);
	CHECK(FindExtraplanarInfraCell(4, deck) != nullptr);
	CHECK(FindExtraplanarInfraCell(4, deck)->span_id == span_id);
}

TEST_CASE_METHOD(ExtraplanarBridgeE2EFixture, "ExtraplanarBridge - E2E train crosses parallel bridges via mid-bridge crossover with speed cap", "[extraplanar-infra][extraplanar-bridge]")
{
	/* Valley at x=11..16 (z=1) flanked by embankments at z=3. */
	SetFlatMapHeight(3);
	for (uint x = 11; x <= 16; ++x) {
		for (uint y = 8; y <= 14; ++y) {
			SetTileHeight(TileXY(x, y), 1);
		}
	}

	/* Two parallel elevated bridges at deck_level=3, bridge speed cap = 32 km/h. */
	ExtraplanarBridgeSpan span_a{};
	span_a.north_end = TileXY(10, 10);
	span_a.south_end = TileXY(17, 10);
	span_a.deck_level = 3;
	span_a.axis = Axis::X;
	span_a.bridge_type = 0;
	span_a.owner = _current_company;
	span_a.north_flat = true;
	span_a.south_flat = true;
	REQUIRE(AddExtraplanarBridgeSpan(span_a) != 0);

	ExtraplanarBridgeSpan span_b = span_a;
	span_b.north_end = TileXY(10, 11);
	span_b.south_end = TileXY(17, 11);
	REQUIRE(AddExtraplanarBridgeSpan(span_b) != 0);

	/* Surface approach on y=10 (x=6..9), surface exit ONLY on y=11 (x=18..21) -> forces mid-bridge crossover! */
	for (uint x = 6; x <= 9; ++x) MakeRailNormal(TileXY(x, 10), _current_company, TRACK_BIT_X, RAILTYPE_RAIL);
	for (uint x = 18; x <= 21; ++x) MakeRailNormal(TileXY(x, 11), _current_company, TRACK_BIT_X, RAILTYPE_RAIL);
	Station *dest = BuildSurfaceStation(TileXY(21, 11));

	/* Aerial bridge tracks via CmdBuriedTrack:
	 * Bridge A: (10,10)..(12,10) TRACK_X, then crossover (13,10) TRACK_RIGHT -> (13,11) TRACK_LEFT,
	 * Bridge B: (14,11)..(17,11) TRACK_X, plus mid-bridge PBS signal at (15,11). */
	REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, TileXY(12, 10), TileXY(10, 10), RAILTYPE_RAIL, TRACK_X, 3, false).Succeeded());
	REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, TileXY(13, 10), TileXY(13, 10), RAILTYPE_RAIL, TRACK_RIGHT, 3, false).Succeeded());
	REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, TileXY(13, 11), TileXY(13, 11), RAILTYPE_RAIL, TRACK_LEFT, 3, false).Succeeded());
	REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, TileXY(17, 11), TileXY(14, 11), RAILTYPE_RAIL, TRACK_X, 3, false).Succeeded());
	REQUIRE(CmdBuriedSignal(DoCommandFlag::Execute, TileXY(15, 11), TileXY(15, 11), 3, TRACK_X,
			to_underlying(SignalType::Path), to_underlying(SignalVariant::Electric), 1, false, 0, false, {}).Succeeded());

	Train *train = SpawnTrain(7, 10, 3, dest->index, 120);
	bool visited_crossover_a = false;
	bool visited_crossover_b = false;
	bool visited_bridge_signal = false;
	bool saw_bridge_speed_cap = false;
	bool ever_hidden = false;

	for (int tick = 0; tick < 1500 && train->last_station_visited != dest->index; ++tick) {
		REQUIRE(train->Tick());
		CHECK(GetMissingTrainConsistFlags(train) == VehicleRailFlags{});
		if (train->vehstatus.Test(VehState::Hidden)) ever_hidden = true;
		if (IsTrainOnExtraplanarRail(train)) {
			CHECK(train->z_pos == 3 * int(TILE_HEIGHT));
			const TileIndex pos = TileVirtXY(train->x_pos, train->y_pos);
			if (pos == TileXY(13, 10)) visited_crossover_a = true;
			if (pos == TileXY(13, 11)) visited_crossover_b = true;
			if (pos == TileXY(15, 11)) visited_bridge_signal = true;
			if (train->GetCurrentMaxSpeed() <= 32) saw_bridge_speed_cap = true;
			CHECK(train->GetCurrentMaxSpeed() <= 32);
		}
	}

	CHECK_FALSE(ever_hidden);
	CHECK(visited_crossover_a);
	CHECK(visited_crossover_b);
	CHECK(visited_bridge_signal);
	CHECK(saw_bridge_speed_cap);
	CHECK(train->last_station_visited == dest->index);
	CHECK(_underground_reservations.Claims().empty());
}

TEST_CASE_METHOD(ExtraplanarBridgeE2EFixture, "ExtraplanarBridge - E2E train climbs and descends sloped BridgeHeadRamp", "[extraplanar-infra][extraplanar-bridge]")
{
	SetFlatMapHeight(2);

	/* Elevated bridge at deck_level=3 over flat z=2 terrain: both ends are sloped ramps (2 <-> 3). */
	ExtraplanarBridgeSpan span{};
	span.north_end = TileXY(10, 10);
	span.south_end = TileXY(15, 10);
	span.deck_level = 3;
	span.axis = Axis::X;
	span.bridge_type = 0;
	span.owner = _current_company;
	span.north_flat = false;
	span.south_flat = false;
	REQUIRE(AddExtraplanarBridgeSpan(span) != 0);

	for (uint x = 6; x <= 9; ++x) MakeRailNormal(TileXY(x, 10), _current_company, TRACK_BIT_X, RAILTYPE_RAIL);
	for (uint x = 16; x <= 19; ++x) MakeRailNormal(TileXY(x, 10), _current_company, TRACK_BIT_X, RAILTYPE_RAIL);
	Station *dest = BuildSurfaceStation(TileXY(19, 10));

	REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, TileXY(15, 10), TileXY(10, 10), RAILTYPE_RAIL, TRACK_X, 3, false).Succeeded());

	Train *train = SpawnTrain(7, 10, 2, dest->index, 120);
	bool saw_ramp_climb_mid_z = false;
	bool saw_deck_z = false;
	bool saw_ramp_descent_mid_z = false;
	bool ever_hidden = false;

	for (int tick = 0; tick < 1500 && train->last_station_visited != dest->index; ++tick) {
		REQUIRE(train->Tick());
		CHECK(GetMissingTrainConsistFlags(train) == VehicleRailFlags{});
		if (train->vehstatus.Test(VehState::Hidden)) ever_hidden = true;
		if (IsTrainOnExtraplanarRail(train)) {
			const TileIndex pos = TileVirtXY(train->x_pos, train->y_pos);
			if (pos == span.north_end && train->z_pos > 2 * int(TILE_HEIGHT) && train->z_pos < 3 * int(TILE_HEIGHT)) {
				saw_ramp_climb_mid_z = true;
			}
			if (pos == TileXY(12, 10) && train->z_pos == 3 * int(TILE_HEIGHT)) {
				saw_deck_z = true;
			}
			if (pos == span.south_end && train->z_pos > 2 * int(TILE_HEIGHT) && train->z_pos < 3 * int(TILE_HEIGHT)) {
				saw_ramp_descent_mid_z = true;
			}
		}
	}

	CHECK_FALSE(ever_hidden);
	CHECK(saw_ramp_climb_mid_z);
	CHECK(saw_deck_z);
	CHECK(saw_ramp_descent_mid_z);
	CHECK(train->last_station_visited == dest->index);
	CHECK(train->z_pos == 2 * int(TILE_HEIGHT));
	CHECK(_underground_reservations.Claims().empty());
}

TEST_CASE_METHOD(ExtraplanarBridgeE2EFixture, "ExtraplanarBridge - mid-bridge PBS signal separates two trains on elevated bridge", "[extraplanar-infra][extraplanar-bridge]")
{
	SetFlatMapHeight(2);
	_bridge[0].speed = 120;

	/* Long bridge (10,10)..(18,10) at deck_level=3 with ramp heads and two mid-bridge PBS signals. */
	ExtraplanarBridgeSpan span{};
	span.north_end = TileXY(10, 10);
	span.south_end = TileXY(18, 10);
	span.deck_level = 3;
	span.axis = Axis::X;
	span.bridge_type = 0;
	span.owner = _current_company;
	span.north_flat = false;
	span.south_flat = false;
	REQUIRE(AddExtraplanarBridgeSpan(span) != 0);

	for (uint x = 5; x <= 9; ++x) MakeRailNormal(TileXY(x, 10), _current_company, TRACK_BIT_X, RAILTYPE_RAIL);
	for (uint x = 19; x <= 26; ++x) MakeRailNormal(TileXY(x, 10), _current_company, TRACK_BIT_X, RAILTYPE_RAIL);
	/* Surface PBS signal at (7,10) facing SW between follower (6,10) and leader (8,10),
	 * plus a surface PBS signal at (9,10) facing SW right before the bridgehead. */
	for (uint sx : {7u, 9u}) {
		const TileIndex st = TileXY(sx, 10);
		SB(_m[st].m5, 6, 2, to_underlying(RailTileType::Signals));
		SetPresentSignals(st, SignalAlongTrackdir(TRACKDIR_X_SW));
		SetSignalType(st, TRACK_X, SignalType::Path);
		SetSignalStates(st, 0);
	}
	/* Two-track station far end so leader clears the bridge onto its own branch. */
	MakeRailNormal(TileXY(22, 10), _current_company, TRACK_BIT_X | TRACK_BIT_RIGHT, RAILTYPE_RAIL);
	MakeRailNormal(TileXY(22, 11), _current_company, TRACK_BIT_LEFT, RAILTYPE_RAIL);
	for (uint x = 23; x <= 26; ++x) MakeRailNormal(TileXY(x, 11), _current_company, TRACK_BIT_X, RAILTYPE_RAIL);
	Station *dest_a = BuildSurfaceStation(TileXY(26, 10));
	Station *dest_b = BuildSurfaceStation(TileXY(26, 11));

	REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, TileXY(18, 10), TileXY(10, 10), RAILTYPE_RAIL, TRACK_X, 3, false).Succeeded());
	/* Click twice to orient each mid-bridge PBS signal facing SW (travel direction). */
	for (uint sx : {13u, 16u}) {
		const TileIndex sig_tile = TileXY(sx, 10);
		REQUIRE(CmdBuriedSignal(DoCommandFlag::Execute, sig_tile, sig_tile, 3, TRACK_X,
				to_underlying(SignalType::Path), to_underlying(SignalVariant::Electric), 1, false, 0, false, {}).Succeeded());
		REQUIRE(CmdBuriedSignal(DoCommandFlag::Execute, sig_tile, sig_tile, 3, TRACK_X,
				to_underlying(SignalType::Path), to_underlying(SignalVariant::Electric), 1, false, 0, false, {}).Succeeded());
		REQUIRE(HasBit(GetExtraplanarRailPieceExact(3, sig_tile)->signals, TRACKDIR_X_SW));
	}

	/* Slow leader ahead, fast follower behind. */
	Train *leader = SpawnTrain(8, 10, 2, dest_a->index, 24);
	Train *follower = SpawnTrain(6, 10, 2, dest_b->index, 120);

	bool both_on_bridge_concurrently = false;
	for (int tick = 0; tick < 2500 && (leader->last_station_visited != dest_a->index || follower->last_station_visited != dest_b->index); ++tick) {
		REQUIRE(leader->Tick());
		REQUIRE(follower->Tick());
		CHECK_FALSE(leader->vehstatus.Test(VehState::Crashed));
		CHECK_FALSE(follower->vehstatus.Test(VehState::Crashed));
		CHECK(GetMissingTrainConsistFlags(leader) == VehicleRailFlags{});
		CHECK(GetMissingTrainConsistFlags(follower) == VehicleRailFlags{});
		if (IsTrainOnExtraplanarRail(leader) && IsTrainOnExtraplanarRail(follower)) {
			both_on_bridge_concurrently = true;
			CHECK(leader->x_pos > follower->x_pos);
		}
	}

	INFO("leader=(" << leader->x_pos << "," << leader->y_pos << "," << leader->z_pos << ") speed=" << leader->cur_speed
			<< " visited=" << leader->last_station_visited.base()
			<< " follower=(" << follower->x_pos << "," << follower->y_pos << "," << follower->z_pos << ") speed=" << follower->cur_speed
			<< " visited=" << follower->last_station_visited.base()
			<< " claims=" << _underground_reservations.Claims().size());
	CHECK(both_on_bridge_concurrently);
	CHECK(leader->last_station_visited == dest_a->index);
	CHECK(follower->last_station_visited == dest_b->index);
	CHECK(_underground_reservations.Claims().empty());
}

TEST_CASE_METHOD(ExtraplanarBridgeE2EFixture, "ElevatedRail - track brings its own deck and respects what is around it", "[elevated-rail]")
{
	SetFlatMapHeight(1);
	const auto lay = [](TileIndex end, TileIndex start, Track track, int16_t level, bool remove = false) {
		return CmdBuriedTrack(DoCommandFlag::Execute, end, start, RAILTYPE_RAIL, track, level, remove);
	};
	const TileIndex tile = TileXY(12, 10);

	/* Curves and junctions stand on their own, right above a surface railway. */
	MakeRailNormal(tile, _current_company, TRACK_BIT_Y, RAILTYPE_RAIL);
	REQUIRE(lay(TileXY(14, 10), TileXY(10, 10), TRACK_X, 2).Succeeded());
	REQUIRE(lay(tile, tile, TRACK_UPPER, 2).Succeeded());
	REQUIRE(lay(tile, tile, TRACK_Y, 2).Succeeded());
	CHECK(GetExtraplanarRailPieceExact(2, tile)->bits == (TRACK_BIT_X | TRACK_BIT_Y | TRACK_BIT_UPPER));
	CHECK(IsPlainRailTile(tile));
	CHECK(IsElevatedRailAbove(tile));
	CHECK_FALSE(ShouldExtraplanarHideVehicle(tile, 2));
	CHECK(GetExtraplanarBridgeSpeedLimit(2, tile) == 0);

	/* A second railway crosses on the next level. */
	REQUIRE(lay(TileXY(12, 12), TileXY(12, 8), TRACK_Y, 3).Succeeded());
	CHECK(GetHighestElevatedRailLevel(tile) == 3);

	/* The ground itself is no elevated level, and the height is limited. */
	CHECK(lay(TileXY(20, 20), TileXY(20, 20), TRACK_X, 1).Failed());
	{
		AutoRestoreBackup<uint8_t> limit{_settings_game.construction.max_bridge_height, uint8_t{4}};
		CHECK(lay(TileXY(20, 20), TileXY(20, 20), TRACK_X, 6).GetErrorMessage() == STR_ERROR_BRIDGE_TOO_HIGH_FOR_TERRAIN);
		CHECK(lay(TileXY(20, 20), TileXY(20, 20), TRACK_X, 5).Succeeded());
	}

	/* Structures below need headroom, tall ones are refused. */
	CHECK(CheckBuildBelowElevatedRail(tile, 1).Succeeded());
	CHECK(CheckBuildBelowElevatedRail(tile, 2).Failed());
	CHECK(CheckBuildBelowElevatedRail(TileXY(20, 20), 2).Succeeded());
	CHECK(CheckBuildBelowElevatedRail(TileXY(20, 20), ELEVATED_RAIL_NEVER_BELOW).Failed());
	CHECK(CheckElevatedRailTerraform(tile, 1, 1).Succeeded());
	CHECK(CheckElevatedRailTerraform(tile, 1, 2).Failed());

	/* A test run changes nothing. */
	REQUIRE(CmdBuriedTrack({}, TileXY(30, 30), TileXY(30, 30), RAILTYPE_RAIL, TRACK_X, 3, false).Succeeded());
	CHECK_FALSE(IsElevatedRailAbove(TileXY(30, 30)));

	/* The deck disappears together with its last track, one level at a time. */
	REQUIRE(lay(TileXY(12, 12), TileXY(12, 8), TRACK_Y, 3, true).Succeeded());
	CHECK(GetHighestElevatedRailLevel(tile) == 2);
	REQUIRE(lay(tile, tile, TRACK_Y, 2, true).Succeeded());
	REQUIRE(lay(tile, tile, TRACK_UPPER, 2, true).Succeeded());
	CHECK(IsElevatedRailAbove(tile));
	REQUIRE(lay(TileXY(14, 10), TileXY(10, 10), TRACK_X, 2, true).Succeeded());
	CHECK_FALSE(IsElevatedRailAbove(tile));
	CHECK(FindExtraplanarInfraCell(2, tile) == nullptr);
	CHECK(IsPlainRailTile(tile));
}

TEST_CASE_METHOD(ExtraplanarBridgeE2EFixture, "ElevatedRail - ramps between decks occupy both levels", "[elevated-rail]")
{
	SetFlatMapHeight(1);
	const TileIndex ramp = TileXY(12, 10);
	REQUIRE(CmdElevatedRamp(DoCommandFlag::Execute, ramp, RAILTYPE_RAIL, 3, DiagDirection::SW).Succeeded());
	CHECK(FindElevatedRailCell(2, ramp) != nullptr);
	CHECK(FindElevatedRailCell(3, ramp) == FindElevatedRailCell(2, ramp));
	CHECK(FindElevatedRailCell(4, ramp) == nullptr);
	CHECK(GetHighestElevatedRailLevel(ramp) == 3);
	CHECK_FALSE(ShouldExtraplanarHideVehicle(ramp, 3));

	/* Neither end takes a second structure or a turn. */
	CHECK(CmdElevatedRamp(DoCommandFlag::Execute, ramp, RAILTYPE_RAIL, 4, DiagDirection::SW).Failed());
	for (int16_t level : {2, 3}) {
		CHECK(CmdBuriedTrack(DoCommandFlag::Execute, ramp, ramp, RAILTYPE_RAIL, TRACK_Y, level, false).Failed());
		CHECK(CmdBuriedTrack(DoCommandFlag::Execute, ramp, ramp, RAILTYPE_RAIL, TRACK_UPPER, level, false).Failed());
	}
	CHECK(CmdBuriedTrack(DoCommandFlag::Execute, ramp, ramp, RAILTYPE_RAIL, TRACK_X, 3, true).Succeeded());
	CHECK_FALSE(IsElevatedRailAbove(ramp));
	CHECK(_buried_tracks.empty());
}

TEST_CASE_METHOD(ExtraplanarBridgeE2EFixture, "ElevatedRail - E2E train climbs two levels, turns, and descends over a surface railway", "[elevated-rail]")
{
	SetFlatMapHeight(1);
	const auto lay = [](uint x0, uint y0, uint x1, uint y1, Track track, int16_t level) {
		REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, TileXY(x1, y1), TileXY(x0, y0), RAILTYPE_RAIL, track, level, false).Succeeded());
	};
	const auto ramp = [](uint x, uint y, int16_t level, DiagDirection uphill, bool on_ground) {
		const TileIndex tile = TileXY(x, y);
		if (on_ground) {
			AddElevatedRailCell(level, tile, ExtraplanarInfraKind::BridgeHeadRamp, _current_company, uphill);
			_buried_tracks[{level, tile}] = {tile, level, FlattenNewGRFLabel(GetRailTypeInfo(RAILTYPE_RAIL)->label), static_cast<uint8_t>(TrackToTrackBits(DiagDirToDiagTrack(uphill))), _current_company.base()};
		} else {
			REQUIRE(CmdElevatedRamp(DoCommandFlag::Execute, tile, RAILTYPE_RAIL, level, uphill).Succeeded());
		}
	};

	for (uint x = 6; x <= 9; ++x) MakeRailNormal(TileXY(x, 10), _current_company, TRACK_BIT_X, RAILTYPE_RAIL);
	/* Up to level 3, a dead-end branch, then a curve onto the Y axis. */
	ramp(10, 10, 2, DiagDirection::SW, true);
	lay(11, 10, 11, 10, TRACK_X, 2);
	ramp(12, 10, 3, DiagDirection::SW, false);
	lay(13, 10, 18, 10, TRACK_X, 3);
	lay(15, 10, 15, 10, TRACK_RIGHT, 3);
	lay(15, 11, 15, 11, TRACK_LEFT, 3);
	/* The curve leads back to the X axis one row further. */
	lay(16, 11, 18, 11, TRACK_X, 3);
	ramp(19, 11, 3, DiagDirection::NE, false);
	lay(20, 11, 20, 11, TRACK_X, 2);
	ramp(21, 11, 2, DiagDirection::NE, true);
	for (uint x = 22; x <= 26; ++x) MakeRailNormal(TileXY(x, 11), _current_company, TRACK_BIT_X, RAILTYPE_RAIL);
	for (uint y = 8; y <= 14; ++y) MakeRailNormal(TileXY(17, y), _current_company, TRACK_BIT_Y, RAILTYPE_RAIL);
	Station *dest = BuildSurfaceStation(TileXY(26, 11));

	Train *train = SpawnTrain(7, 10, 1, dest->index, 120);
	std::set<TileIndex> visited;
	int highest = 0;
	bool ever_hidden = false;
	for (int tick = 0; tick < 3000 && train->last_station_visited != dest->index; ++tick) {
		const int before = train->z_pos;
		REQUIRE(train->Tick());
		CHECK(std::abs(train->z_pos - before) <= 2);
		CHECK(GetMissingTrainConsistFlags(train) == VehicleRailFlags{});
		ever_hidden |= train->vehstatus.Test(VehState::Hidden);
		highest = std::max(highest, int(train->z_pos));
		visited.insert(TileVirtXY(train->x_pos, train->y_pos));
	}
	INFO("train at " << train->x_pos << "," << train->y_pos << "," << train->z_pos);
	CHECK_FALSE(ever_hidden);
	CHECK(highest == 3 * int(TILE_HEIGHT));
	for (auto [x, y] : {std::pair{10u, 10u}, {12u, 10u}, {15u, 10u}, {15u, 11u}, {17u, 11u}, {19u, 11u}, {21u, 11u}}) CHECK(visited.contains(TileXY(x, y)));
	CHECK(train->last_station_visited == dest->index);
	CHECK(train->z_pos == int(TILE_HEIGHT));
	CHECK(_underground_reservations.Claims().empty());
}

/** Adds what the station commands need: a town for the names and the station classes. */
class ElevatedStationFixture : public ExtraplanarBridgeE2EFixture {
protected:
	AutoRestoreBackup<bool> headless{_network_dedicated, true};
	AutoRestoreBackup<bool> distant{_settings_game.station.distant_join_stations, false};
	AutoRestoreBackup<uint8_t> spread{_settings_game.station.station_spread, uint8_t{12}};

	ElevatedStationFixture()
	{
		Town::Create(TileXY(32, 32));
		RebuildStationKdtree();
		RebuildTownKdtree();
		if (StationClass::GetClassCount() == 0) StationClass::Reset();
	}

	~ElevatedStationFixture()
	{
		_vehicle_pool.CleanPool();
		_station_pool.CleanPool();
		_town_pool.CleanPool();
		RebuildStationKdtree();
		RebuildTownKdtree();
	}
};

static CommandCost BuildElevatedPlatform(TileIndex start, TileIndex end, int16_t level, Axis axis = Axis::X, StationID join = StationID::Invalid(), StationClassID cls = STAT_CLASS_DFLT)
{
	return CmdBuriedFacility(DoCommandFlag::Execute, start, end, level, axis, cls, 0, RAILTYPE_RAIL, join, false, INVALID_TRACK);
}

TEST_CASE_METHOD(ElevatedStationFixture, "ElevatedRail - platforms bring their own deck and keep their headroom", "[elevated-rail]")
{
	SetFlatMapHeight(1);
	const TileIndex first = TileXY(12, 10), last = TileXY(15, 11);

	/* Neither the ground nor a tile without headroom takes a platform. */
	CHECK(BuildElevatedPlatform(first, last, 1).Failed());
	REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, TileXY(15, 13), TileXY(15, 8), RAILTYPE_RAIL, TRACK_Y, 3, false).Succeeded());
	CHECK(BuildElevatedPlatform(first, last, 2).GetErrorMessage() == STR_ERROR_ELEVATED_RAIL_IN_THE_WAY);
	REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, TileXY(15, 13), TileXY(15, 8), RAILTYPE_RAIL, TRACK_Y, 3, true).Succeeded());

	REQUIRE(BuildElevatedPlatform(first, last, 2).Succeeded());
	REQUIRE(Station::GetNumItems() == 1);
	const Station *st = *Station::Iterate().begin();
	CHECK(st->train_station.w == 4);
	CHECK(st->train_station.h == 2);
	CHECK(st->buried_levels.contains(2));
	for (TileIndex tile : TileArea(first, last)) {
		CHECK(FindElevatedRailCell(2, tile) != nullptr);
		CHECK(GetExtraplanarRailPieceExact(2, tile)->facility == st->index.base());
		CHECK(IsTileType(tile, TileType::Clear));
	}
	CHECK(GetElevatedFacilitySignHeight(st) == int(TILE_HEIGHT));

	/* The next level is too low for track above the roof, the one after is not. */
	CHECK(CmdBuriedTrack(DoCommandFlag::Execute, first, first, RAILTYPE_RAIL, TRACK_Y, 3, false).GetErrorMessage() == STR_ERROR_ELEVATED_RAIL_TOO_LOW);
	CHECK(CmdBuriedTrack({}, first, first, RAILTYPE_RAIL, TRACK_Y, 4, false).Succeeded());
	/* Ramps and crossing track are no place for a platform. */
	REQUIRE(CmdElevatedRamp(DoCommandFlag::Execute, TileXY(16, 10), RAILTYPE_RAIL, 3, DiagDirection::SW).Succeeded());
	CHECK(BuildElevatedPlatform(TileXY(16, 10), TileXY(16, 10), 2).Failed());
	CHECK(BuildElevatedPlatform(TileXY(16, 10), TileXY(16, 10), 3).Failed());

	/* A platform next to it joins, also on another level, and extends existing track. */
	REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, TileXY(13, 12), TileXY(12, 12), RAILTYPE_RAIL, TRACK_X, 4, false).Succeeded());
	REQUIRE(BuildElevatedPlatform(TileXY(12, 12), TileXY(13, 12), 4).Succeeded());
	CHECK(Station::GetNumItems() == 1);
	CHECK(st->buried_levels.contains(4));

	/* Removing the platform keeps the track, or takes the deck along. */
	REQUIRE(CmdRemoveBuriedFacility(DoCommandFlag::Execute, TileXY(12, 12), 4, false, TileXY(13, 12), true, INVALID_TRACK).Succeeded());
	CHECK(FindElevatedRailCell(4, TileXY(12, 12)) != nullptr);
	CHECK_FALSE(st->buried_levels.contains(4));
	REQUIRE(CmdRemoveBuriedFacility(DoCommandFlag::Execute, first, 2, false, last, false, INVALID_TRACK).Succeeded());
	for (TileIndex tile : TileArea(first, last)) CHECK_FALSE(IsElevatedRailAbove(tile));
	CHECK_FALSE(st->IsInUse());
}

TEST_CASE_METHOD(ElevatedStationFixture, "ElevatedRail - an elevated station joins the surface station below it", "[elevated-rail]")
{
	SetFlatMapHeight(1);
	Station *below = BuildSurfaceStation(TileXY(12, 10));
	/* A surface platform needs two levels of headroom. */
	CHECK(BuildElevatedPlatform(TileXY(12, 10), TileXY(12, 10), 2).Failed());
	REQUIRE(BuildElevatedPlatform(TileXY(12, 9), TileXY(12, 11), 4, Axis::Y).Succeeded());
	CHECK(Station::GetNumItems() == 1);
	CHECK(below->buried_levels.contains(4));
	CHECK(below->train_station.h == 3);
	/* The reverse search from the surface finds the deck. */
	CHECK(GetLayersNearSurface(TileXY(12, 11)).contains(4));
	/* It is possible to keep them apart. */
	REQUIRE(BuildElevatedPlatform(TileXY(13, 9), TileXY(13, 11), 4, Axis::Y, NEW_STATION).Succeeded());
	CHECK(Station::GetNumItems() == 2);
}

TEST_CASE_METHOD(ElevatedStationFixture, "ElevatedRail - E2E train calls at an elevated station and leaves again", "[elevated-rail]")
{
	SetFlatMapHeight(1);
	const auto foot = [](uint x, DiagDirection uphill) {
		const TileIndex tile = TileXY(x, 10);
		AddElevatedRailCell(2, tile, ExtraplanarInfraKind::BridgeHeadRamp, _current_company, uphill);
		_buried_tracks[{2, tile}] = {tile, 2, FlattenNewGRFLabel(GetRailTypeInfo(RAILTYPE_RAIL)->label), TRACK_BIT_X, _current_company.base()};
	};
	for (uint x = 6; x <= 9; ++x) MakeRailNormal(TileXY(x, 10), _current_company, TRACK_BIT_X, RAILTYPE_RAIL);
	for (uint x = 21; x <= 24; ++x) MakeRailNormal(TileXY(x, 10), _current_company, TRACK_BIT_X, RAILTYPE_RAIL);
	foot(10, DiagDirection::SW);
	REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, TileXY(19, 10), TileXY(11, 10), RAILTYPE_RAIL, TRACK_X, 2, false).Succeeded());
	foot(20, DiagDirection::NE);
	REQUIRE(BuildElevatedPlatform(TileXY(13, 10), TileXY(16, 10), 2).Succeeded());
	const StationID deck = (*Station::Iterate().begin())->index;
	Station *dest = BuildSurfaceStation(TileXY(24, 10));

	Train *train = SpawnTrain(7, 10, 1, deck, 120);
	Order next{};
	next.MakeGoToStation(dest->index);
	next.SetStopLocation(OrderStopLocation::FarEnd);
	train->orders->InsertOrderAt(Order(next), 1);
	bool called = false;
	for (int tick = 0; tick < 6000 && train->last_station_visited != dest->index; ++tick) {
		REQUIRE(train->Tick());
		if (train->last_station_visited != deck || called) continue;
		called = true;
		const TileIndex at = TileVirtXY(train->x_pos, train->y_pos);
		CHECK(train->z_pos == 2 * int(TILE_HEIGHT));
		CHECK(at == TileXY(16, 10));
		/* Loading itself belongs to the station loop, which this fixture does not run. */
		train->LeaveStation();
		train->cur_real_order_index = train->cur_implicit_order_index = train->cur_timetable_order_index = 1;
	}
	INFO("train at " << train->x_pos << "," << train->y_pos << "," << train->z_pos);
	CHECK(called);
	CHECK(train->last_station_visited == dest->index);
	CHECK(_underground_reservations.Claims().empty());
}

/** Adds two compatible road types. */
class ElevatedRoadFixture : public ElevatedStationFixture {
protected:
	RoadType other_road;

	ElevatedRoadFixture()
	{
		if (RoadStopClass::GetClassCount() == 0) RoadStopClass::Reset();
		ResetRoadTypes();
		other_road = AllocateRoadType(RoadTypeLabel{"TEST"}, RoadTramType::Road);
		REQUIRE(other_road != INVALID_ROADTYPE);
		for (const RoadType type : {ROADTYPE_ROAD, other_road}) {
			const_cast<RoadTypeInfo *>(GetRoadTypeInfo(type))->powered_roadtypes = {ROADTYPE_ROAD, other_road};
		}
		company->avail_roadtypes = {ROADTYPE_ROAD, ROADTYPE_TRAM, other_road};
		company->avail_railtypes = {RAILTYPE_RAIL, RAILTYPE_ELECTRIC};
	}

	~ElevatedRoadFixture()
	{
		_depot_pool.CleanPool();
		_unfinished_road_portals.clear();
		ResetRoadTypes();
	}

	CommandCost Lay(TileIndex start, TileIndex end, RoadBits bits, int16_t level, bool remove = false, DoCommandFlags flags = DoCommandFlag::Execute)
	{
		return CmdBuriedRoad(flags, end, start, ROADTYPE_ROAD, bits.base(), level, remove);
	}

	CommandCost Stop(TileIndex tile, int16_t level, uint8_t kind, DiagDirection dir, bool remove = false)
	{
		return CmdBuriedRoadStation(DoCommandFlag::Execute, tile, tile, level, kind, ROADTYPE_ROAD, to_underlying(RoadStopType::Bus), to_underlying(dir), remove,
				ROADSTOP_CLASS_DFLT, 0, NEW_STATION);
	}
};

TEST_CASE_METHOD(ElevatedRoadFixture, "ElevatedRoad - decks with curves and junctions, ramps and headroom", "[elevated-road]")
{
	SetFlatMapHeight(1);
	const TileIndex corner = TileXY(15, 10);
	/* Level 1 is the ground itself, not a deck. */
	CHECK(Lay(TileXY(10, 10), TileXY(14, 10), ROAD_X, 1).Failed());
	REQUIRE(Lay(TileXY(10, 10), TileXY(14, 10), ROAD_X, 2).Succeeded());
	REQUIRE(Lay(corner, corner, DiagDirToRoadBits(DiagDirection::NE) | DiagDirToRoadBits(DiagDirection::SE), 2).Succeeded());
	REQUIRE(Lay(TileXY(15, 11), TileXY(15, 14), ROAD_Y, 2).Succeeded());
	for (uint x = 10; x <= 15; ++x) CHECK(FindElevatedRailCell(2, TileXY(x, 10)) != nullptr);
	CHECK(IsTileType(corner, TileType::Clear));

	/* The curve grows into a crossroads and shrinks again. */
	REQUIRE(Lay(corner, corner, ROAD_ALL, 2).Succeeded());
	CHECK(FindBuriedRoadTile(2, corner)->second.bits == ROAD_ALL.base());
	REQUIRE(Lay(corner, corner, DiagDirToRoadBits(DiagDirection::SW) | DiagDirToRoadBits(DiagDirection::NW), 2, true).Succeeded());
	CHECK(FindElevatedRailCell(2, corner) != nullptr);

	/* Rails can cross above or below but not on the same deck. */
	CHECK(CmdBuriedTrack({}, TileXY(12, 11), TileXY(12, 9), RAILTYPE_RAIL, TRACK_Y, 2, false).Failed());
	CHECK(CmdBuriedTrack({}, TileXY(12, 11), TileXY(12, 9), RAILTYPE_RAIL, TRACK_Y, 4, false).Succeeded());

	/* A ramp to the next deck occupies its tile and leads to the higher level. */
	REQUIRE(CmdElevatedRoadRamp(DoCommandFlag::Execute, TileXY(15, 15), ROADTYPE_ROAD, 3, DiagDirection::SE).Succeeded());
	REQUIRE(Lay(TileXY(15, 16), TileXY(15, 18), ROAD_Y, 3).Succeeded());
	const auto ramp = FindBuriedRoadTile(3, TileXY(15, 15));
	REQUIRE(ramp != _buried_roads.end());
	CHECK(ramp->second.level == 2);
	CHECK(ramp->second.uphill == DiagDirection::SE);
	CHECK(CmdElevatedRoadRamp(DoCommandFlag::Execute, TileXY(15, 15), ROADTYPE_ROAD, 3, DiagDirection::SE).Failed());
	CHECK(CmdElevatedRoadRamp({}, TileXY(20, 20), ROADTYPE_TRAM, 3, DiagDirection::SE).Succeeded());

	/* Clearing the deck takes decks and ramps along, and nothing at another level. */
	REQUIRE(CmdClearBuriedArea(DoCommandFlag::Execute, TileXY(15, 18), TileXY(10, 10), 2, false).Succeeded());
	CHECK(FindElevatedRailCell(2, corner) == nullptr);
	CHECK(FindBuriedRoadTile(2, TileXY(15, 15)) == _buried_roads.end());
	CHECK(FindBuriedRoadTile(3, TileXY(15, 17)) != _buried_roads.end());
	REQUIRE(Lay(TileXY(15, 16), TileXY(15, 18), ROAD_Y, 3, true).Succeeded());
	CHECK(_buried_roads.empty());
	CHECK_FALSE(IsElevatedRailAbove(TileXY(15, 17)));
}

TEST_CASE_METHOD(ElevatedRoadFixture, "ElevatedRoad - stops, depots, conversion and bankruptcy", "[elevated-road]")
{
	SetFlatMapHeight(1);
	REQUIRE(Lay(TileXY(10, 10), TileXY(20, 10), ROAD_X, 2).Succeeded());
	REQUIRE(Lay(TileXY(10, 10), TileXY(20, 10), ROAD_X, 6).Succeeded());

	REQUIRE(Stop(TileXY(12, 10), 2, 1, DiagDirection::NE).Succeeded());
	REQUIRE(Stop(TileXY(14, 9), 2, 2, DiagDirection::SE).Succeeded());
	CHECK(FindBuriedRoadTile(2, TileXY(12, 10))->second.facility != UINT16_MAX);
	CHECK(FindElevatedRailCell(2, TileXY(14, 9)) != nullptr);
	/* There is no room for a road right above the shelter. */
	CHECK(Lay(TileXY(12, 10), TileXY(12, 10), ROAD_Y, 3).Failed());
	CHECK(Lay(TileXY(17, 10), TileXY(17, 10), ROAD_Y, 4, false, {}).Succeeded());

	REQUIRE(CmdBuildBuriedRoadDepot(DoCommandFlag::Execute, TileXY(16, 9), 2, ROADTYPE_ROAD, DiagDirection::SE).Succeeded());
	REQUIRE(FindBuriedRoadDepot(TileXY(16, 9), 2) != nullptr);
	CHECK(FindElevatedRailCell(2, TileXY(16, 9)) != nullptr);

	/* Conversion of one deck leaves the other alone. */
	REQUIRE(CmdConvertRoadAtLevel(DoCommandFlag::Execute, TileXY(20, 10), TileXY(10, 10), other_road, false, 2, true).Succeeded());
	for (uint x = 10; x <= 20; ++x) {
		CHECK(FindBuriedRoadTile(2, TileXY(x, 10))->second.roadtype == other_road);
		CHECK(FindBuriedRoadTile(6, TileXY(x, 10))->second.roadtype == ROADTYPE_ROAD);
	}

	/* Save games keep the records; the loader rebuilds the rest without changing the road. */
	const auto roads = _buried_roads.size();
	RebuildBuriedRoadFacilities();
	CHECK(_buried_roads.size() == roads);
	CHECK(FindBuriedRoadTile(2, TileXY(12, 10))->second.facility != UINT16_MAX);

	REQUIRE(CmdRemoveBuriedRoadDepot(DoCommandFlag::Execute, TileXY(16, 9), 2, false).Succeeded());
	CHECK(FindElevatedRailCell(2, TileXY(16, 9)) == nullptr);
	REQUIRE(Stop(TileXY(14, 9), 2, 2, DiagDirection::SE, true).Succeeded());

	/* The decks go with the company. */
	ChangeOwnerOfBuriedRoads(_current_company, INVALID_OWNER);
	ChangeOwnerOfElevatedRail(_current_company, INVALID_OWNER);
	CHECK(_buried_roads.empty());
	CHECK_FALSE(IsElevatedRailAbove(TileXY(12, 10)));
}

TEST_CASE_METHOD(ElevatedRoadFixture, "ElevatedRail - depots, conversion and clearing on a deck", "[elevated-rail]")
{
	SetFlatMapHeight(1);
	const TileIndex depot = TileXY(9, 10);
	REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, TileXY(20, 10), TileXY(10, 10), RAILTYPE_RAIL, TRACK_X, 2, false).Succeeded());
	REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, TileXY(20, 10), TileXY(10, 10), RAILTYPE_RAIL, TRACK_X, 5, false).Succeeded());
	REQUIRE(CmdBuildBuriedRailDepot(DoCommandFlag::Execute, depot, 2, RAILTYPE_RAIL, DiagDirection::SW).Succeeded());
	CHECK(FindElevatedRailCell(2, depot) != nullptr);
	CHECK(Depot::GetNumItems() == 1);

	/* The curves which join a depot beside the track turn the deck into a junction. */
	CHECK(CmdBuriedTrack(DoCommandFlag::Execute, TileXY(15, 10), TileXY(15, 10), RAILTYPE_RAIL, TRACK_LEFT, 2, false).GetErrorMessage() == INVALID_STRING_ID);
	CHECK((GetExtraplanarRailPieceExact(2, TileXY(15, 10))->bits & TRACK_BIT_LEFT) != 0);

	REQUIRE(CmdConvertBuriedRail(DoCommandFlag::Execute, TileXY(20, 10), depot, RAILTYPE_ELECTRIC, 2, INVALID_TRACK, false, true).Succeeded());
	const uint32_t electric = FlattenNewGRFLabel(GetRailTypeInfo(RAILTYPE_ELECTRIC)->label);
	for (uint x = 10; x <= 20; ++x) {
		CHECK(GetExtraplanarRailPieceExact(2, TileXY(x, 10))->label == electric);
		CHECK(GetExtraplanarRailPieceExact(5, TileXY(x, 10))->label != electric);
	}

	REQUIRE(CmdRemoveBuriedRailDepot(DoCommandFlag::Execute, depot, 2, false).Succeeded());
	CHECK(FindElevatedRailCell(2, depot) == nullptr);
	REQUIRE(CmdClearBuriedArea(DoCommandFlag::Execute, TileXY(20, 10), TileXY(10, 10), 2, false).Succeeded());
	CHECK(GetExtraplanarRailPieceExact(2, TileXY(15, 10)) == nullptr);
	CHECK(GetExtraplanarRailPieceExact(5, TileXY(15, 10)) != nullptr);
	CHECK(FindElevatedRailCell(5, TileXY(15, 10)) != nullptr);
}

TEST_CASE_METHOD(ElevatedRoadFixture, "Underground ramps - rail joins two levels under a flat floor", "[underground-ramp]")
{
	SetFlatMapHeight(4);
	Company::Get(_current_company)->terraform_limit = UINT32_MAX;
	Company::Get(_current_company)->clear_limit = UINT32_MAX;
	const auto lay = [](uint from, uint to, int16_t level) {
		return CmdBuriedTrack(DoCommandFlag::Execute, TileXY(to, 10), TileXY(from, 10), RAILTYPE_RAIL, TRACK_X, level, false);
	};
	const auto ramp = [](uint x, int16_t level, DiagDirection uphill = DiagDirection::SW, DoCommandFlags flags = DoCommandFlag::Execute) {
		return CmdElevatedRamp(flags, TileXY(x, 10), RAILTYPE_RAIL, level, uphill);
	};
	/* Two ramps in a row, also below sea level. */
	REQUIRE(lay(10, 14, -2).Succeeded());
	REQUIRE(ramp(15, -1).Succeeded());
	REQUIRE(ramp(16, 0).Succeeded());
	REQUIRE(lay(17, 20, 0).Succeeded());
	CHECK_FALSE(IsElevatedRailAbove(TileXY(15, 10)));
	CHECK(_underground_corners.empty());
	CHECK(FindBuriedTile(-1, TileXY(15, 10))->second.level == -2);
	CHECK(FindBuriedTile(-1, TileXY(15, 10))->second.uphill == DiagDirection::SW);

	/* A ramp needs cover, a permitted depth and two free levels. */
	/* At the height of flat ground it becomes an entrance from the surface. */
	CHECK(ramp(30, 4, DiagDirection::SW, {}).Succeeded());
	CHECK(ramp(30, 3, DiagDirection::SW, {}).Succeeded());
	CHECK(ramp(30, -15, DiagDirection::SW, {}).Succeeded());
	CHECK(ramp(30, -16).Failed());
	CHECK(ramp(12, -1).GetErrorMessage() == STR_ERROR_MUST_REMOVE_RAILROAD_TRACK);
	CHECK(ramp(12, -2).GetErrorMessage() == STR_ERROR_MUST_REMOVE_RAILROAD_TRACK);
	CHECK(ramp(12, 1, DiagDirection::SW, {}).Succeeded());
	REQUIRE(Lay(TileXY(25, 10), TileXY(25, 10), ROAD_X, 1).Succeeded());
	CHECK(ramp(25, 1).GetErrorMessage() == STR_ERROR_MUST_REMOVE_ROAD_FIRST);
	CHECK(ramp(25, 2).GetErrorMessage() == STR_ERROR_MUST_REMOVE_ROAD_FIRST);

	/* Nothing else fits on either end, and the floor next to it cannot be reshaped. */
	for (int16_t level : {-2, -1}) {
		CHECK(CmdBuriedTrack(DoCommandFlag::Execute, TileXY(15, 10), TileXY(15, 10), RAILTYPE_RAIL, TRACK_Y, level, false).Failed());
		CHECK(Lay(TileXY(15, 10), TileXY(15, 10), ROAD_Y, level).Failed());
		CHECK(CmdLevelUnderground(DoCommandFlag::Execute, TileXY(16, 11), TileXY(16, 10), false, LevelMode::Raise, -2).GetErrorMessage() == STR_ERROR_MUST_REMOVE_RAILROAD_TRACK);
	}

	/* The ramp goes with its track from either level. */
	REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, TileXY(15, 10), TileXY(15, 10), RAILTYPE_RAIL, TRACK_X, -1, true).Succeeded());
	CHECK(FindBuriedTile(-2, TileXY(15, 10)) == _buried_tracks.end());
	REQUIRE(ramp(15, -1).Succeeded());
	REQUIRE(CmdClearBuriedArea(DoCommandFlag::Execute, TileXY(15, 10), TileXY(15, 10), -2, false).Succeeded());
	CHECK(FindBuriedTile(-1, TileXY(15, 10)) == _buried_tracks.end());
	REQUIRE(CmdClearBuriedArea(DoCommandFlag::Execute, TileXY(16, 10), TileXY(16, 10), 0, false).Succeeded());
	CHECK(FindBuriedTile(-1, TileXY(16, 10)) == _buried_tracks.end());
}

TEST_CASE_METHOD(ElevatedRoadFixture, "Underground ramps - road joins two levels and follows the shaped floor", "[underground-ramp]")
{
	SetFlatMapHeight(4);
	Company::Get(_current_company)->terraform_limit = UINT32_MAX;
	_settings_game.construction.max_tunnel_length = 64;
	REQUIRE(Lay(TileXY(10, 10), TileXY(14, 10), ROAD_X, 0).Succeeded());
	REQUIRE(CmdElevatedRoadRamp(DoCommandFlag::Execute, TileXY(15, 10), ROADTYPE_ROAD, 1, DiagDirection::SW).Succeeded());
	REQUIRE(Lay(TileXY(16, 10), TileXY(20, 10), ROAD_X, 1).Succeeded());
	const auto ramp = FindBuriedRoadTile(1, TileXY(15, 10));
	REQUIRE(ramp != _buried_roads.end());
	CHECK(GetBuriedRoadExitLevel(ramp->second, DiagDirection::SW) == 1);
	CHECK(GetBuriedRoadExitLevel(ramp->second, DiagDirection::NE) == 0);
	CHECK(CmdElevatedRoadRamp({}, TileXY(15, 10), ROADTYPE_ROAD, 2, DiagDirection::SW).Failed());
	CHECK(CmdLevelUnderground(DoCommandFlag::Execute, TileXY(16, 11), TileXY(16, 10), false, LevelMode::Raise, 0).GetErrorMessage() == STR_ERROR_MUST_REMOVE_ROAD_FIRST);
	RebuildBuriedRoadFacilities();
	CHECK(FindBuriedRoadTile(1, TileXY(15, 10))->second.uphill == DiagDirection::SW);
	REQUIRE(CmdConvertRoadAtLevel(DoCommandFlag::Execute, TileXY(15, 10), TileXY(15, 10), other_road, false, 1, false).Succeeded());
	CHECK(FindBuriedRoadTile(0, TileXY(15, 10))->second.roadtype == other_road);
	REQUIRE(Lay(TileXY(15, 10), TileXY(15, 10), ROAD_X, 1, true).Succeeded());
	CHECK(FindBuriedRoadTile(0, TileXY(15, 10)) == _buried_roads.end());

	/* Reshaping the floor carries a complete straight road along. */
	REQUIRE(Lay(TileXY(30, 10), TileXY(30, 10), ROAD_X, 1).Succeeded());
	REQUIRE(CmdLevelUnderground(DoCommandFlag::Execute, TileXY(31, 11), TileXY(31, 10), false, LevelMode::Raise, 1).Succeeded());
	CHECK(FindBuriedRoadTile(1, TileXY(30, 10))->second.uphill == DiagDirection::SW);
	CHECK(FindBuriedRoadTile(1, TileXY(30, 10))->second.bits == ROAD_X.base());
}

TEST_CASE_METHOD(ElevatedRoadFixture, "Walled entrances - flat ground leads to the level below on a single tile", "[walled-entrance]")
{
	/* The entrances stand on object tiles, whose size comes from the object table. */
	ResetObjects();
	SetFlatMapHeight(4);
	Company::Get(_current_company)->terraform_limit = UINT32_MAX;
	Company::Get(_current_company)->clear_limit = UINT32_MAX;
	_settings_game.construction.max_tunnel_length = 64;
	const TileIndex rail = TileXY(15, 10), road = TileXY(15, 20);

	/* Track on both sides: below the ground on the left, the entrance rises towards the right. */
	REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, TileXY(14, 10), TileXY(10, 10), RAILTYPE_RAIL, TRACK_X, 3, false).Succeeded());
	CHECK(CmdElevatedRamp({}, rail, RAILTYPE_RAIL, 4, DiagDirection::SW).Succeeded());
	REQUIRE(CmdElevatedRamp(DoCommandFlag::Execute, rail, RAILTYPE_RAIL, 4, DiagDirection::SW).Succeeded());
	CHECK(IsWalledEntrance(rail));
	CHECK(GetWalledEntranceDirection(rail) == DiagDirection::NE);
	CHECK(GetTileSlope(rail) == SLOPE_FLAT);
	CHECK(GetTileZ(rail) == 4);
	CHECK(IsTileType(rail, TileType::Object));
	const auto portal = GetExtraplanarPortalInfo(rail);
	REQUIRE(portal.has_value());
	CHECK(portal->surface_level == 4);
	CHECK(portal->level == 3);
	CHECK(portal->inward_dir == DiagDirection::NE);
	CHECK_FALSE(portal->hides_vehicle);
	CHECK(CmdElevatedRamp({}, rail, RAILTYPE_RAIL, 4, DiagDirection::SW).GetErrorMessage() == STR_ERROR_ALREADY_BUILT);

	REQUIRE(Lay(TileXY(10, 20), TileXY(14, 20), ROAD_X, 3).Succeeded());
	REQUIRE(CmdElevatedRoadRamp(DoCommandFlag::Execute, road, ROADTYPE_ROAD, 4, DiagDirection::SW).Succeeded());
	CHECK(GetRoadPortalDirection(road) == DiagDirection::NE);
	CHECK(GetRoadPortalLevel(road) == 3);

	/* The ramp goes with its surface tile, and the tile goes with the ramp. */
	REQUIRE(Command<Commands::LandscapeClear>::Do(DoCommandFlag::Execute, rail).Succeeded());
	CHECK_FALSE(IsWalledEntrance(rail));
	CHECK_FALSE(_unfinished_portals.contains(rail));
	CHECK(FindBuriedTile(3, rail) == _buried_tracks.end());
	CHECK(IsTileType(rail, TileType::Clear));
	REQUIRE(CmdElevatedRamp(DoCommandFlag::Execute, rail, RAILTYPE_RAIL, 4, DiagDirection::SW).Succeeded());
	REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, rail, rail, RAILTYPE_RAIL, TRACK_X, 3, true).Succeeded());
	CHECK_FALSE(_unfinished_portals.contains(rail));
	CHECK(IsTileType(rail, TileType::Clear));
	REQUIRE(CmdElevatedRamp(DoCommandFlag::Execute, rail, RAILTYPE_RAIL, 4, DiagDirection::SW).Succeeded());
	REQUIRE(CmdClearBuriedArea(DoCommandFlag::Execute, rail, rail, 3, false).Succeeded());
	CHECK(IsTileType(rail, TileType::Clear));
	CHECK(FindBuriedTile(3, rail) == _buried_tracks.end());
	REQUIRE(CmdClearBuriedArea(DoCommandFlag::Execute, road, road, 3, false).Succeeded());
	CHECK(IsTileType(road, TileType::Clear));
	CHECK(_unfinished_road_portals.empty());
	CHECK(FindBuriedRoadTile(3, road) == _buried_roads.end());

	/* Not on top of what already lies below. */
	CHECK(CmdElevatedRamp({}, TileXY(12, 10), RAILTYPE_RAIL, 4, DiagDirection::SW).GetErrorMessage() == STR_ERROR_MUST_REMOVE_RAILROAD_TRACK);
	CHECK(CmdElevatedRamp({}, TileXY(12, 20), RAILTYPE_RAIL, 4, DiagDirection::SW).GetErrorMessage() == STR_ERROR_MUST_REMOVE_ROAD_FIRST);
}

TEST_CASE_METHOD(ElevatedRoadFixture, "Open cuts - single tiles are dug down without shaping their neighbours", "[open-cut]")
{
	ResetObjects();
	SetFlatMapHeight(4);
	Company::Get(_current_company)->terraform_limit = UINT32_MAX;
	Company::Get(_current_company)->clear_limit = UINT32_MAX;
	_settings_game.construction.max_tunnel_length = 64;
	const TileIndex tile = TileXY(15, 10), next = TileXY(16, 10);

	/* A dry run changes nothing. */
	CHECK(CmdOpenCut({}, tile, tile).Succeeded());
	CHECK_FALSE(IsOpenCut(tile));
	REQUIRE(CmdOpenCut(DoCommandFlag::Execute, tile, tile).Succeeded());
	CHECK(IsOpenCut(tile));
	CHECK(IsTileType(tile, TileType::Object));
	for (const TileIndex t : TileArea(TileXY(14, 9), TileXY(17, 12))) {
		CHECK(GetTileZ(t) == 4);
		CHECK(GetTileSlope(t) == SLOPE_FLAT);
	}
	CHECK(CmdOpenCut({}, tile, tile).GetErrorMessage() == STR_ERROR_ALREADY_BUILT);
	/* An area skips what is dug already. */
	REQUIRE(CmdOpenCut(DoCommandFlag::Execute, next, tile).Succeeded());
	CHECK(IsOpenCut(next));

	/* Track and road go on the floor, one level down, and run on into the ground. */
	REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, TileXY(19, 10), TileXY(13, 10), RAILTYPE_RAIL, TRACK_X, 3, false).Succeeded());
	CHECK(FindBuriedTile(3, tile) != _buried_tracks.end());

	/* Nothing builds over it unasked, and it is not filled in while something lies on the floor. */
	CHECK(Command<Commands::LandscapeClear>::Do(DoCommandFlag::Auto, tile).GetErrorMessage() == STR_ERROR_OBJECT_IN_THE_WAY);
	CHECK(Command<Commands::LandscapeClear>::Do({}, tile).GetErrorMessage() == STR_ERROR_MUST_REMOVE_RAILROAD_TRACK);
	CHECK(CmdElevatedRamp({}, tile, RAILTYPE_RAIL, 4, DiagDirection::SW).GetErrorMessage() == STR_ERROR_ALREADY_BUILT);
	CHECK(CmdElevatedRamp({}, tile, RAILTYPE_RAIL, 5, DiagDirection::SW).GetErrorMessage() == STR_ERROR_OBJECT_IN_THE_WAY);

	/* Digging above plain track uncovers it. */
	CHECK(CmdOpenCut({}, TileXY(18, 10), TileXY(18, 10)).Succeeded());

	REQUIRE(CmdBuriedTrack(DoCommandFlag::Execute, TileXY(19, 10), TileXY(13, 10), RAILTYPE_RAIL, TRACK_X, 3, true).Succeeded());
	CHECK(IsOpenCut(tile));
	REQUIRE(Command<Commands::LandscapeClear>::Do(DoCommandFlag::Execute, tile).Succeeded());
	CHECK_FALSE(IsOpenCut(tile));
	CHECK(IsTileType(tile, TileType::Clear));
	CHECK(IsOpenCut(next));

	/* From the surface view, a drag over dug tiles and an entrance lays on their floor. */
	int floor = 0;
	REQUIRE(CmdElevatedRoadRamp(DoCommandFlag::Execute, TileXY(17, 10), ROADTYPE_ROAD, 4, DiagDirection::SW).Succeeded());
	CHECK(ClassifyOpenCutDrag({next, TileXY(17, 10)}, floor) == OpenCutDrag::Floor);
	CHECK(floor == 3);
	CHECK(ClassifyOpenCutDrag({tile, next}, floor) == OpenCutDrag::Mixed);
	CHECK(ClassifyOpenCutDrag({tile, TileXY(17, 10)}, floor) == OpenCutDrag::None);
	CHECK(CmdBuildLongBuriedRoad(DoCommandFlag::Execute, TileXY(17, 10), next, to_underlying(ROADTYPE_ROAD), to_underlying(Axis::X), false, true, false, 3, DRD_NONE).Succeeded());
	CHECK(FindBuriedRoadTile(3, next) != _buried_roads.end());
}

TEST_CASE_METHOD(ElevatedRoadFixture, "Bridge heads - a road bridge joins an elevated road at its height without a slope", "[raised-head]")
{
	ResetObjects();
	SetFlatMapHeight(1);
	Company::Get(_current_company)->terraform_limit = UINT32_MAX;
	Company::Get(_current_company)->clear_limit = UINT32_MAX;
	_settings_game.construction.max_bridge_length = 64;
	_settings_game.construction.max_bridge_height = 15;
	const TileIndex head = TileXY(17, 10), deck = TileXY(16, 10), far_head = TileXY(21, 10);

	REQUIRE(CmdBuildBridge(DoCommandFlag::Execute, far_head, head, TransportType::Road, 0, ROADTYPE_ROAD, BuildBridgeFlags{}).Succeeded());
	CHECK_FALSE(IsRaisedBridgeHead(head));

	/* The elevated road arrives next to the head, at the height of the bridge. */
	REQUIRE(CmdBuriedRoad(DoCommandFlag::Execute, deck, TileXY(14, 10), ROADTYPE_ROAD, ROAD_X.base(), 2, false, DRD_NONE).Succeeded());
	CHECK(IsRaisedBridgeHead(head));
	CHECK_FALSE(IsRaisedBridgeHead(far_head));
	CHECK(GetBridgeHeight(head) == 2);
	CHECK(GetSlopePixelZ(17 * TILE_SIZE + 8, 10 * TILE_SIZE + 8, true) == 2 * TILE_HEIGHT);
	CHECK(GetRoadPortalLevel(head) == 2);

	/* Without it the head slopes down to the ground again. */
	REQUIRE(CmdBuriedRoad(DoCommandFlag::Execute, deck, TileXY(14, 10), ROADTYPE_ROAD, ROAD_X.base(), 2, true, DRD_NONE).Succeeded());
	CHECK_FALSE(IsRaisedBridgeHead(head));

	/* A stretch dragged up to the head ends with a piece reaching into it. */
	REQUIRE(CmdBuildLongBuriedRoad(DoCommandFlag::Execute, deck, TileXY(14, 10), ROADTYPE_ROAD, to_underlying(Axis::X), false, true, false, 2, DRD_NONE).Succeeded());
	CHECK(IsRaisedBridgeHead(head));

	/* A road on the ground may pass below the end of the elevated road, but not lead to the head: that would cut off the elevated road. */
	CHECK(CmdBuildRoad(DoCommandFlag::Execute, deck, ROAD_X, ROADTYPE_ROAD, DRD_NONE, TownID::Invalid(), BuildRoadFlags{}).Failed());
	CHECK(IsRaisedBridgeHead(head));
	CHECK(CmdBuildRoad(DoCommandFlag::Execute, deck, ROAD_Y, ROADTYPE_ROAD, DRD_NONE, TownID::Invalid(), BuildRoadFlags{}).Succeeded());
	CHECK(IsRaisedBridgeHead(head));
}

TEST_CASE_METHOD(ElevatedRoadFixture, "Elevated road - a drive-through stop needs a straight road", "[elevated-stop]")
{
	SetFlatMapHeight(1);
	const TileIndex corner = TileXY(10, 10), straight = TileXY(12, 10);
	REQUIRE(CmdBuriedRoad(DoCommandFlag::Execute, corner, corner, ROADTYPE_ROAD, (ROAD_X | ROAD_SE).base(), 3, false, DRD_NONE).Succeeded());
	REQUIRE(CmdBuriedRoad(DoCommandFlag::Execute, straight, straight, ROADTYPE_ROAD, ROAD_X.base(), 3, false, DRD_NONE).Succeeded());
	const auto build = [](TileIndex tile) {
		return CmdBuriedRoadStation({}, tile, tile, 3, 1, ROADTYPE_ROAD, to_underlying(RoadStopType::Bus), to_underlying(DiagDirection::SW), false,
				ROADSTOP_CLASS_DFLT, 0, NEW_STATION);
	};
	CHECK(build(corner).GetErrorMessage() == STR_ERROR_DRIVE_THROUGH_CORNER);
	CHECK(build(straight).GetErrorMessage() != STR_ERROR_DRIVE_THROUGH_CORNER);
}
