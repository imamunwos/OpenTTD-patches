/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file script_plan.hpp Everything to query plans. */

#ifndef SCRIPT_PLAN_HPP
#define SCRIPT_PLAN_HPP

#include "script_company.hpp"
#include "../../plans_type.h"
#include <optional>

/**
 * Class that handles all plan related functions.
 *
 * A plan is a drawing on the map, made of lines. Scripts can only see plans that are visible to all companies,
 * and the plans of their own company.
 * @api ai game
 */
class ScriptPlan : public ScriptObject {
public:
	/**
	 * Checks whether the given plan index is valid, and the plan is visible to you.
	 * @param plan_id The index to check.
	 * @return True if and only if the plan is valid.
	 */
	static bool IsValidPlan(PlanID plan_id);

	/**
	 * Get the name of a plan.
	 * @param plan_id The plan to get the name of.
	 * @pre IsValidPlan(plan_id).
	 * @return The name of the plan, which is empty when it has not been given one.
	 */
	static std::optional<std::string> GetName(PlanID plan_id);

	/**
	 * Get the company that owns a plan.
	 * @param plan_id The plan to get the owner of.
	 * @pre IsValidPlan(plan_id).
	 * @return The company, or ScriptCompany::COMPANY_INVALID when the plan belongs to no company,
	 *  such as the real railways that were drawn when the map was made.
	 */
	static ScriptCompany::CompanyID GetOwner(PlanID plan_id);

	/**
	 * Get the number of lines of a plan.
	 * @param plan_id The plan to get the number of lines of.
	 * @pre IsValidPlan(plan_id).
	 * @return The number of lines, or -1 when the plan is not valid.
	 */
	static SQInteger GetLineCount(PlanID plan_id);

	/**
	 * Get the number of points of a line of a plan.
	 * @param plan_id The plan the line is of.
	 * @param line The line, from 0 to GetLineCount(plan_id) - 1.
	 * @pre IsValidPlan(plan_id).
	 * @pre line >= 0 && line < GetLineCount(plan_id).
	 * @return The number of points, or -1 when there is no such line.
	 */
	static SQInteger GetLineLength(PlanID plan_id, SQInteger line);

	/**
	 * Get a point of a line of a plan. The line goes straight from each point to the next one,
	 * so points that follow each other can be far apart.
	 * @param plan_id The plan the line is of.
	 * @param line The line, from 0 to GetLineCount(plan_id) - 1.
	 * @param point The point, from 0 to GetLineLength(plan_id, line) - 1.
	 * @pre IsValidPlan(plan_id).
	 * @pre line >= 0 && line < GetLineCount(plan_id).
	 * @pre point >= 0 && point < GetLineLength(plan_id, line).
	 * @return The tile of the point, or ScriptMap::TILE_INVALID when there is no such point.
	 */
	static TileIndex GetLineTile(PlanID plan_id, SQInteger line, SQInteger point);
};

#endif /* SCRIPT_PLAN_HPP */
