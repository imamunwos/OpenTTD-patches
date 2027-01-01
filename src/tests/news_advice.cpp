/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file news_advice.cpp Test that vehicle advice that is turned off does not get into the news. */

#include "../stdafx.h"

#include "../3rdparty/catch2/catch.hpp"

#include "../core/backup_type.hpp"
#include "../news_func.h"
#include "../news_gui.h"
#include "../openttd.h"
#include "../settings_type.h"
#include "../strings_func.h"

#include "../table/strings.h"

#include "../safeguards.h"

/**
 * Add advice, and count the news.
 * @param advice_type The type of the advice.
 * @return The number of news items.
 */
static size_t CountNewsAfterAdvice(AdviceType advice_type)
{
	InitNewsItemStructs();
	AddNewsItem(GetEncodedString(STR_EMPTY), NewsType::Advice, NewsStyle::Small, {}, {}, {}, nullptr, advice_type);
	const size_t count = GetNews().size();
	InitNewsItemStructs();
	return count;
}

TEST_CASE("Vehicle advice - only the types that are turned on are added")
{
	AutoRestoreBackup game_mode(_game_mode, GameMode::Normal);

	static const std::pair<AdviceType, bool GUISettings::*> SETTINGS[] = {
		{AdviceType::AircraftDestinationTooFar, &GUISettings::aircraft_range_warn},
		{AdviceType::AutorenewFailed, &GUISettings::autorenew_failed_warn},
		{AdviceType::RefitFailed, &GUISettings::refit_failed_warn},
		{AdviceType::VehicleWaiting, &GUISettings::depot_wait_warn},
	};

	for (auto [advice_type, setting] : SETTINGS) {
		AutoRestoreBackup backup(_settings_client.gui.*setting, true);
		CHECK(CountNewsAfterAdvice(advice_type) == 1);
		_settings_client.gui.*setting = false;
		CHECK(CountNewsAfterAdvice(advice_type) == 0);
		/* Other advice is not affected. */
		CHECK(CountNewsAfterAdvice(AdviceType::Invalid) == 1);
		CHECK(CountNewsAfterAdvice(AdviceType::TrainStuck) == 1);
	}
}
