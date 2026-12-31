/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file industry_partner.h Industries that send their cargo to chosen partners. */

#ifndef INDUSTRY_PARTNER_H
#define INDUSTRY_PARTNER_H

#include "cargo_type.h"
#include "industry_type.h"
#include "town_type.h"
#include "window_type.h"

#include <vector>

struct Industry;

/** One industry or town that receives a cargo of an industry. */
struct IndustryPartner {
	CargoType cargo = INVALID_CARGO;
	IndustryID industry = IndustryID::Invalid(); ///< The receiving industry, or invalid if it is a town.
	TownID town = TownID::Invalid();             ///< The receiving town, or invalid if it is an industry.
	uint32_t weight = 1;                         ///< Share of the cargo, relative to the other partners.

	bool IsSamePartner(const IndustryPartner &other) const { return this->cargo == other.cargo && this->industry == other.industry && this->town == other.town; }
};

/** Cargo meant for one partner. Neither an industry nor a town means cargo that went to others. */
struct IndustryPartnerStat {
	struct Amount {
		uint32_t production = 0;  ///< Amount that was meant for the partner.
		uint32_t transported = 0; ///< Amount that was moved to a station and is on its way there.
	};
	CargoType cargo = INVALID_CARGO;
	IndustryID industry = IndustryID::Invalid();
	TownID town = TownID::Invalid();
	Amount current{}; ///< This month.
	Amount last{};    ///< Last month.
};

uint32_t GetIndustryPartnerScore(uint32_t weight, IndustryID from, IndustryID to, CargoType cargo);

void RefreshIndustryPartners(CargoType cargo);
std::vector<IndustryPartner> GetIndustryPartners(Industry *i, CargoType cargo);
const IndustryPartner *PickIndustryPartner(const std::vector<IndustryPartner> &partners);
void CountIndustryPartnerCargo(Industry *i, const IndustryPartner &partner, uint production, uint transported);

void IndustryPartnersMonthlyLoop();
void RemoveIndustryFromPartners(IndustryID industry);
void RemoveTownFromPartners(TownID town);
bool IsIndustryPartnerStateInUse();

void ShowIndustryPartnersWindow(WindowNumber industry);

#endif /* INDUSTRY_PARTNER_H */
