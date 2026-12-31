/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file town_destination.h Passengers and mail that choose a destination town when they are generated. */

#ifndef TOWN_DESTINATION_H
#define TOWN_DESTINATION_H

#include "cargo_type.h"
#include "industry_type.h"
#include "source_type.h"
#include "station_type.h"
#include "town_type.h"
#include "window_type.h"

struct Town;
struct Station;
struct CargoPacket;

/** Where newly generated cargo wants to go. */
struct CargoTripTarget {
	TownID town = TownID::Invalid(); ///< Destination town.
	bool external = false;           ///< Going to a city beyond the map edge instead of a town.
	IndustryID industry = IndustryID::Invalid(); ///< Going to an industry instead of a town.

	/** Is it a town or an industry on the map? */
	bool IsPlace() const { return this->town != TownID::Invalid() || this->industry != IndustryID::Invalid(); }
};

/** The station chosen for a trip, and the first stop on the way there. */
struct CargoTripStation {
	StationID station = StationID::Invalid();
	StationID next_hop = StationID::Invalid();

	bool IsValid() const { return this->station != StationID::Invalid(); }
};

uint32_t GetTownDestinationWeight(uint32_t population, uint distance, uint distance_effect);

void RefreshTownDestinations(Town *t);
void TownDestinationsMonthlyLoop();
void RemoveTownFromDestinations(TownID town);
TownID PickTownDestination(Town *t);
void CountTownDestinationCargo(Town *t, TownID destination, CargoType cargo, uint production, uint transported);

CargoTripTarget GetCargoTripTarget(const CargoPacket &packet);
Town *GetCargoTripOrigin(Source source, const Station *st);
bool CanStartCargoTrip(const Station &from, CargoType cargo, const CargoTripTarget &target);
CargoTripStation PickCargoTripStation(const Station &from, StationID origin, CargoType cargo, const CargoTripTarget &target);
StationID FindCargoTripHop(StationID from, StationID origin, StationID destination, CargoType cargo);
bool IsCargoTripPossible(const Station &from, StationID next_hop, StationID destination, CargoType cargo);
bool AssignArrivedCargoTrip(CargoPacket &packet, const Station &station, bool accepted, CargoType cargo);

bool IsTownDestinationStateInUse();
void ShowTownDestinationsWindow(WindowNumber town);

#endif /* TOWN_DESTINATION_H */
