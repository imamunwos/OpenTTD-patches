/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file town_destination.cpp Tests for passengers and mail that choose a destination town. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "../cargotype.h"
#include "../core/backup_type.hpp"
#include "../core/pool_func.hpp"
#include "../linkgraph/demands.h"
#include "../linkgraph/init.h"
#include "../linkgraph/linkgraph.h"
#include "../linkgraph/linkgraphjob.h"
#include "../linkgraph/linkgraphschedule.h"
#include "../map_func.h"
#include "../settings_type.h"
#include "../station_base.h"
#include "../town.h"
#include "../town_destination.h"

#include <memory>

namespace {

class TownDestinationFixture {
protected:
	AutoRestoreBackup<LinkGraphSettings> settings_backup{_settings_game.linkgraph, AutoRestoreBackupNoNewValueTag{}};
	CargoType pax;

	TownDestinationFixture()
	{
		SetupCargoForClimate(LandscapeType::Temperate);
		this->pax = GetCargoTypeByLabel(CT_PASSENGERS);
		AllocateMap(256, 256);
		for (auto &d : _settings_game.linkgraph.distribution_per_cargo) d = DistributionType::PerCargoDefault;
		_settings_game.linkgraph.distribution_pax = DistributionType::TownDestination;
		_settings_game.linkgraph.distribution_mail = DistributionType::Manual;
		_settings_game.linkgraph.passenger_ticketing = false;
		_settings_game.linkgraph.accuracy = 16;
		_settings_game.linkgraph.demand_distance = 100;
		_settings_game.linkgraph.recalc_time = 16;
		_settings_game.linkgraph.recalc_interval = 4;
	}

	~TownDestinationFixture()
	{
		LinkGraphSchedule::Clear();
		_link_graph_job_pool.CleanPool();
		_link_graph_pool.CleanPool();
		_station_pool.CleanPool();
		_town_pool.CleanPool();
		DeallocateMap();
	}

	Town *AddTown(uint x, uint y, uint32_t population)
	{
		Town *t = Town::Create(TileXY(x, y));
		t->cache.population = population;
		return t;
	}

	Station *AddStation(LinkGraph *lg, uint x, uint y, Town *town, uint supply, bool accepts = true)
	{
		Station *st = Station::Create(TileXY(x, y));
		GoodsEntry &ge = st->goods[lg->Cargo()];
		if (accepts) ge.status.Set(GoodsEntry::State::Acceptance);
		ge.link_graph = lg->index;
		ge.node = lg->AddNode(st);
		if (supply > 0) (*lg)[ge.node].UpdateSupply(supply);
		st->town = town;
		if (town != nullptr) town->stations_near.insert(st);
		return st;
	}

	NodeID Node(const Station *st) const { return st->goods[this->pax].node; }

	void Link(LinkGraph *lg, const Station *a, const Station *b)
	{
		lg->UpdateEdge(this->Node(a), this->Node(b), 100, 0, 100, {EdgeUpdateMode::Increase, EdgeUpdateMode::Unrestricted});
		lg->UpdateEdge(this->Node(b), this->Node(a), 100, 0, 100, {EdgeUpdateMode::Increase, EdgeUpdateMode::Unrestricted});
	}
};

} /* namespace */

TEST_CASE("Town destinations - weight follows population and distance", "[town_destination]")
{
	CHECK(GetTownDestinationWeight(2000, 32, 100) == GetTownDestinationWeight(1000, 32, 100) * 2);
	CHECK(GetTownDestinationWeight(1000, 0, 100) == GetTownDestinationWeight(1000, 32, 100) * 2);
	CHECK(GetTownDestinationWeight(1000, 10, 0) == GetTownDestinationWeight(1000, 4000, 0));
	CHECK(GetTownDestinationWeight(0, 100, 100) == 1);
	CHECK(GetTownDestinationWeight(UINT32_MAX, 0, 100) == UINT32_MAX);
}

TEST_CASE_METHOD(TownDestinationFixture, "Town destinations - lists are mutual and forget removed towns", "[town_destination]")
{
	std::vector<Town *> towns;
	for (uint i = 0; i < 30; ++i) towns.push_back(AddTown(10 + (i % 6) * 40, 10 + (i / 6) * 40, 500 + i * 100));
	for (int round = 0; round < 2; ++round) {
		for (Town *t : towns) RefreshTownDestinations(t);
		/* Another round with other populations must not leave stale entries. */
		for (Town *t : towns) {
			uint chosen = 0;
			for (const TownDestination &entry : t->destinations) {
				CHECK(entry.town != t->index);
				if (!entry.flags.Test(TownDestinationFlag::Chosen)) continue;
				++chosen;
				const auto &back = Town::Get(entry.town)->destinations;
				CHECK(std::ranges::any_of(back, [&](const TownDestination &e) { return e.town == t->index; }));
			}
			CHECK(chosen >= 8);
			CHECK(chosen <= 11);
		}
		for (uint i = 0; i < 30; ++i) towns[i]->cache.population = 5000 - i * 100;
	}
	RemoveTownFromDestinations(towns[3]->index);
	for (Town *t : towns) CHECK(std::ranges::none_of(t->destinations, [&](const TownDestination &e) { return e.town == towns[3]->index; }));
}

TEST_CASE_METHOD(TownDestinationFixture, "Town destinations - only connected stations of the town are chosen", "[town_destination]")
{
	Town *ta = AddTown(20, 20, 1000);
	Town *tb = AddTown(60, 20, 1000);
	Town *tc = AddTown(100, 20, 1000);
	Town *td = AddTown(140, 20, 1000);
	LinkGraph *lg = LinkGraph::Create(this->pax);
	Station *a = AddStation(lg, 20, 20, ta, 100);
	Station *b = AddStation(lg, 60, 20, tb, 100);
	Station *c = AddStation(lg, 100, 20, tc, 100);
	Station *c2 = AddStation(lg, 102, 20, tc, 100, false);
	AddStation(lg, 140, 20, td, 100);
	Link(lg, a, b);
	Link(lg, b, c);
	Link(lg, b, c2);

	CHECK(CanStartCargoTrip(*a, this->pax, {tb->index}));
	CHECK(CanStartCargoTrip(*a, this->pax, {tc->index}));
	CHECK_FALSE(CanStartCargoTrip(*a, this->pax, {td->index}));
	CHECK_FALSE(CanStartCargoTrip(*a, this->pax, {ta->index}));

	/* Without a plan yet, the links give the way, changing at b. */
	const CargoTripStation trip = PickCargoTripStation(*a, a->index, this->pax, {tc->index});
	CHECK(trip.station == c->index);
	CHECK(trip.next_hop == b->index);
	CHECK(IsCargoTripPossible(*a, b->index, c->index, this->pax));
	CHECK_FALSE(PickCargoTripStation(*a, a->index, this->pax, {td->index}).IsValid());

	lg->RemoveEdge(Node(b), Node(c));
	lg->RemoveEdge(Node(c), Node(b));
	CHECK_FALSE(CanStartCargoTrip(*a, this->pax, {tc->index}));
	CHECK_FALSE(IsCargoTripPossible(*a, b->index, c->index, this->pax));
}

TEST_CASE_METHOD(TownDestinationFixture, "Town destinations - the plan carries exactly the recorded trips", "[town_destination]")
{
	Town *t = AddTown(20, 20, 1000);
	LinkGraph *lg = LinkGraph::Create(this->pax);
	Station *a = AddStation(lg, 20, 20, t, 100);
	Station *b = AddStation(lg, 40, 20, t, 101);
	Station *c = AddStation(lg, 60, 20, t, 60);
	Station *d = AddStation(lg, 80, 20, t, 0, false);
	Link(lg, a, b);
	Link(lg, b, c);
	Link(lg, c, d);
	lg->AddTrip(Node(a), Node(b), 10);
	lg->AddTrip(Node(a), Node(c), 30);
	lg->AddTrip(Node(a), Node(d), 500); // Stopped accepting.
	lg->AddTrip(Node(b), Node(c), 7);

	std::unique_ptr<LinkGraphJob> job(LinkGraphJob::Create(*lg, 1));
	InitHandler{}.Run(*job);
	DemandHandler{}.Run(*job);
	auto demand = [&](const Station *from, const Station *to) {
		uint sum = 0;
		for (const auto &annotation : (*job)[Node(from)].GetDemandAnnotations()) {
			if (annotation.dest == Node(to)) sum += annotation.demand;
		}
		return sum;
	};
	CHECK(demand(a, b) == 25);
	CHECK(demand(a, c) == 75);
	CHECK(demand(a, d) == 0);
	CHECK(demand(b, a) == 0);
	CHECK(demand(b, c) == 101);
	/* No record: shared by acceptance, with nothing lost. */
	CHECK(demand(c, a) == 30);
	CHECK(demand(c, b) == 30);
}

TEST_CASE_METHOD(TownDestinationFixture, "Town destinations - trips follow the nodes of the link graph", "[town_destination]")
{
	Town *t = AddTown(20, 20, 1000);
	LinkGraph *lg = LinkGraph::Create(this->pax);
	Station *a = AddStation(lg, 20, 20, t, 100);
	Station *b = AddStation(lg, 40, 20, t, 100);
	Station *c = AddStation(lg, 60, 20, t, 100);
	lg->AddTrip(Node(a), Node(b), 10);
	lg->AddTrip(Node(b), Node(c), 20);
	lg->AddTrip(Node(c), Node(b), 40);
	auto trip = [&](const LinkGraph *g, const Station *from, const Station *to) -> uint {
		auto it = g->GetTrips().find(std::make_pair(Node(from), Node(to)));
		return it == g->GetTrips().end() ? 0 : it->second;
	};

	LinkGraph *other = LinkGraph::Create(this->pax);
	Station *d = AddStation(other, 80, 20, t, 100);
	Station *e = AddStation(other, 90, 20, t, 100);
	other->AddTrip(Node(d), Node(e), 8);
	lg->Merge(other);
	CHECK(trip(lg, d, e) == 8);
	CHECK(trip(lg, b, c) == 20);

	/* The last node takes the place of the removed one. */
	lg->RemoveNode(Node(a));
	CHECK(lg->GetTrips().size() == 3);
	CHECK(trip(lg, d, e) == 8);
	CHECK(trip(lg, b, c) == 20);
	CHECK(trip(lg, c, b) == 40);

	lg->Compress();
	CHECK(trip(lg, d, e) == 4);
	CHECK(trip(lg, c, b) == 20);
}
