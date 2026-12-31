/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file script_townlist.cpp Implementation of ScriptTownList and friends. */

#include "../../stdafx.h"
#include "script_townlist.hpp"
#include "../../industry.h"
#include "../../town.h"

#include "../../safeguards.h"

ScriptTownList::ScriptTownList(HSQUIRRELVM vm)
{
	ScriptList::FillList<Town>(vm, this);
}

ScriptTownEffectList::ScriptTownEffectList()
{
	for (TownAcceptanceEffect i : EnumRange(TownAcceptanceEffect::End)) {
		this->AddItem(to_underlying(i));
	}
}

/* These lists only show what the game has chosen: choosing here would change the game state outside of a command. */

ScriptTownList_Destination::ScriptTownList_Destination(TownID town_id)
{
	const Town *t = ::Town::GetIfValid(town_id);
	if (t == nullptr) return;
	for (const TownDestination &destination : t->destinations) {
		const Town *other = ::Town::GetIfValid(destination.town);
		if (other != nullptr) this->AddItem(other->index.base(), other->cache.population);
	}
}

ScriptTownList_Partner::ScriptTownList_Partner(IndustryID industry_id, CargoType cargo_type)
{
	const Industry *i = ::Industry::GetIfValid(industry_id);
	if (i == nullptr) return;
	for (const IndustryPartner &partner : i->partners) {
		if (partner.cargo == cargo_type && ::Town::IsValidID(partner.town)) this->AddItem(partner.town.base(), partner.weight);
	}
}
