/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file script_industrylist.cpp Implementation of ScriptIndustryList and friends. */

#include "../../stdafx.h"
#include "script_industrylist.hpp"
#include "../../industry.h"

#include "../../safeguards.h"

ScriptIndustryList::ScriptIndustryList(HSQUIRRELVM vm)
{
	ScriptList::FillList<Industry>(vm, this);
}

ScriptIndustryList_CargoAccepting::ScriptIndustryList_CargoAccepting(CargoType cargo_type)
{
	ScriptList::FillList<Industry>(this,
		[cargo_type](const Industry *i) { return i->IsCargoAccepted(cargo_type); }
	);
}

ScriptIndustryList_CargoProducing::ScriptIndustryList_CargoProducing(CargoType cargo_type)
{
	ScriptList::FillList<Industry>(this,
		[cargo_type](const Industry *i) { return i->IsCargoProduced(cargo_type); }
	);
}

ScriptIndustryList_Partner::ScriptIndustryList_Partner(IndustryID industry_id, CargoType cargo_type)
{
	const Industry *i = ::Industry::GetIfValid(industry_id);
	if (i == nullptr) return;
	/* Only show what the game has chosen: choosing here would change the game state outside of a command. */
	for (const IndustryPartner &partner : i->partners) {
		if (partner.cargo == cargo_type && ::Industry::IsValidID(partner.industry)) this->AddItem(partner.industry.base(), partner.weight);
	}
}
