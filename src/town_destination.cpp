/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file town_destination.cpp Passengers and mail that choose a destination town when they are generated.
 *
 * Every town keeps a short list of other towns its people travel to. The list depends only on
 * populations and distances, not on the transport network, so demand without a service stays visible.
 * A trip is loaded onto the network only when a station serving the destination town can be reached.
 * The trips made are recorded in the link graph, which then plans its flows for exactly those trips.
 */

#include "stdafx.h"
#include "town_destination.h"
#include "cargopacket.h"
#include "core/container_func.hpp"
#include "core/random_func.hpp"
#include "industry.h"
#include "linkgraph/linkgraph.h"
#include "map_func.h"
#include "settings_type.h"
#include "station_base.h"
#include "town.h"
#include "window_func.h"

#include <algorithm>
#include <set>

#include "safeguards.h"

static constexpr size_t TOWN_DESTINATION_ATTRACTIVE = 8;  ///< Towns picked for their size and distance.
static constexpr size_t TOWN_DESTINATION_NEAREST = 3;     ///< Nearest towns, picked whatever their size.
static constexpr size_t TOWN_DESTINATION_MAX = 40;        ///< Most entries a town keeps, including towns that picked this one.
static constexpr uint TOWN_DESTINATION_REFRESH_MONTHS = 4; ///< Each town renews its list once in this many months.
static constexpr uint TOWN_DESTINATION_WALKS = 8;         ///< Attempts to follow the planned flows to the wanted town.

/**
 * How attractive a town is as a destination. Proportional to its population, falling with distance.
 * @param population Population of the destination.
 * @param distance Distance to it in tiles.
 * @param distance_effect The demand distance setting, in percent. Zero ignores distance.
 * @return The weight, at least 1.
 */
uint32_t GetTownDestinationWeight(uint32_t population, uint distance, uint distance_effect)
{
	constexpr uint64_t HALF_DISTANCE = 32; // At 100%, a town this many tiles away counts half.
	const uint64_t weight = uint64_t{population} * 16 * HALF_DISTANCE * 100 / (HALF_DISTANCE * 100 + uint64_t{distance} * distance_effect);
	return ClampTo<uint32_t>(std::max<uint64_t>(weight, 1));
}

static uint32_t GetTownDestinationWeight(const Town *from, const Town *to)
{
	return GetTownDestinationWeight(to->cache.population, DistanceManhattan(from->xy, to->xy), _settings_game.linkgraph.demand_distance);
}

static TownDestination *FindTownDestination(Town *t, TownID destination)
{
	auto it = std::ranges::find(t->destinations, destination, &TownDestination::town);
	return it == t->destinations.end() ? nullptr : &*it;
}

/** Withdraw the choice of a destination, and drop the entry unless that town chose us. */
static void DropTownDestination(Town *t, TownID destination, TownDestinationFlag flag)
{
	TownDestination *entry = FindTownDestination(t, destination);
	if (entry == nullptr) return;
	entry->flags.Reset(flag);
	if (!entry->flags.Any()) t->destinations.erase(t->destinations.begin() + (entry - t->destinations.data()));
}

/**
 * Choose again which towns the people of a town travel to.
 * A chosen town also gets an entry back, so that there are travellers in both directions.
 * @param t The town.
 */
void RefreshTownDestinations(Town *t)
{
	struct Candidate {
		uint32_t weight;
		uint distance;
		Town *town;
	};
	std::vector<Candidate> candidates;
	candidates.reserve(Town::GetNumItems());
	for (Town *other : Town::Iterate()) {
		if (other == t) continue;
		candidates.emplace_back(GetTownDestinationWeight(t, other), DistanceManhattan(t->xy, other->xy), other);
	}

	std::vector<Town *> chosen;
	auto choose = [&](size_t count, auto order) {
		count = std::min(count, candidates.size());
		std::partial_sort(candidates.begin(), candidates.begin() + count, candidates.end(), order);
		for (size_t i = 0; i < count; ++i) include(chosen, candidates[i].town);
	};
	choose(TOWN_DESTINATION_ATTRACTIVE, [](const Candidate &a, const Candidate &b) {
		return std::tie(b.weight, a.town->index) < std::tie(a.weight, b.town->index);
	});
	choose(TOWN_DESTINATION_NEAREST, [](const Candidate &a, const Candidate &b) {
		return std::tie(a.distance, a.town->index) < std::tie(b.distance, b.town->index);
	});

	std::vector<TownID> withdrawn;
	for (const TownDestination &entry : t->destinations) {
		if (!entry.flags.Test(TownDestinationFlag::Chosen)) continue;
		if (std::ranges::none_of(chosen, [&](const Town *c) { return c->index == entry.town; })) withdrawn.push_back(entry.town);
	}
	for (TownID id : withdrawn) {
		DropTownDestination(t, id, TownDestinationFlag::Chosen);
		if (Town *other = Town::GetIfValid(id); other != nullptr) DropTownDestination(other, t->index, TownDestinationFlag::ChosenBack);
	}

	for (Town *other : chosen) {
		TownDestination *entry = FindTownDestination(t, other->index);
		if (entry == nullptr) entry = &t->destinations.emplace_back(other->index);
		entry->flags.Set(TownDestinationFlag::Chosen);

		TownDestination *back = FindTownDestination(other, t->index);
		if (back == nullptr) {
			if (other->destinations.size() >= TOWN_DESTINATION_MAX) continue;
			back = &other->destinations.emplace_back(t->index);
			back->weight = GetTownDestinationWeight(other, t);
		}
		back->flags.Set(TownDestinationFlag::ChosenBack);
	}

	for (TownDestination &entry : t->destinations) {
		entry.weight = GetTownDestinationWeight(t, Town::Get(entry.town));
	}
	InvalidateWindowData(WindowClass::TownDestinations, t->index);
}

/** Start a new month for the counts, and renew the lists of some of the towns. */
void TownDestinationsMonthlyLoop()
{
	const auto &settings = _settings_game.linkgraph;
	const bool in_use = settings.AnyTownDestinations();
	const uint phase = EconTime::CurMonth() % TOWN_DESTINATION_REFRESH_MONTHS;
	for (Town *t : Town::Iterate()) {
		for (TownDestinationStat &stat : t->destination_stats) {
			stat.last = stat.current;
			stat.current = {};
		}
		std::erase_if(t->destination_stats, [](const TownDestinationStat &stat) { return stat.last.production == 0; });
		if (in_use && t->index.base() % TOWN_DESTINATION_REFRESH_MONTHS == phase) RefreshTownDestinations(t);
	}
	InvalidateWindowClassesData(WindowClass::TownDestinations);
}

/**
 * Forget a town that is being removed.
 * @param town The town.
 */
void RemoveTownFromDestinations(TownID town)
{
	for (Town *t : Town::Iterate()) {
		std::erase_if(t->destinations, [town](const TownDestination &entry) { return entry.town == town; });
		std::erase_if(t->destination_stats, [town](const TownDestinationStat &stat) { return stat.town == town; });
	}
	for (CargoPacket *cp : CargoPacket::Iterate()) {
		if (cp->destination_town == town) cp->destination_town = TownID::Invalid();
	}
}

/**
 * Choose the town the next travellers go to. A quarter of them stay in their own town.
 * @param t The town they come from.
 * @return The destination.
 */
TownID PickTownDestination(Town *t)
{
	/* Entries that only other towns made are not a list of its own. */
	if (std::ranges::none_of(t->destinations, [](const TownDestination &entry) { return entry.flags.Test(TownDestinationFlag::Chosen); })) RefreshTownDestinations(t);

	uint64_t total = 0;
	for (const TownDestination &entry : t->destinations) total += entry.weight;
	/* Keep the range within the generator's 32 bits. */
	uint shift = 0;
	while ((total >> shift) > UINT32_MAX / 2) ++shift;
	const uint32_t others = static_cast<uint32_t>(total >> shift);
	const uint32_t local = std::max<uint32_t>(others / 3, 1);
	const uint32_t draw = RandomRange(others + local);
	if (draw >= others) return t->index;

	uint64_t left = uint64_t{draw} << shift;
	for (const TownDestination &entry : t->destinations) {
		if (left < entry.weight) return entry.town;
		left -= entry.weight;
	}
	return t->index;
}

/**
 * Count cargo towards a destination.
 * @param t Town the cargo comes from.
 * @param destination Town it wants to go to.
 * @param cargo Cargo type.
 * @param production Amount that wanted to travel.
 * @param transported Amount that was moved to a station.
 */
void CountTownDestinationCargo(Town *t, TownID destination, CargoType cargo, uint production, uint transported)
{
	auto it = std::ranges::find_if(t->destination_stats, [&](const TownDestinationStat &stat) { return stat.town == destination && stat.cargo == cargo; });
	if (it == t->destination_stats.end()) it = t->destination_stats.emplace(t->destination_stats.end(), destination, cargo);
	it->current.production += production;
	it->current.transported += transported;
}

/**
 * The town whose people travel when cargo appears at a source.
 * @param source The source.
 * @param st A station receiving the cargo, for sources without a town of their own. May be nullptr.
 * @return The town, or nullptr if there is none.
 */
Town *GetCargoTripOrigin(Source source, const Station *st)
{
	if (source.IsValid()) {
		if (source.type == SourceType::Town) return Town::GetIfValid(source.ToTownID());
		if (source.type == SourceType::Industry) {
			const Industry *i = Industry::GetIfValid(source.ToIndustryID());
			if (i != nullptr) return i->town;
		}
	}
	return st == nullptr ? nullptr : st->town;
}

/** Can cargo from a station end its trip at another one, as far as the shape of the network tells? */
static bool IsCargoTripStation(const Station &from, const Station &to, CargoType cargo)
{
	if (&from == &to) return false;
	const GoodsEntry &origin = from.goods[cargo];
	const GoodsEntry &ge = to.goods[cargo];
	if (origin.link_graph == LinkGraphID::Invalid() || ge.link_graph != origin.link_graph) return false;
	if (!ge.status.Test(GoodsEntry::State::Acceptance)) return false;
	return LinkGraph::Get(origin.link_graph)->AreConnected(origin.node, ge.node);
}

/** Where does a packet want to go, apart from the station it chose? */
CargoTripTarget GetCargoTripTarget(const CargoPacket &packet)
{
	CargoTripTarget target;
	if (Industry::IsValidID(packet.destination_industry)) {
		target.industry = packet.destination_industry;
	} else if (Town::IsValidID(packet.destination_town)) {
		target.town = packet.destination_town;
	}
	return target;
}

static const StationList *GetStationsNearTarget(const CargoTripTarget &target)
{
	if (const Industry *i = Industry::GetIfValid(target.industry); i != nullptr) return &i->stations_near;
	if (const Town *t = Town::GetIfValid(target.town); t != nullptr) return &t->stations_near;
	return nullptr;
}

/** Call a function for every station where a trip could end, until it returns true. */
template <typename F>
static bool ForCargoTripStations(const Station &from, CargoType cargo, const CargoTripTarget &target, F func)
{
	const LinkGraphID graph = from.goods[cargo].link_graph;
	if (graph == LinkGraphID::Invalid()) return false;
	if (target.external) {
		for (StationID id : LinkGraph::Get(graph)->GetExternalMarkets()) {
			const Station *st = Station::Get(id);
			if (IsCargoTripStation(from, *st, cargo) && func(*st)) return true;
		}
		return false;
	}
	const StationList *near = GetStationsNearTarget(target);
	if (near == nullptr) return false;
	for (const Station *st : *near) {
		if (!st->IsExternalMarket() && IsCargoTripStation(from, *st, cargo) && func(*st)) return true;
	}
	return false;
}

/**
 * Is there a station from which a trip to the target can be completed?
 * @param from Station where the cargo would start.
 * @param cargo Cargo type.
 * @param target Where it wants to go.
 */
bool CanStartCargoTrip(const Station &from, CargoType cargo, const CargoTripTarget &target)
{
	return ForCargoTripStations(from, cargo, target, [](const Station &) { return true; });
}

static bool IsUsableLink(const LinkGraph &lg, NodeID from, NodeID to)
{
	return lg.GetConstEdge(from, to).LastUnrestrictedUpdate() != EconTime::INVALID_DATE;
}

/**
 * Find the next stop of a trip with the fewest stops.
 * The planned flows are preferred. Links are used where there is no plan yet, such as on a new line.
 * @param from Station where the cargo is.
 * @param origin Station where its trip started.
 * @param destination Station where it ends.
 * @param cargo Cargo type.
 * @return The next stop, or StationID::Invalid() if there is no way.
 */
StationID FindCargoTripHop(StationID from, StationID origin, StationID destination, CargoType cargo)
{
	if (from == destination) return StationID::Invalid();
	{
		std::vector<std::pair<StationID, StationID>> queue{{from, from}};
		std::set<StationID> seen{from};
		for (size_t i = 0; i < queue.size(); ++i) {
			const auto [station, first] = queue[i];
			const auto &flows = Station::Get(station)->goods[cargo].ConstFlows();
			const auto flow = flows.find(origin);
			if (flow == flows.end()) continue;
			for (const auto &share : *flow) {
				if (share.first > flow->GetUnrestricted()) break;
				const StationID via = share.second;
				if (!Station::IsValidID(via) || !seen.insert(via).second) continue;
				const StationID hop = i == 0 ? via : first;
				if (via == destination) return hop;
				queue.emplace_back(via, hop);
			}
		}
	}

	const GoodsEntry &start = Station::Get(from)->goods[cargo];
	const GoodsEntry &end = Station::Get(destination)->goods[cargo];
	if (start.link_graph == LinkGraphID::Invalid() || start.link_graph != end.link_graph) return StationID::Invalid();
	const LinkGraph &lg = *LinkGraph::Get(start.link_graph);
	std::vector<std::pair<NodeID, NodeID>> queue{{start.node, start.node}};
	std::vector<bool> seen(lg.Size());
	seen[start.node] = true;
	NodeID found = INVALID_NODE;
	for (size_t i = 0; i < queue.size() && found == INVALID_NODE; ++i) {
		const auto [node, first] = queue[i];
		lg.IterateEdgesFromNode(node, [&](NodeID, NodeID to, LinkGraph::ConstEdge edge) {
			if (found != INVALID_NODE || seen[to] || edge.LastUnrestrictedUpdate() == EconTime::INVALID_DATE) return;
			seen[to] = true;
			const NodeID hop = i == 0 ? to : first;
			if (to == end.node) found = hop;
			queue.emplace_back(to, hop);
		});
	}
	return found == INVALID_NODE ? StationID::Invalid() : lg[found].Station();
}

/** Follow the planned flows once, from a station to wherever they end. */
static CargoTripStation FollowPlannedFlows(const Station &from, StationID origin, CargoType cargo)
{
	CargoTripStation result;
	std::vector<StationID> visited{from.index};
	const Station *at = &from;
	for (;;) {
		const auto &flows = at->goods[cargo].ConstFlows();
		const auto flow = flows.find(origin);
		if (flow == flows.end() || flow->IsInvalid() || flow->GetUnrestricted() == 0) return {};
		const StationID via = flow->GetVia();
		if (via == at->index) {
			if (at == &from) return {};
			result.station = via;
			return result;
		}
		if (!Station::IsValidID(via) || std::ranges::find(visited, via) != visited.end()) return {};
		if (at == &from) result.next_hop = via;
		visited.push_back(via);
		at = Station::Get(via);
	}
}

/**
 * Choose the station where a trip ends, and its next stop.
 * @param from Station where the cargo is.
 * @param origin Station where its trip started.
 * @param cargo Cargo type.
 * @param target Where it wants to go.
 * @return The choice, invalid if the target can't be reached.
 */
CargoTripStation PickCargoTripStation(const Station &from, StationID origin, CargoType cargo, const CargoTripTarget &target)
{
	std::vector<const Station *> stations;
	ForCargoTripStations(from, cargo, target, [&](const Station &st) {
		stations.push_back(&st);
		return false;
	});
	if (stations.empty()) return {};

	/* The flows know how to share parallel lines by their capacity. Follow them where they lead to the target. */
	const auto &flows = from.goods[cargo].ConstFlows();
	if (flows.find(origin) != flows.end()) {
		for (uint i = 0; i < TOWN_DESTINATION_WALKS; ++i) {
			const CargoTripStation trip = FollowPlannedFlows(from, origin, cargo);
			if (trip.IsValid() && std::ranges::any_of(stations, [&](const Station *st) { return st->index == trip.station; })) return trip;
		}
	}

	const LinkGraph &lg = *LinkGraph::Get(from.goods[cargo].link_graph);
	auto weight = [&](const Station *st) { return std::max<uint>(lg[st->goods[cargo].node].Demand(), 1); };
	while (!stations.empty()) {
		uint total = 0;
		for (const Station *st : stations) total += weight(st);
		uint draw = RandomRange(total);
		auto it = stations.begin();
		while (draw >= weight(*it)) {
			draw -= weight(*it);
			++it;
		}
		const StationID hop = FindCargoTripHop(from.index, origin, (*it)->index, cargo);
		if (hop != StationID::Invalid()) return {(*it)->index, hop};
		stations.erase(it); // Connected, but only in the other direction.
	}
	return {};
}

/**
 * Can waiting cargo still complete its trip with the next stop it has?
 * @param from Station where the cargo waits.
 * @param next_hop Its next stop.
 * @param destination Station where its trip ends.
 * @param cargo Cargo type.
 */
bool IsCargoTripPossible(const Station &from, StationID next_hop, StationID destination, CargoType cargo)
{
	const Station *to = Station::GetIfValid(destination);
	const Station *via = Station::GetIfValid(next_hop);
	if (to == nullptr || via == nullptr || !IsCargoTripStation(from, *to, cargo)) return false;
	const GoodsEntry &ge = from.goods[cargo];
	return via->goods[cargo].link_graph == ge.link_graph && IsUsableLink(*LinkGraph::Get(ge.link_graph), ge.node, via->goods[cargo].node);
}

/**
 * Cargo in a vehicle reached a station, but its own destination station is gone or stopped accepting it.
 * Choose another station of the same town or industry.
 * @param packet The cargo.
 * @param station Station the vehicle is at.
 * @param accepted Whether this station accepts the cargo.
 * @param cargo Cargo type.
 * @return Whether the destination was changed.
 */
bool AssignArrivedCargoTrip(CargoPacket &packet, const Station &station, bool accepted, CargoType cargo)
{
	if (!_settings_game.linkgraph.ChoosesTrips(cargo) || packet.HasThroughFare()) return false;
	const CargoTripTarget target = GetCargoTripTarget(packet);
	const StationList *near = GetStationsNearTarget(target);
	if (near == nullptr) return false;
	if (packet.passenger_destination == station.index ? accepted : packet.passenger_destination != StationID::Invalid()) return false;

	if (accepted && std::ranges::find(*near, &station) != near->end()) {
		packet.passenger_destination = station.index;
		return true;
	}
	const CargoTripStation trip = PickCargoTripStation(station, packet.GetFirstStation(), cargo, target);
	packet.passenger_destination = trip.station;
	return true;
}

/**
 * Does the game hold anything that a savegame without this feature can't keep?
 * A joining client must get the same state as the server, so this looks at the state and not at the settings alone.
 */
bool IsTownDestinationStateInUse()
{
	if (_settings_game.linkgraph.AnyTownDestinations()) return true;
	for (const Town *t : Town::Iterate()) {
		if (!t->destinations.empty() || !t->destination_stats.empty()) return true;
	}
	for (const LinkGraph *lg : LinkGraph::Iterate()) {
		if (!lg->GetTrips().empty()) return true;
	}
	for (const CargoPacket *cp : CargoPacket::Iterate()) {
		if (cp->destination_town != TownID::Invalid()) return true;
	}
	return false;
}
