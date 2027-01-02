/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/**
 * @file settings_preset.h Presets that bundle game options, AI and NewGRF configuration for new games.
 *
 * A preset is an ini file in the "preset" directory, using the same groups as openttd.cfg:
 *  - [preset]      name, description and (for shipped presets) readonly.
 *  - [ai_players]  as in openttd.cfg.
 *  - [ai_content]  maps the AI names above to their content ID (8 hex digits), needed to download them.
 *  - [newgrf]      as in openttd.cfg; "<grfid>|<name>" (without MD5 checksum) means the newest version.
 *  - [newgrf_content] maps GRF IDs to names, to have a name to show for NewGRFs that are not available.
 *  - other groups  settings as in openttd.cfg. Settings which are not listed remain unchanged.
 */

#ifndef SETTINGS_PRESET_H
#define SETTINGS_PRESET_H

#include "core/enum_type.hpp"
#include "network/core/tcp_content_type.h"
#include "string_type.h"

struct Window;

/** The independently applicable parts of a preset. */
enum class SettingsPresetPart : uint8_t {
	Settings, ///< Game options.
	Ai, ///< AI players and the settings about them.
	NewGRF, ///< List of active NewGRFs.
};
using SettingsPresetParts = EnumBitSet<SettingsPresetPart, uint8_t>;

static constexpr SettingsPresetParts SETTINGS_PRESET_PARTS_ALL{SettingsPresetPart::Settings, SettingsPresetPart::Ai, SettingsPresetPart::NewGRF};

/** Downloadable content used by a preset. */
struct SettingsPresetContent {
	ContentType type = ContentType::Invalid; ///< Either ContentType::Ai or ContentType::NewGRF.
	uint32_t unique_id = 0; ///< ID as used by the content server; 0 when unknown, i.e. it can not be downloaded.
	std::optional<MD5Hash> md5sum; ///< The exact version that is wanted, or \c std::nullopt for any version.
	std::string name; ///< Name to show to the user.
	bool present = false; ///< The wanted version is available locally.
	bool usable = false; ///< Some version is available locally.
};

/** Summary of a preset file. */
struct SettingsPresetInfo {
	std::string filename; ///< Full path of the file.
	std::string name; ///< Name to show to the user.
	std::string description; ///< Description to show to the user.
	bool readonly = false; ///< Shipped with the game, may not be overwritten or deleted.
	SettingsPresetParts parts{}; ///< The parts that are in the file.
};

std::vector<SettingsPresetInfo> GetSettingsPresetList();
std::vector<SettingsPresetContent> GetSettingsPresetContent(const std::string &filename, SettingsPresetParts parts);
std::string GetSettingsPresetFilename(std::string_view name);
bool SaveSettingsPreset(const std::string &filename, std::string_view name, std::string_view description);
StringList ApplySettingsPreset(const std::string &filename, SettingsPresetParts parts);

void ShowSettingsPresetWindow(Window *parent);

#endif /* SETTINGS_PRESET_H */
