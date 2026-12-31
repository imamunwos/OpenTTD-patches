/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file industry_partner.cpp Tests for industries that send their cargo to partners. */

#include "../stdafx.h"
#include "../3rdparty/catch2/catch.hpp"
#include "../cargotype.h"
#include "../core/backup_type.hpp"
#include "../core/pool_func.hpp"
#include "../industry.h"
#include "../industry_partner.h"
#include "../linkgraph/linkgraph.h"
#include "../map_func.h"
#include "../settings_type.h"
#include "../station_base.h"
#include "../town.h"
#include "../town_destination.h"

#include <algorithm>

namespace {

class IndustryPartnerFixture {
protected:
	AutoRestoreBackup<LinkGraphSettings> settings_backup{_settings_game.linkgraph, AutoRestoreBackupNoNewValueTag{}};
	CargoType coal;
	CargoType goods;

	IndustryPartnerFixture()
	{
		SetupCargoForClimate(LandscapeType::Temperate);
		this->coal = GetCargoTypeByLabel(CT_COAL);
		this->goods = GetCargoTypeByLabel(CT_GOODS);
		AllocateMap(256, 256);
		for (auto &d : _settings_game.linkgraph.distribution_per_cargo) d = DistributionType::PerCargoDefault;
		_settings_game.linkgraph.distribution_default = DistributionType::PartnersPreferred;
		_settings_game.linkgraph.demand_distance = 100;
	}

	~IndustryPartnerFixture()
	{
		_link_graph_pool.CleanPool();
		_station_pool.CleanPool();
		_industry_pool.CleanPool();
		_town_pool.CleanPool();
		DeallocateMap();
	}

	Industry *AddIndustry(uint x, uint y, CargoType produced, CargoType accepted = INVALID_CARGO)
	{
		Industry *i = Industry::Create(TileXY(x, y));
		if (produced != INVALID_CARGO) {
			i->produced = std::make_unique<Industry::ProducedCargo[]>(1);
			i->produced[0].cargo = produced;
			i->produced_cargo_count = 1;
		}
		if (accepted != INVALID_CARGO) {
			i->accepted = std::make_unique<Industry::AcceptedCargo[]>(1);
			i->accepted[0].cargo = accepted;
			i->accepted_cargo_count = 1;
		}
		return i;
	}

	static bool HasPartner(const Industry *from, const Industry *to)
	{
		return std::ranges::any_of(from->partners, [&](const IndustryPartner &p) { return p.industry == to->index; });
	}
};

} /* namespace */

TEST_CASE("Industry partners - score is stable and grows with the weight", "[industry_partner]")
{
	const uint32_t score = GetIndustryPartnerScore(1000, IndustryID(3), IndustryID(7), CargoType(1));
	CHECK(score == GetIndustryPartnerScore(1000, IndustryID(3), IndustryID(7), CargoType(1)));
	CHECK(score <= 1000);
	CHECK(GetIndustryPartnerScore(16000, IndustryID(3), IndustryID(7), CargoType(1)) >= score);
	uint different = 0;
	for (uint i = 0; i < 20; ++i) different += GetIndustryPartnerScore(16000, IndustryID(3), IndustryID(i), CargoType(1)) != GetIndustryPartnerScore(16000, IndustryID(4), IndustryID(i), CargoType(1)) ? 1 : 0;
	CHECK(different > 15);
}

TEST_CASE_METHOD(IndustryPartnerFixture, "Industry partners - nearest receivers and every receiver are covered", "[industry_partner]")
{
	std::vector<Industry *> mines, plants;
	for (uint i = 0; i < 6; ++i) mines.push_back(AddIndustry(10 + i * 40, 20, this->coal));
	for (uint i = 0; i < 12; ++i) plants.push_back(AddIndustry(12 + i * 20, 60 + (i % 3) * 50, INVALID_CARGO, this->coal));
	Industry *other = AddIndustry(100, 100, this->goods);
	RefreshIndustryPartners(this->coal);

	CHECK(other->partners.empty());
	for (const Industry *mine : mines) {
		CHECK(mine->partners.size() >= 4);
		CHECK(mine->partners.size() <= 12);
		const Industry *nearest = *std::ranges::min_element(plants, {}, [&](const Industry *p) { return std::pair(DistanceManhattan(mine->location.tile, p->location.tile), p->index); });
		CHECK(HasPartner(mine, nearest));
		for (const IndustryPartner &p : mine->partners) CHECK(p.weight > 0);
	}
	for (const Industry *plant : plants) CHECK(std::ranges::any_of(mines, [&](const Industry *mine) { return HasPartner(mine, plant); }));

	/* Nothing changed, so the partners stay. */
	const std::vector<IndustryPartner> before = mines[2]->partners;
	RefreshIndustryPartners(this->coal);
	REQUIRE(before.size() == mines[2]->partners.size());
	for (size_t n = 0; n < before.size(); ++n) CHECK(before[n].IsSamePartner(mines[2]->partners[n]));

	const IndustryID gone = before[0].industry;
	CountIndustryPartnerCargo(mines[2], before[0], 10, 5);
	RemoveIndustryFromPartners(gone);
	for (const Industry *mine : mines) CHECK(std::ranges::none_of(mine->partners, [&](const IndustryPartner &p) { return p.industry == gone; }));
	CHECK(mines[2]->partner_stats.empty());
}

TEST_CASE_METHOD(IndustryPartnerFixture, "Industry partners - an industry is not its own partner, and goods go to large towns", "[industry_partner]")
{
	Industry *self = AddIndustry(20, 20, this->coal, this->coal);
	CHECK(GetIndustryPartners(self, this->coal).empty());

	Town *village = Town::Create(TileXY(30, 30));
	village->cache.population = 100;
	Town *town = Town::Create(TileXY(80, 80));
	town->cache.population = 2000;
	Industry *factory = AddIndustry(25, 25, this->goods);
	const std::vector<IndustryPartner> partners = GetIndustryPartners(factory, this->goods);
	REQUIRE(partners.size() == 1);
	CHECK(partners[0].town == town->index);
	CHECK(partners[0].industry == IndustryID::Invalid());

	RemoveTownFromPartners(town->index);
	CHECK(factory->partners.empty());
}

TEST_CASE_METHOD(IndustryPartnerFixture, "Industry partners - counts are kept per partner", "[industry_partner]")
{
	Industry *mine = AddIndustry(20, 20, this->coal);
	Industry *plant = AddIndustry(60, 20, INVALID_CARGO, this->coal);
	const IndustryPartner partner = GetIndustryPartners(mine, this->coal).at(0);
	CHECK(partner.industry == plant->index);
	CountIndustryPartnerCargo(mine, partner, 10, 0);
	CountIndustryPartnerCargo(mine, partner, 5, 7);
	CountIndustryPartnerCargo(mine, IndustryPartner{this->coal}, 0, 3);
	CountIndustryPartnerCargo(mine, partner, 0, 0);
	REQUIRE(mine->partner_stats.size() == 2);
	CHECK(mine->partner_stats[0].current.production == 15);
	CHECK(mine->partner_stats[0].current.transported == 7);
	CHECK(mine->partner_stats[1].current.transported == 3);
	CHECK(IsIndustryPartnerStateInUse());

	/* Without the mode, what is left disappears after two months. */
	_settings_game.linkgraph.distribution_default = DistributionType::Manual;
	IndustryPartnersMonthlyLoop();
	CHECK(mine->partners.empty());
	CHECK(mine->partner_stats[0].last.production == 15);
	CHECK(IsIndustryPartnerStateInUse());
	IndustryPartnersMonthlyLoop();
	CHECK_FALSE(IsIndustryPartnerStateInUse());
}

TEST_CASE_METHOD(IndustryPartnerFixture, "Industry partners - a trip ends at a station near the partner", "[industry_partner]")
{
	Industry *plant = AddIndustry(60, 20, INVALID_CARGO, this->coal);
	Industry *remote = AddIndustry(120, 20, INVALID_CARGO, this->coal);
	LinkGraph *lg = LinkGraph::Create(this->coal);
	auto add = [&](uint x, Industry *near) {
		Station *st = Station::Create(TileXY(x, 20));
		GoodsEntry &ge = st->goods[this->coal];
		ge.link_graph = lg->index;
		ge.node = lg->AddNode(st);
		if (near != nullptr) {
			ge.status.Set(GoodsEntry::State::Acceptance);
			near->stations_near.insert(st);
		}
		return st;
	};
	Station *a = add(20, nullptr);
	Station *b = add(60, plant);
	add(120, remote);
	lg->UpdateEdge(a->goods[this->coal].node, b->goods[this->coal].node, 100, 0, 100, {EdgeUpdateMode::Increase, EdgeUpdateMode::Unrestricted});

	const CargoTripTarget near{TownID::Invalid(), false, plant->index};
	const CargoTripTarget far{TownID::Invalid(), false, remote->index};
	CHECK(near.IsPlace());
	CHECK(CanStartCargoTrip(*a, this->coal, near));
	CHECK_FALSE(CanStartCargoTrip(*a, this->coal, far));
	CHECK(PickCargoTripStation(*a, a->index, this->coal, near).station == b->index);
	CHECK_FALSE(PickCargoTripStation(*a, a->index, this->coal, far).IsValid());
}
