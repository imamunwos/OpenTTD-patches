/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file script_planlist.hpp List all the plans that are visible to you. */

#ifndef SCRIPT_PLANLIST_HPP
#define SCRIPT_PLANLIST_HPP

#include "script_list.hpp"

/**
 * Create a list of the plans that are visible to you.
 * @api ai game
 * @ingroup ScriptList
 */
class ScriptPlanList : public ScriptList {
public:
	ScriptPlanList();
};

#endif /* SCRIPT_PLANLIST_HPP */
