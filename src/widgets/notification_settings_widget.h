/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file notification_settings_widget.h Types related to the notification settings widgets. */

#ifndef WIDGETS_NOTIFICATION_SETTINGS_WIDGET_H
#define WIDGETS_NOTIFICATION_SETTINGS_WIDGET_H

/** Widgets of the #NotificationSettingsWindow class. */
enum NotificationSettingsWidgets : WidgetID {
	WID_NTS_LIST, ///< List of notifications.
	WID_NTS_SCROLLBAR, ///< Scrollbar of the list.
	WID_NTS_DROPDOWN, ///< Dropdown to choose the value of a setting, not an actual widget.
};

#endif /* WIDGETS_NOTIFICATION_SETTINGS_WIDGET_H */
