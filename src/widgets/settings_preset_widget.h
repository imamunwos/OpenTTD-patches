/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file settings_preset_widget.h Types related to the settings preset widgets. */

#ifndef WIDGETS_SETTINGS_PRESET_WIDGET_H
#define WIDGETS_SETTINGS_PRESET_WIDGET_H

/** Widgets of the #SettingsPresetWindow class. */
enum SettingsPresetWidgets : WidgetID {
	WID_SPR_LIST,              ///< List of presets.
	WID_SPR_LIST_SCROLLBAR,    ///< Scrollbar of the list of presets.
	WID_SPR_DESCRIPTION,       ///< Description of the selected preset.
	WID_SPR_PART_SETTINGS,     ///< Toggle applying the game options.
	WID_SPR_PART_AI,           ///< Toggle applying the AI configuration.
	WID_SPR_PART_NEWGRF,       ///< Toggle applying the NewGRF configuration.
	WID_SPR_CONTENT,           ///< List of content used by the selected preset.
	WID_SPR_CONTENT_SCROLLBAR, ///< Scrollbar of the list of content.
	WID_SPR_APPLY,             ///< Apply the selected preset.
	WID_SPR_SAVE,              ///< Save the current configuration as preset.
	WID_SPR_DELETE,            ///< Delete the selected preset.
};

/** Widgets of the #SettingsPresetQueryWindow class. */
enum SettingsPresetQueryWidgets : WidgetID {
	WID_SPQ_TEXT,   ///< Status text.
	WID_SPQ_CANCEL, ///< Cancel button.
};

#endif /* WIDGETS_SETTINGS_PRESET_WIDGET_H */
