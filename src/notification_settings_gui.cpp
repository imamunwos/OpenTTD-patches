/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file notification_settings_gui.cpp Window to choose which notifications are shown. */

#include "stdafx.h"
#include "core/geometry_func.hpp"
#include "dropdown_func.h"
#include "dropdown_type.h"
#include "gfx_func.h"
#include "news_gui.h"
#include "settings_gui.h"
#include "settings_internal.h"
#include "settings_type.h"
#include "sound_func.h"
#include "strings_func.h"
#include "widget_style.h"
#include "window_func.h"
#include "window_gui.h"
#include "zoom_func.h"

#include "widgets/notification_settings_widget.h"

#include "table/strings.h"

#include "safeguards.h"

/** A group of notifications. */
struct NotificationGroup {
	StringID title; ///< Title of the group.
	std::initializer_list<std::string_view> settings; ///< Names of the settings, for all of which 0 means to show nothing.
};

static constexpr std::string_view VEHICLE_ADVICE_SETTING = "news_display.advice"; ///< Setting that also applies to all others of its group.

/** The notifications, all client settings. */
static const NotificationGroup _notification_groups[] = {
	{STR_NOTIFICATION_SETTINGS_GROUP_BUSINESS, {
		"gui.show_finances",
		"news_display.company_info",
		"news_display.economy",
		"news_display.subsidies",
	}},
	{STR_NOTIFICATION_SETTINGS_GROUP_NEWS, {
		"news_display.new_vehicles",
		"gui.engine_preview_offer",
		"news_display.accident",
		"news_display.accident_other",
		"news_display.arrival_player",
		"news_display.arrival_other",
		"news_display.acceptance",
		"news_display.cargo_flow",
		"news_display.open",
		"news_display.close",
		"news_display.production_player",
		"news_display.production_other",
		"news_display.production_nobody",
		"news_display.general",
	}},
	{STR_NOTIFICATION_SETTINGS_GROUP_VEHICLES, {
		VEHICLE_ADVICE_SETTING,
		"gui.vehicle_income_warn",
		"gui.old_vehicle_warn",
		"gui.lost_vehicle_warn",
		"gui.stuck_train_warn",
		"gui.restriction_wait_vehicle_warn",
		"gui.order_review_system",
		"gui.no_depot_order_warn",
		"gui.autorenew_failed_warn",
		"gui.refit_failed_warn",
		"gui.depot_wait_warn",
		"gui.aircraft_range_warn",
	}},
};

static constexpr std::initializer_list<NWidgetPart> _nested_notification_settings_widgets = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Mauve),
		NWidget(WWT_CAPTION, Colours::Mauve), SetStringTip(STR_NOTIFICATION_SETTINGS_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
		NWidget(WWT_DEFSIZEBOX, Colours::Mauve),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PANEL, Colours::Mauve, WID_NTS_LIST), SetFill(1, 1), SetResize(1, 1), SetScrollbar(WID_NTS_SCROLLBAR), EndContainer(),
		NWidget(NWID_VERTICAL),
			NWidget(NWID_VSCROLLBAR, Colours::Mauve, WID_NTS_SCROLLBAR),
			NWidget(WWT_RESIZEBOX, Colours::Mauve),
		EndContainer(),
	EndContainer(),
};

static WindowDesc _notification_settings_desc(__FILE__, __LINE__,
	WindowPosition::Center, "notification_settings", 0, 0,
	WindowClass::GameOptions, WindowClass::None,
	{},
	_nested_notification_settings_widgets
);

/** Window to choose which notifications are shown. */
struct NotificationSettingsWindow : public Window {
	static constexpr uint DEFAULT_ROWS = 18; ///< Number of rows to show by default.

	/** A row in the list. */
	struct Row {
		const NotificationGroup *group; ///< The group this row belongs to.
		const IntSettingDesc *setting; ///< The setting, or \c nullptr for the title of the group.
	};

	std::vector<Row> rows; ///< All rows.
	const IntSettingDesc *advice_setting = nullptr; ///< Setting for all vehicle advice.
	const IntSettingDesc *dropdown_setting = nullptr; ///< Setting whose dropdown is open.
	bool closing_dropdown = false; ///< Whether the dropdown was closed since the last paint.
	Scrollbar *vscroll = nullptr; ///< Scrollbar of the list.
	int line_height = 0; ///< Height of a row.
	int button_width = 0; ///< Width of the buttons of a group.

	NotificationSettingsWindow() : Window(_notification_settings_desc)
	{
		for (const NotificationGroup &group : _notification_groups) {
			this->rows.emplace_back(&group, nullptr);
			for (std::string_view name : group.settings) {
				this->rows.emplace_back(&group, GetSettingFromName(name)->AsIntSetting());
			}
		}
		this->advice_setting = GetSettingFromName(VEHICLE_ADVICE_SETTING)->AsIntSetting();

		this->CreateNestedTree();
		this->vscroll = this->GetScrollbar(WID_NTS_SCROLLBAR);
		this->vscroll->SetCount(this->rows.size());
		this->FinishInitNested(GameOptionsWindowNumber::Notifications);
	}

	/**
	 * Get the current value of a setting.
	 * @param sd The setting.
	 * @return The value.
	 */
	static int32_t GetValue(const IntSettingDesc *sd)
	{
		return sd->Read(&GetGameSettings());
	}

	/**
	 * Get the text of a setting.
	 * @param sd The setting.
	 * @param value The value to show.
	 * @return The text.
	 */
	static std::string GetText(const IntSettingDesc *sd, int32_t value)
	{
		auto [param1, param2] = sd->GetValueParams(value);
		return GetString(sd->GetTitle(), STR_CONFIG_SETTING_VALUE, param1, param2);
	}

	/**
	 * Get the values that can be chosen for a setting, in the order to show them.
	 * @param sd The setting.
	 * @return The values.
	 */
	static std::vector<int32_t> GetValues(const IntSettingDesc *sd)
	{
		std::vector<int32_t> values;
		if (sd->flags.Test(SettingFlag::Enum)) {
			for (const SettingDescEnumEntry *entry = sd->enumlist; entry != nullptr && entry->str != STR_NULL; entry++) values.push_back(entry->val);
		} else {
			auto [min_val, max_val] = sd->GetRange();
			for (int32_t i = min_val; i <= static_cast<int32_t>(max_val); i++) values.push_back(i);
		}
		return values;
	}

	/**
	 * Does the setting have any effect at the moment?
	 * @param row The row of the setting.
	 * @return False iff all vehicle advice is turned off, and this is one of them.
	 */
	bool IsEffective(const Row &row) const
	{
		return row.group->title != STR_NOTIFICATION_SETTINGS_GROUP_VEHICLES || row.setting == this->advice_setting || GetValue(this->advice_setting) != 0;
	}

	/**
	 * Get the area of a button of a group.
	 * @param row The area of the row.
	 * @param show Whether to get the button to show, or to hide everything.
	 * @return The area of the button.
	 */
	Rect GetGroupButtonRect(const Rect &row, bool show) const
	{
		const bool rtl = _current_text_dir == TD_RTL;
		Rect r = row.Shrink(0, WidgetDimensions::scaled.bevel.top, 0, WidgetDimensions::scaled.bevel.bottom).WithWidth(this->button_width, !rtl);
		if (show) r = r.Translate((this->button_width + WidgetDimensions::scaled.hsep_normal) * (rtl ? 1 : -1), 0);
		return r;
	}

	/**
	 * Show or hide everything in a group.
	 * @param group The group.
	 * @param show Whether to show. What is shown already does not change.
	 */
	void SetGroup(const NotificationGroup *group, bool show)
	{
		for (const Row &row : this->rows) {
			if (row.group != group || row.setting == nullptr) continue;
			const bool shown = GetValue(row.setting) != 0;
			if (shown == show) continue;
			const int32_t def = row.setting->GetDefaultValue();
			SetSettingValue(row.setting, !show ? 0 : def != 0 ? def : 1);
		}
		this->SetDirty();
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, [[maybe_unused]] const Dimension &padding, [[maybe_unused]] Dimension &fill, [[maybe_unused]] Dimension &resize) override
	{
		if (widget != WID_NTS_LIST) return;

		const Dimension show = GetStringBoundingBox(STR_NOTIFICATION_SETTINGS_SHOW_ALL);
		const Dimension hide = GetStringBoundingBox(STR_NOTIFICATION_SETTINGS_HIDE_ALL);
		this->button_width = std::max(show.width, hide.width) + WidgetDimensions::scaled.framerect.Horizontal() + 2 * WidgetDimensions::scaled.hsep_normal;
		this->line_height = std::max<int>(SETTING_BUTTON_HEIGHT, GetCharacterHeight(FontSize::Normal) + WidgetDimensions::scaled.framerect.Vertical()) + WidgetDimensions::scaled.vsep_normal;

		uint width = 0;
		for (const Row &row : this->rows) {
			if (row.setting == nullptr) {
				width = std::max<uint>(width, GetStringBoundingBox(row.group->title).width + 2 * this->button_width + 3 * WidgetDimensions::scaled.hsep_wide);
				continue;
			}
			for (int32_t value : GetValues(row.setting)) {
				width = std::max<uint>(width, WidgetDimensions::scaled.hsep_indent + SETTING_BUTTON_WIDTH + WidgetDimensions::scaled.hsep_wide + GetStringBoundingBox(GetText(row.setting, value)).width);
			}
		}

		resize.width = 1;
		fill.height = resize.height = this->line_height;
		size.width = std::max(size.width, width + WidgetDimensions::scaled.frametext.Horizontal());
		size.height = DEFAULT_ROWS * this->line_height + WidgetDimensions::scaled.framerect.Vertical();
	}

	void OnPaint() override
	{
		if (this->closing_dropdown) {
			this->closing_dropdown = false;
			this->dropdown_setting = nullptr;
		}
		this->DrawWidgets();
	}

	void OnResize() override
	{
		this->vscroll->SetCapacityFromWidget(this, WID_NTS_LIST, WidgetDimensions::scaled.framerect.Vertical());
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		if (widget != WID_NTS_LIST) return;

		const bool rtl = _current_text_dir == TD_RTL;
		const int text_offset = CentreBounds(0, this->line_height, GetCharacterHeight(FontSize::Normal));
		Rect line = r.Shrink(WidgetDimensions::scaled.frametext, WidgetDimensions::scaled.framerect).WithHeight(this->line_height);

		auto [first, last] = this->vscroll->GetVisibleRangeIterators(this->rows);
		for (auto it = first; it != last; ++it) {
			if (it->setting == nullptr) {
				DrawString(line.left, line.right, line.top + text_offset, it->group->title, TextColour::White);
				for (bool show : {true, false}) {
					const Rect button = this->GetGroupButtonRect(line, show);
					DrawFrameRect(button, Colours::Yellow, {});
					DrawString(button.left, button.right, CentreBounds(button.top, button.bottom + 1, GetCharacterHeight(FontSize::Normal)),
						show ? STR_NOTIFICATION_SETTINGS_SHOW_ALL : STR_NOTIFICATION_SETTINGS_HIDE_ALL, TextColour::Black, AlignmentH::Centre);
				}
			} else {
				const Rect ir = line.Indent(WidgetDimensions::scaled.hsep_indent, rtl);
				const int32_t value = GetValue(it->setting);
				const bool effective = this->IsEffective(*it);
				const int x = rtl ? ir.right + 1 - SETTING_BUTTON_WIDTH : ir.left;
				const int y = CentreBounds(ir.top, ir.top + this->line_height, SETTING_BUTTON_HEIGHT);
				if (it->setting->IsBoolSetting()) {
					DrawBoolButton(x, y, Colours::Yellow, Colours::Mauve, value != 0, effective);
				} else {
					DrawDropDownButton(x, y, Colours::Yellow, this->dropdown_setting == it->setting, effective);
				}
				const Rect tr = ir.Indent(SETTING_BUTTON_WIDTH + WidgetDimensions::scaled.hsep_wide, rtl);
				DrawString(tr.left, tr.right, tr.top + text_offset, GetText(it->setting, value), effective ? TextColour::LightBlue : TextColour::Grey);
			}
			line = line.Translate(0, this->line_height);
		}
	}

	/**
	 * Find the row at a position.
	 * @param pt The position.
	 * @param[out] line The area of the row.
	 * @return The row, or \c nullptr if there is none.
	 */
	const Row *GetRow(Point pt, Rect &line) const
	{
		const int32_t index = this->vscroll->GetScrolledRowFromWidget(pt.y, this, WID_NTS_LIST, WidgetDimensions::scaled.framerect.top, this->line_height);
		if (index == INT32_MAX) return nullptr;

		line = this->GetWidget<NWidgetBase>(WID_NTS_LIST)->GetCurrentRect().Shrink(WidgetDimensions::scaled.frametext, WidgetDimensions::scaled.framerect);
		line = line.WithHeight(this->line_height).Translate(0, (index - this->vscroll->GetPosition()) * this->line_height);
		return &this->rows[index];
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		if (widget != WID_NTS_LIST) return;

		Rect line;
		const Row *row = this->GetRow(pt, line);
		if (row == nullptr) return;

		if (row->setting == nullptr) {
			for (bool show : {true, false}) {
				if (!this->GetGroupButtonRect(line, show).Contains(pt)) continue;
				SndClickBeep();
				this->SetGroup(row->group, show);
				return;
			}
			return;
		}

		if (!this->IsEffective(*row)) return;

		/* The text may be clicked too, so this does not need precise aiming. */
		const IntSettingDesc *sd = row->setting;
		if (sd->IsBoolSetting()) {
			SndClickBeep();
			SetSettingValue(sd, GetValue(sd) ^ 1);
			this->SetDirty();
			return;
		}

		if (this->dropdown_setting == sd) {
			HideDropDownMenu(this);
			this->closing_dropdown = false;
			this->dropdown_setting = nullptr;
			this->SetDirty();
			return;
		}

		DropDownList list;
		for (int32_t value : GetValues(sd)) {
			auto [param1, param2] = sd->GetValueParams(value);
			list.push_back(MakeDropDownListStringItem(GetString(STR_JUST_STRING1, param1, param2), value, false));
		}

		const bool rtl = _current_text_dir == TD_RTL;
		Rect button = line.Indent(WidgetDimensions::scaled.hsep_indent, rtl).WithWidth(SETTING_BUTTON_WIDTH, rtl);
		button.top = CentreBounds(line.top, line.top + this->line_height, SETTING_BUTTON_HEIGHT);
		button.bottom = button.top + SETTING_BUTTON_HEIGHT - 1;
		ShowDropDownListAt(this, std::move(list), GetValue(sd), WID_NTS_DROPDOWN, button, Colours::Orange);
		this->closing_dropdown = false;
		this->dropdown_setting = sd;
		this->SetDirty();
	}

	void OnDropdownSelect(WidgetID widget, int index, [[maybe_unused]] int click_result) override
	{
		if (widget != WID_NTS_DROPDOWN || this->dropdown_setting == nullptr) return;
		SetSettingValue(this->dropdown_setting, index);
		this->SetDirty();
	}

	void OnDropdownClose(Point pt, WidgetID widget, int index, int click_result, bool instant_close) override
	{
		if (widget != WID_NTS_DROPDOWN) {
			/* Other dropdowns of this window are handled as usual. */
			this->Window::OnDropdownClose(pt, widget, index, click_result, instant_close);
			return;
		}
		/* OnClick must know whether the button of the open dropdown was clicked again, so only forget it at the next paint. */
		this->closing_dropdown = true;
		this->SetDirty();
	}

	bool OnTooltip(Point pt, WidgetID widget, TooltipCloseCondition close_cond) override
	{
		/* Do not cover an open dropdown. */
		if (widget != WID_NTS_LIST || this->dropdown_setting != nullptr) return false;

		Rect line;
		const Row *row = this->GetRow(pt, line);
		if (row == nullptr) return false;

		if (row->setting != nullptr) {
			GuiShowTooltips(this, GetEncodedString(row->setting->GetHelp()), close_cond);
			return true;
		}
		for (bool show : {true, false}) {
			if (!this->GetGroupButtonRect(line, show).Contains(pt)) continue;
			GuiShowTooltips(this, GetEncodedString(show ? STR_NOTIFICATION_SETTINGS_SHOW_ALL_TOOLTIP : STR_NOTIFICATION_SETTINGS_HIDE_ALL_TOOLTIP), close_cond);
			return true;
		}
		return false;
	}
};

/** Show the window to choose which notifications are shown. */
void ShowNotificationSettingsWindow()
{
	CloseWindowByClass(WindowClass::GameOptions);
	new NotificationSettingsWindow();
}
