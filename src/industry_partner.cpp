/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file industry_partner.cpp Industries that send their cargo to chosen partners.
 *
 * Every producing industry keeps a short list of partners for each cargo, chosen from the whole map
 * whether or not there is a service. The lists are saved, as they also depend on past populations.
 * The trips themselves work like those of passengers, see town_destination.cpp.
 */

#include "stdafx.h"
#include "industry_partner.h"
#include "cargopacket.h"
#include "cargotype.h"
#include "core/random_func.hpp"
#include "industry.h"
#include "map_func.h"
#include "settings_type.h"
#include "town.h"
#include "town_destination.h"
#include "window_func.h"

#include <algorithm>
#include <map>

#include "safeguards.h"

static constexpr size_t INDUSTRY_PARTNER_NEAREST = 2;       ///< Nearest receivers, always partners.
static constexpr size_t INDUSTRY_PARTNER_FURTHER = 2;       ///< Other receivers, nearer ones more likely.
static constexpr size_t INDUSTRY_PARTNER_TOWNS = 3;         ///< Towns, where the cargo is meant for towns.
static constexpr size_t INDUSTRY_PARTNER_MAX = 12;          ///< Most partners for one cargo, including receivers that would have none.
static constexpr uint32_t INDUSTRY_PARTNER_MIN_POPULATION = 500; ///< Smaller towns rarely accept goods.
static constexpr uint INDUSTRY_PARTNER_REFRESH_MONTHS = 4;  ///< The lists of each cargo are renewed once in this many months.

/**
 * Rank a receiver among the others in a way that looks random, but never changes while the pair exists.
 * @param weight Weight of the receiver by distance.
 * @param from The producing industry.
 * @param to The receiver.
 * @param cargo Cargo type.
 * @return The score, a higher one is chosen first.
 */
uint32_t GetIndustryPartnerScore(uint32_t weight, IndustryID from, IndustryID to, CargoType cargo)
{
	uint32_t hash = from.base() * 0x9E3779B1U ^ to.base() * 0x85EBCA77U ^ static_cast<uint32_t>(cargo) * 0xC2B2AE3DU;
	hash ^= hash >> 15;
	hash *= 0x2C1B3C6DU;
	hash ^= hash >> 12;
	hash *= 0x297A2D39U;
	hash ^= hash >> 15;
	return static_cast<uint32_t>((uint64_t{weight} * ((hash & 0xFFFF) + 1)) >> 16);
}

/** Weight by distance alone. The size of a receiving industry has no meaning for the amount it can take. */
static uint32_t GetPartnerWeight(TileIndex from, TileIndex to)
{
	return GetTownDestinationWeight(1000, DistanceManhattan(from, to), _settings_game.linkgraph.demand_distance);
}

static bool IsTownCargo(CargoType cargo)
{
	const TownAcceptanceEffect effect = CargoSpec::Get(cargo)->town_acceptance_effect;
	return effect == TownAcceptanceEffect::Goods || effect == TownAcceptanceEffect::Food || effect == TownAcceptanceEffect::Water;
}

/**
 * Choose the partners again for all producers of a cargo.
 * @param cargo Cargo type.
 */
void RefreshIndustryPartners(CargoType cargo)
{
	std::vector<Industry *> producers;
	std::vector<Industry *> receivers;
	for (Industry *i : Industry::Iterate()) {
		if (i->IsCargoProduced(cargo)) producers.push_back(i);
		if (i->IsCargoAccepted(cargo)) receivers.push_back(i);
	}
	if (producers.empty()) return;

	/* A receiver that nobody chose would never get anything, so its nearest producer always serves it. */
	std::multimap<IndustryID, Industry *> dependants;
	for (Industry *to : receivers) {
		const Industry *nearest = nullptr;
		uint nearest_distance = UINT_MAX;
		for (const Industry *from : producers) {
			if (from == to) continue;
			const uint distance = DistanceManhattan(from->location.tile, to->location.tile);
			if (distance >= nearest_distance) continue;
			nearest = from;
			nearest_distance = distance;
		}
		if (nearest != nullptr) dependants.emplace(nearest->index, to);
	}

	std::vector<Town *> towns;
	if (IsTownCargo(cargo)) {
		for (Town *t : Town::Iterate()) {
			if (t->cache.population >= INDUSTRY_PARTNER_MIN_POPULATION) towns.push_back(t);
		}
	}

	struct Candidate {
		uint distance;
		uint32_t score;
		Industry *industry;
	};
	std::vector<Candidate> candidates;
	for (Industry *from : producers) {
		std::vector<IndustryPartner> chosen;
		auto choose = [&](const Industry *to) {
			if (chosen.size() >= INDUSTRY_PARTNER_MAX) return;
			const IndustryPartner partner{cargo, to->index, TownID::Invalid(), GetPartnerWeight(from->location.tile, to->location.tile)};
			if (std::ranges::none_of(chosen, [&](const IndustryPartner &p) { return p.IsSamePartner(partner); })) chosen.push_back(partner);
		};

		candidates.clear();
		for (Industry *to : receivers) {
			if (to == from) continue;
			const uint32_t weight = GetPartnerWeight(from->location.tile, to->location.tile);
			candidates.emplace_back(DistanceManhattan(from->location.tile, to->location.tile), GetIndustryPartnerScore(weight, from->index, to->index, cargo), to);
		}
		const size_t nearest = std::min(INDUSTRY_PARTNER_NEAREST, candidates.size());
		std::partial_sort(candidates.begin(), candidates.begin() + nearest, candidates.end(), [](const Candidate &a, const Candidate &b) {
			return std::tie(a.distance, a.industry->index) < std::tie(b.distance, b.industry->index);
		});
		const size_t all = std::min(nearest + INDUSTRY_PARTNER_FURTHER, candidates.size());
		std::partial_sort(candidates.begin() + nearest, candidates.begin() + all, candidates.end(), [](const Candidate &a, const Candidate &b) {
			return std::tie(b.score, a.industry->index) < std::tie(a.score, b.industry->index);
		});
		for (size_t n = 0; n < all; ++n) choose(candidates[n].industry);
		for (auto [it, end] = dependants.equal_range(from->index); it != end; ++it) choose(it->second);

		if (!towns.empty()) {
			auto attraction = [&](const Town *t) {
				return GetTownDestinationWeight(t->cache.population, DistanceManhattan(from->location.tile, t->xy), _settings_game.linkgraph.demand_distance);
			};
			std::vector<std::pair<uint32_t, Town *>> ranked;
			ranked.reserve(towns.size());
			for (Town *t : towns) ranked.emplace_back(attraction(t), t);
			const size_t count = std::min(INDUSTRY_PARTNER_TOWNS, ranked.size());
			std::partial_sort(ranked.begin(), ranked.begin() + count, ranked.end(), [](const auto &a, const auto &b) {
				return std::tie(b.first, a.second->index) < std::tie(a.first, b.second->index);
			});
			for (size_t n = 0; n < count; ++n) {
				chosen.push_back({cargo, IndustryID::Invalid(), ranked[n].second->index, GetPartnerWeight(from->location.tile, ranked[n].second->xy)});
			}
		}

		std::erase_if(from->partners, [cargo](const IndustryPartner &p) { return p.cargo == cargo; });
		from->partners.insert(from->partners.end(), chosen.begin(), chosen.end());
	}
	InvalidateWindowClassesData(WindowClass::IndustryPartners);
}

/**
 * Get the partners of an industry for a cargo. The first time, they are chosen now.
 * @param i The producing industry.
 * @param cargo Cargo type.
 * @return The partners, empty if nobody on the map takes the cargo.
 */
std::vector<IndustryPartner> GetIndustryPartners(Industry *i, CargoType cargo)
{
	auto collect = [&]() {
		std::vector<IndustryPartner> result;
		for (const IndustryPartner &partner : i->partners) {
			if (partner.cargo == cargo) result.push_back(partner);
		}
		return result;
	};
	std::vector<IndustryPartner> result = collect();
	if (result.empty()) {
		RefreshIndustryPartners(cargo);
		result = collect();
	}
	return result;
}

/**
 * Choose the partner for the next cargo.
 * @param partners The partners to choose from.
 * @return The partner, or nullptr if there is none.
 */
const IndustryPartner *PickIndustryPartner(const std::vector<IndustryPartner> &partners)
{
	/* Each weight is at most 16000, so the total fits. */
	uint32_t total = 0;
	for (const IndustryPartner &partner : partners) total += partner.weight;
	if (total == 0) return nullptr;
	uint32_t draw = RandomRange(total);
	for (const IndustryPartner &partner : partners) {
		if (draw < partner.weight) return &partner;
		draw -= partner.weight;
	}
	return nullptr;
}

/**
 * Count cargo of an industry.
 * @param i The producing industry.
 * @param partner Its cargo and receiver.
 * @param production Amount that was meant for the receiver.
 * @param transported Amount that was moved to a station and goes there.
 */
void CountIndustryPartnerCargo(Industry *i, const IndustryPartner &partner, uint production, uint transported)
{
	if (production == 0 && transported == 0) return;
	auto it = std::ranges::find_if(i->partner_stats, [&](const IndustryPartnerStat &stat) {
		return stat.cargo == partner.cargo && stat.industry == partner.industry && stat.town == partner.town;
	});
	if (it == i->partner_stats.end()) it = i->partner_stats.insert(it, IndustryPartnerStat{partner.cargo, partner.industry, partner.town});
	it->current.production += production;
	it->current.transported += transported;
}

/** Start a new month for the counts, and renew the partners for some of the cargoes. */
void IndustryPartnersMonthlyLoop()
{
	const auto &settings = _settings_game.linkgraph;
	for (Industry *i : Industry::Iterate()) {
		for (IndustryPartnerStat &stat : i->partner_stats) {
			stat.last = stat.current;
			stat.current = {};
		}
		std::erase_if(i->partner_stats, [](const IndustryPartnerStat &stat) { return stat.last.production == 0 && stat.last.transported == 0; });
		std::erase_if(i->partners, [&](const IndustryPartner &partner) { return !settings.UsesIndustryPartners(partner.cargo); });
	}
	const uint phase = EconTime::CurMonth() % INDUSTRY_PARTNER_REFRESH_MONTHS;
	for (const CargoSpec *cs : CargoSpec::Iterate()) {
		if (cs->Index() % INDUSTRY_PARTNER_REFRESH_MONTHS == phase && settings.UsesIndustryPartners(cs->Index())) RefreshIndustryPartners(cs->Index());
	}
	InvalidateWindowClassesData(WindowClass::IndustryPartners);
}

/**
 * Forget an industry that is being removed.
 * @param industry The industry.
 */
void RemoveIndustryFromPartners(IndustryID industry)
{
	for (Industry *i : Industry::Iterate()) {
		std::erase_if(i->partners, [industry](const IndustryPartner &partner) { return partner.industry == industry; });
		std::erase_if(i->partner_stats, [industry](const IndustryPartnerStat &stat) { return stat.industry == industry; });
	}
	for (CargoPacket *cp : CargoPacket::Iterate()) {
		if (cp->destination_industry == industry) cp->destination_industry = IndustryID::Invalid();
	}
	InvalidateWindowClassesData(WindowClass::IndustryPartners);
}

/**
 * Forget a town that is being removed.
 * @param town The town.
 */
void RemoveTownFromPartners(TownID town)
{
	for (Industry *i : Industry::Iterate()) {
		std::erase_if(i->partners, [town](const IndustryPartner &partner) { return partner.town == town; });
		std::erase_if(i->partner_stats, [town](const IndustryPartnerStat &stat) { return stat.town == town; });
	}
	InvalidateWindowClassesData(WindowClass::IndustryPartners);
}

/** Does the game hold anything that a savegame without partners can't keep? */
bool IsIndustryPartnerStateInUse()
{
	if (_settings_game.linkgraph.AnyIndustryPartners()) return true;
	for (const Industry *i : Industry::Iterate()) {
		if (!i->partners.empty() || !i->partner_stats.empty()) return true;
	}
	for (const CargoPacket *cp : CargoPacket::Iterate()) {
		if (cp->destination_industry != IndustryID::Invalid()) return true;
	}
	return false;
}
