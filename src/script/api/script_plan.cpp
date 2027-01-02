/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file script_plan.cpp Implementation of ScriptPlan. */

#include "../../stdafx.h"
#include "script_plan.hpp"
#include "script_error.hpp"
#include "../../company_base.h"
#include "../../plans_base.h"

#include "../../safeguards.h"

/**
 * Get a line of a plan.
 * @param plan_id The plan, which has to be valid.
 * @param line The index of the line.
 * @return The line, or \c nullptr when there is no such line.
 */
static const PlanLine *GetPlanLine(PlanID plan_id, SQInteger line)
{
	const Plan *plan = ::Plan::Get(plan_id);
	return line >= 0 && static_cast<size_t>(line) < plan->lines.size() ? &plan->lines[line] : nullptr;
}

/* static */ bool ScriptPlan::IsValidPlan(PlanID plan_id)
{
	const Plan *plan = ::Plan::GetIfValid(plan_id);
	return plan != nullptr && (plan->visible_by_all || plan->owner == ScriptObject::GetCompany());
}

/* static */ std::optional<std::string> ScriptPlan::GetName(PlanID plan_id)
{
	if (!IsValidPlan(plan_id)) return std::nullopt;
	return ::Plan::Get(plan_id)->name;
}

/* static */ ScriptCompany::CompanyID ScriptPlan::GetOwner(PlanID plan_id)
{
	if (!IsValidPlan(plan_id)) return ScriptCompany::COMPANY_INVALID;

	const Owner owner = ::Plan::Get(plan_id)->owner;
	return ::Company::IsValidID(owner) ? ScriptCompany::ToScriptCompanyID(owner) : ScriptCompany::COMPANY_INVALID;
}

/* static */ SQInteger ScriptPlan::GetLineCount(PlanID plan_id)
{
	if (!IsValidPlan(plan_id)) return -1;
	return ::Plan::Get(plan_id)->lines.size();
}

/* static */ SQInteger ScriptPlan::GetLineLength(PlanID plan_id, SQInteger line)
{
	if (!IsValidPlan(plan_id)) return -1;
	const PlanLine *l = GetPlanLine(plan_id, line);
	return l == nullptr ? -1 : l->tiles.size();
}

/* static */ TileIndex ScriptPlan::GetLineTile(PlanID plan_id, SQInteger line, SQInteger point)
{
	if (!IsValidPlan(plan_id)) return INVALID_TILE;
	const PlanLine *l = GetPlanLine(plan_id, line);
	if (l == nullptr || point < 0 || static_cast<size_t>(point) >= l->tiles.size()) return INVALID_TILE;
	return l->tiles[point];
}
