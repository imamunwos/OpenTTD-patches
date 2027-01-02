/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file settings_preset_gui.cpp Window to apply settings presets, including downloading the content they need. */

#include "stdafx.h"
#include "widget_style.h"
#include "ai/ai.hpp"
#include "core/container_func.hpp"
#include "core/geometry_func.hpp"
#include "error.h"
#include "fileio_func.h"
#include "gfx_func.h"
#include "gui.h"
#include "network/network.h"
#include "network/network_content.h"
#include "network/network_content_gui.h"
#include "newgrf.h"
#include "newgrf_config.h"
#include "openttd.h"
#include "settings_preset.h"
#include "string_func.h"
#include "strings_func.h"
#include "textbuf_gui.h"
#include "time_chrono.h"
#include "timer/timer.h"
#include "timer/timer_window.h"
#include "window_func.h"
#include "window_gui.h"

#include "widgets/settings_preset_widget.h"

#include "table/strings.h"

#include "safeguards.h"

static constexpr std::chrono::milliseconds PRESET_QUERY_TIMEOUT{5000}; ///< Time without any reply after which content is considered to not exist.
static constexpr std::chrono::milliseconds PRESET_DOWNLOAD_TIMEOUT{60000}; ///< Time without any progress after which a download is considered to have failed.
static constexpr uint PRESET_NAME_MAX_LENGTH = 48; ///< Maximum length of the name of a preset in characters.

/** The preset that is being applied. */
struct SettingsPresetRequest {
	std::string filename; ///< Full path of the preset.
	std::string name; ///< Name of the preset.
	SettingsPresetParts parts{}; ///< Parts to apply.
};
static SettingsPresetRequest _preset_request;

/** Apply the requested preset with the content that is available now. */
static void FinishSettingsPresetRequest()
{
	/* A game might have been started in the meantime. */
	if (_game_mode != GameMode::Menu) return;

	/* These windows edit a copy of, or have references to the configuration we are about to replace. */
	CloseWindowByClass(WindowClass::GameOptions);

	/* Load the preset before making the backup, as the preset might be the backup. */
	const std::string backup = GetSettingsPresetFilename("_before_apply");
	const std::string backup_temp = backup + ".new";
	bool has_backup = SaveSettingsPreset(backup_temp, GetString(STR_SETTINGS_PRESET_BACKUP_NAME), GetString(STR_SETTINGS_PRESET_BACKUP_DESCRIPTION));

	StringList left_out = ApplySettingsPreset(_preset_request.filename, _preset_request.parts);

	if (has_backup) {
		if (FileExists(backup)) FioRemove(backup);
		FioRenameFile(backup_temp, backup);
	}

	if (_preset_request.parts.Test(SettingsPresetPart::NewGRF)) {
		/* Same as what the NewGRF window does after changing the list for new games. */
		ResetGRFConfig(false);
		ReloadNewGRFData();
	}

	/* Show what the new game will be like now. */
	ReopenGenerateLandscape();

	if (left_out.empty()) {
		ShowErrorMessage(GetEncodedString(STR_SETTINGS_PRESET_APPLIED, _preset_request.name), {}, WarningLevel::Info);
	} else {
		std::string names;
		for (const std::string &name : left_out) {
			if (!names.empty()) names += ", ";
			names += name;
		}
		ShowErrorMessage(GetEncodedString(STR_SETTINGS_PRESET_APPLIED, _preset_request.name),
			GetEncodedString(STR_SETTINGS_PRESET_LEFT_OUT, names), WarningLevel::Warning);
	}
}

/** Timer to apply the preset outside of the NewGRF scan. */
static TimeoutTimer<TimerWindow> _preset_finish_timeout = {std::chrono::milliseconds(1), []() {
	FinishSettingsPresetRequest();
}};

/** Continue applying the preset when the downloaded NewGRFs are known. */
static struct SettingsPresetScanCallback : NewGRFScanCallback {
	void OnNewGRFsScanned() override
	{
		_preset_finish_timeout.Reset();
	}
} _preset_scan_callback;

/**
 * Handle the answer to whether to apply the preset without the content that could not be downloaded.
 * @param confirmed Whether to apply the preset.
 */
static void SettingsPresetWithoutContentCallback(Window *, bool confirmed)
{
	if (confirmed) FinishSettingsPresetRequest();
}

/**
 * Tell the content could not be downloaded, and ask what to do.
 * @param reason What went wrong.
 */
static void AskSettingsPresetWithoutContent(StringID reason)
{
	ShowQuery(GetEncodedString(STR_SETTINGS_PRESET_CAPTION), GetEncodedString(STR_SETTINGS_PRESET_QUERY_WITHOUT_CONTENT, reason),
		nullptr, SettingsPresetWithoutContentCallback, true);
}

/** Nested widgets for the window downloading the content of a preset. */
static constexpr std::initializer_list<NWidgetPart> _nested_settings_preset_download_widgets = {
	NWidget(WWT_CAPTION, Colours::Grey), SetStringTip(STR_CONTENT_DOWNLOAD_TITLE, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
	NWidget(WWT_PANEL, Colours::Grey),
		NWidget(NWID_VERTICAL), SetPIP(0, WidgetDimensions::unscaled.vsep_wide, 0), SetPadding(WidgetDimensions::unscaled.modalpopup),
			NWidget(WWT_EMPTY, Colours::Invalid, WID_NCDS_PROGRESS_BAR), SetFill(1, 0),
			NWidget(WWT_EMPTY, Colours::Invalid, WID_NCDS_PROGRESS_TEXT), SetFill(1, 0), SetMinimalSize(350, 0),
			NWidget(WWT_PUSHTXTBTN, Colours::White, WID_NCDS_CANCELOK), SetStringTip(STR_BUTTON_CANCEL), SetFill(1, 0),
		EndContainer(),
	EndContainer(),
};

/** Window description for the window downloading the content of a preset. */
static WindowDesc _settings_preset_download_desc(__FILE__, __LINE__,
	WindowPosition::Center, nullptr, 0, 0,
	WindowClass::NetworkStatus, WindowClass::None,
	WindowDefaultFlag::Modal,
	_nested_settings_preset_download_widgets
);

/** Window that downloads the selected content, and then applies the requested preset. */
struct SettingsPresetDownloadWindow : public BaseNetworkContentDownloadStatusWindow {
	ContentTypes received_types{}; ///< Types of the content we received, whose caches need to be updated.
	std::chrono::milliseconds idle_time{}; ///< Time since the last progress.

	SettingsPresetDownloadWindow() : BaseNetworkContentDownloadStatusWindow(_settings_preset_download_desc) {}

	/** Make the content we downloaded known to the game. @return True iff a scan for NewGRFs, that will call us back, was started. */
	bool Rescan()
	{
		if (this->received_types.Any({ContentType::Ai, ContentType::AiLibrary})) AI::Rescan();
		return this->received_types.Test(ContentType::NewGRF) && RequestNewGRFScan(&_preset_scan_callback);
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		if (widget != WID_NCDS_CANCELOK) return;

		_network_content_client.Cancel();
		/* Files that did arrive remain; the preset itself is not applied. */
		if (this->received_types.Any({ContentType::Ai, ContentType::AiLibrary})) AI::Rescan();
		if (this->received_types.Test(ContentType::NewGRF)) RequestNewGRFScan();
		this->Close();
	}

	void OnDownloadProgress(const ContentInfo &ci, int bytes) override
	{
		BaseNetworkContentDownloadStatusWindow::OnDownloadProgress(ci, bytes);
		this->received_types.Set(ci.type);
		this->idle_time = {};
	}

	void OnDownloadComplete(ContentID cid) override
	{
		BaseNetworkContentDownloadStatusWindow::OnDownloadComplete(cid);
		this->idle_time = {};
	}

	void OnRealtimeTick(uint delta_ms) override
	{
		if (this->downloaded_files >= this->total_files) {
			bool scanning = this->Rescan();
			this->Close();
			if (!scanning) _preset_finish_timeout.Reset();
			return;
		}

		this->idle_time += std::chrono::milliseconds(delta_ms);
		if (this->idle_time < PRESET_DOWNLOAD_TIMEOUT) return;

		_network_content_client.Cancel();
		if (this->received_types.Any({ContentType::Ai, ContentType::AiLibrary})) AI::Rescan();
		if (this->received_types.Test(ContentType::NewGRF)) RequestNewGRFScan();
		this->Close();
		AskSettingsPresetWithoutContent(STR_SETTINGS_PRESET_ERROR_DOWNLOAD);
	}
};

/** Nested widgets for the window asking the content server about the content of a preset. */
static constexpr std::initializer_list<NWidgetPart> _nested_settings_preset_query_widgets = {
	NWidget(WWT_CAPTION, Colours::Grey), SetStringTip(STR_SETTINGS_PRESET_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
	NWidget(WWT_PANEL, Colours::Grey),
		NWidget(NWID_VERTICAL), SetPIP(0, WidgetDimensions::unscaled.vsep_wide, 0), SetPadding(WidgetDimensions::unscaled.modalpopup),
			NWidget(WWT_TEXT, Colours::Invalid, WID_SPQ_TEXT), SetStringTip(STR_SETTINGS_PRESET_SEARCHING), SetAlignment({AlignmentH::Centre, AlignmentV::Middle}), SetFill(1, 0), SetMinimalSize(350, 0),
			NWidget(WWT_PUSHTXTBTN, Colours::White, WID_SPQ_CANCEL), SetStringTip(STR_BUTTON_CANCEL), SetFill(1, 0),
		EndContainer(),
	EndContainer(),
};

/** Window description for the window asking the content server about the content of a preset. */
static WindowDesc _settings_preset_query_desc(__FILE__, __LINE__,
	WindowPosition::Center, nullptr, 0, 0,
	WindowClass::NetworkStatus, WindowClass::None,
	WindowDefaultFlag::Modal,
	_nested_settings_preset_query_widgets
);

/** Window that looks up the missing content of the requested preset at the content server. */
struct SettingsPresetQueryWindow : public Window, ContentCallback {
	/** Content we are looking for. */
	struct Wanted {
		SettingsPresetContent content; ///< The content.
		ContentID exact = INVALID_CONTENT_ID; ///< The wanted version.
		ContentID newest = INVALID_CONTENT_ID; ///< The newest version.

		ContentID GetID() const { return this->exact != INVALID_CONTENT_ID ? this->exact : this->newest; }
		bool IsFound() const { return this->GetID() != INVALID_CONTENT_ID; }
	};

	std::vector<Wanted> wanted; ///< The content we are looking for.
	std::chrono::milliseconds idle_time{}; ///< Time since the last reply.
	std::set<ContentID> requested_dependencies; ///< Dependencies we asked the content server about.
	bool connection_failed = false; ///< Whether the connection could not be made.

	/**
	 * Start looking for content.
	 * @param missing The content to look for.
	 */
	SettingsPresetQueryWindow(std::vector<SettingsPresetContent> &&missing) : Window(_settings_preset_query_desc)
	{
		this->InitNested(NetworkStatusWindowNumber::ContentDownload);

		/* First ask for the exact versions, then for the newest ones in case the exact version is not available. */
		ContentVector exact, newest;
		for (SettingsPresetContent &content : missing) {
			auto ci = std::make_unique<ContentInfo>();
			ci->type = content.type;
			ci->state = ContentInfo::State::DoesNotExist;
			ci->name = content.name;
			ci->unique_id = content.unique_id;
			if (content.md5sum.has_value()) {
				auto ci_exact = std::make_unique<ContentInfo>(*ci);
				ci_exact->md5sum = *content.md5sum;
				exact.push_back(std::move(ci_exact));
			}
			newest.push_back(std::move(ci));
			this->wanted.emplace_back(std::move(content));
		}

		_network_content_client.Clear();
		_network_content_client.AddCallback(this);
		if (!exact.empty()) _network_content_client.RequestContentList(&exact, true);
		_network_content_client.RequestContentList(&newest, false);
	}

	void Close([[maybe_unused]] int data = 0) override
	{
		_network_content_client.RemoveCallback(this);
		this->Window::Close();
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, [[maybe_unused]] int click_count) override
	{
		if (widget != WID_SPQ_CANCEL) return;
		_network_content_client.Cancel();
		this->Close();
	}

	void OnConnect(bool success) override
	{
		this->idle_time = {};
		if (!success) this->connection_failed = true;
	}

	void OnDisconnect() override
	{
		if (!std::ranges::all_of(this->wanted, &Wanted::IsFound)) this->connection_failed = true;
	}

	void OnReceiveContentInfo(const ContentInfo &ci) override
	{
		this->idle_time = {};
		if (ci.id == INVALID_CONTENT_ID || ci.state == ContentInfo::State::DoesNotExist || ci.state == ContentInfo::State::Invalid) return;

		for (Wanted &w : this->wanted) {
			if (w.content.type != ci.type || w.content.unique_id != ci.unique_id) continue;
			if (w.content.md5sum.has_value() && *w.content.md5sum == ci.md5sum) {
				w.exact = ci.id;
			} else {
				w.newest = ci.id;
			}
		}
	}

	/**
	 * Check whether we know about all, also indirect, dependencies of the found content, and ask for those we do not know.
	 * This has to happen before selecting anything, as the arrival of an unselected dependency unselects what depends on it.
	 * @return True iff nothing is missing.
	 */
	bool CheckDependencies()
	{
		std::vector<ContentID> to_check;
		for (const Wanted &w : this->wanted) {
			if (w.IsFound()) to_check.push_back(w.GetID());
		}

		bool complete = true;
		std::vector<ContentID> to_request;
		for (size_t i = 0; i < to_check.size(); i++) {
			auto infos = _network_content_client.Info();
			auto it = std::ranges::find_if(infos, [&](const ContentInfo &ci) { return ci.id == to_check[i]; });
			if (it == std::ranges::end(infos)) {
				complete = false;
				if (this->requested_dependencies.insert(to_check[i]).second) to_request.push_back(to_check[i]);
				continue;
			}
			for (ContentID dependency : (*it).dependencies) include(to_check, dependency);
		}
		if (!to_request.empty()) {
			this->idle_time = {};
			_network_content_client.RequestContentList(to_request);
		}
		return complete;
	}

	void OnRealtimeTick(uint delta_ms) override
	{
		if (this->connection_failed) {
			this->Close();
			AskSettingsPresetWithoutContent(STR_SETTINGS_PRESET_ERROR_CONNECT);
			return;
		}

		this->idle_time += std::chrono::milliseconds(delta_ms);
		const bool timeout = this->idle_time >= PRESET_QUERY_TIMEOUT;

		if (!timeout && !std::ranges::all_of(this->wanted, &Wanted::IsFound)) return;
		if (!this->CheckDependencies() && !timeout) return;

		for (const Wanted &w : this->wanted) {
			if (w.IsFound()) _network_content_client.Select(w.GetID());
		}

		const bool any_selected = std::ranges::any_of(_network_content_client.Info(), [](const ContentInfo &ci) { return ci.IsSelected(); });
		this->Close();
		if (any_selected) {
			new SettingsPresetDownloadWindow();
		} else {
			/* Nothing of what we miss is available, that will be reported when applying. */
			_preset_finish_timeout.Reset();
		}
	}
};

/**
 * Apply a preset, downloading the missing content first.
 * @param preset The preset to apply.
 * @param parts The parts of the preset to apply.
 */
static void StartSettingsPresetRequest(const SettingsPresetInfo &preset, SettingsPresetParts parts)
{
	_preset_request = {preset.filename, preset.name, parts};

	std::vector<SettingsPresetContent> missing = GetSettingsPresetContent(preset.filename, parts);
	std::erase_if(missing, [](const SettingsPresetContent &content) { return content.present || content.unique_id == 0; });

	if (missing.empty()) {
		FinishSettingsPresetRequest();
	} else if (!_network_available) {
		AskSettingsPresetWithoutContent(STR_SETTINGS_PRESET_ERROR_CONNECT);
	} else {
		/* These share the state of the content client. */
		CloseWindowById(WindowClass::Network, NetworkWindowNumber::ContentList);
		CloseWindowById(WindowClass::NetworkStatus, NetworkStatusWindowNumber::ContentDownload);
		new SettingsPresetQueryWindow(std::move(missing));
	}
}

/** Nested widgets for the settings preset window. */
static constexpr std::initializer_list<NWidgetPart> _nested_settings_preset_widgets = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Mauve),
		NWidget(WWT_CAPTION, Colours::Mauve), SetStringTip(STR_SETTINGS_PRESET_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
		NWidget(WWT_DEFSIZEBOX, Colours::Mauve),
	EndContainer(),
	NWidget(WWT_PANEL, Colours::Mauve),
		NWidget(NWID_HORIZONTAL), SetPIP(0, WidgetDimensions::unscaled.hsep_wide, 0), SetPadding(WidgetDimensions::unscaled.sparse_resize),
			/* The presets. */
			NWidget(NWID_HORIZONTAL),
				NWidget(WWT_INSET, Colours::Mauve, WID_SPR_LIST), SetMinimalSize(220, 0), SetFill(1, 1), SetResize(0, 1), SetToolTip(STR_SETTINGS_PRESET_LIST_TOOLTIP), SetScrollbar(WID_SPR_LIST_SCROLLBAR), EndContainer(),
				NWidget(NWID_VSCROLLBAR, Colours::Mauve, WID_SPR_LIST_SCROLLBAR),
			EndContainer(),

			/* The selected preset. */
			NWidget(NWID_VERTICAL), SetPIP(0, WidgetDimensions::unscaled.vsep_wide, 0),
				NWidget(WWT_EMPTY, Colours::Invalid, WID_SPR_DESCRIPTION), SetMinimalSize(320, 0), SetFill(1, 0), SetResize(1, 0),
				NWidget(NWID_VERTICAL), SetPIP(0, WidgetDimensions::unscaled.vsep_normal, 0),
					NWidget(NWID_HORIZONTAL), SetPIP(0, WidgetDimensions::unscaled.hsep_wide, 0),
						NWidget(WWT_BOOLBTN, Colours::Mauve, WID_SPR_PART_SETTINGS), SetAlternateColourTip(Colours::Yellow, STR_SETTINGS_PRESET_PART_TOOLTIP),
						NWidget(WWT_TEXT, Colours::Invalid), SetStringTip(STR_SETTINGS_PRESET_PART_SETTINGS), SetFill(1, 0), SetResize(1, 0),
					EndContainer(),
					NWidget(NWID_HORIZONTAL), SetPIP(0, WidgetDimensions::unscaled.hsep_wide, 0),
						NWidget(WWT_BOOLBTN, Colours::Mauve, WID_SPR_PART_AI), SetAlternateColourTip(Colours::Yellow, STR_SETTINGS_PRESET_PART_TOOLTIP),
						NWidget(WWT_TEXT, Colours::Invalid), SetStringTip(STR_SETTINGS_PRESET_PART_AI), SetFill(1, 0), SetResize(1, 0),
					EndContainer(),
					NWidget(NWID_HORIZONTAL), SetPIP(0, WidgetDimensions::unscaled.hsep_wide, 0),
						NWidget(WWT_BOOLBTN, Colours::Mauve, WID_SPR_PART_NEWGRF), SetAlternateColourTip(Colours::Yellow, STR_SETTINGS_PRESET_PART_TOOLTIP),
						NWidget(WWT_TEXT, Colours::Invalid), SetStringTip(STR_SETTINGS_PRESET_PART_NEWGRF), SetFill(1, 0), SetResize(1, 0),
					EndContainer(),
				EndContainer(),
				NWidget(NWID_HORIZONTAL),
					NWidget(WWT_INSET, Colours::Mauve, WID_SPR_CONTENT), SetFill(1, 1), SetResize(1, 1), SetToolTip(STR_SETTINGS_PRESET_CONTENT_TOOLTIP), SetScrollbar(WID_SPR_CONTENT_SCROLLBAR), EndContainer(),
					NWidget(NWID_VSCROLLBAR, Colours::Mauve, WID_SPR_CONTENT_SCROLLBAR),
				EndContainer(),
			EndContainer(),
		EndContainer(),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
			NWidget(WWT_PUSHTXTBTN, Colours::Yellow, WID_SPR_APPLY), SetStringTip(STR_SETTINGS_PRESET_APPLY, STR_SETTINGS_PRESET_APPLY_TOOLTIP), SetFill(1, 0), SetResize(1, 0),
			NWidget(WWT_PUSHTXTBTN, Colours::Yellow, WID_SPR_SAVE), SetStringTip(STR_SETTINGS_PRESET_SAVE, STR_SETTINGS_PRESET_SAVE_TOOLTIP), SetFill(1, 0), SetResize(1, 0),
			NWidget(WWT_PUSHTXTBTN, Colours::Yellow, WID_SPR_DELETE), SetStringTip(STR_SETTINGS_PRESET_DELETE, STR_SETTINGS_PRESET_DELETE_TOOLTIP), SetFill(1, 0), SetResize(1, 0),
		EndContainer(),
		NWidget(WWT_RESIZEBOX, Colours::Mauve),
	EndContainer(),
};

/** Window description for the settings preset window. */
static WindowDesc _settings_preset_desc(__FILE__, __LINE__,
	WindowPosition::Center, "settings_preset", 0, 0,
	WindowClass::GameOptions, WindowClass::None,
	{},
	_nested_settings_preset_widgets
);

/** Window to choose and apply a preset. */
struct SettingsPresetWindow : public Window {
	static inline std::string last_selected; ///< File of the preset that was last selected.

	std::vector<SettingsPresetInfo> presets; ///< The available presets.
	std::vector<SettingsPresetContent> contents; ///< The content that the selected preset uses.
	const SettingsPresetInfo *selected = nullptr; ///< The selected preset.
	SettingsPresetParts parts = SETTINGS_PRESET_PARTS_ALL; ///< The parts to apply.
	int line_height = 0; ///< Height of a line in the lists.
	Scrollbar *list_scrollbar = nullptr; ///< Scrollbar of the presets.
	Scrollbar *content_scrollbar = nullptr; ///< Scrollbar of the content.
	std::string save_name; ///< Name of the preset for which we ask whether to overwrite it.

	SettingsPresetWindow(Window *parent) : Window(_settings_preset_desc)
	{
		this->parent = parent;
		this->CreateNestedTree();
		this->list_scrollbar = this->GetScrollbar(WID_SPR_LIST_SCROLLBAR);
		this->content_scrollbar = this->GetScrollbar(WID_SPR_CONTENT_SCROLLBAR);
		this->FinishInitNested(GameOptionsWindowNumber::Presets);
		this->Reload();
	}

	/** Read the presets from disk. */
	void Reload()
	{
		this->selected = nullptr;
		this->presets = GetSettingsPresetList();
		this->list_scrollbar->SetCount(this->presets.size());

		auto it = std::ranges::find(this->presets, last_selected, &SettingsPresetInfo::filename);
		if (it == std::end(this->presets)) it = std::begin(this->presets);
		this->Select(it == std::end(this->presets) ? nullptr : &*it);
	}

	/**
	 * Select a preset.
	 * @param preset The preset, or \c nullptr for none.
	 */
	void Select(const SettingsPresetInfo *preset)
	{
		this->selected = preset;
		if (preset != nullptr) {
			last_selected = preset->filename;
			this->list_scrollbar->ScrollTowards(preset - this->presets.data());
		}
		this->UpdateContents();
	}

	/** The parts that will be applied. @return The parts. */
	SettingsPresetParts GetActiveParts() const
	{
		return this->selected == nullptr ? SettingsPresetParts{} : this->parts & this->selected->parts;
	}

	/** Update everything that depends on the selected preset and parts. */
	void UpdateContents()
	{
		this->contents.clear();
		if (this->selected != nullptr) this->contents = GetSettingsPresetContent(this->selected->filename, this->GetActiveParts());
		this->content_scrollbar->SetCount(this->contents.size());

		for (auto [widget, part] : PART_WIDGETS) {
			this->SetWidgetDisabledState(widget, this->selected == nullptr || !this->selected->parts.Test(part));
			this->SetWidgetLoweredState(widget, this->GetActiveParts().Test(part));
		}
		this->SetWidgetDisabledState(WID_SPR_APPLY, !this->GetActiveParts().Any());
		this->SetWidgetDisabledState(WID_SPR_DELETE, this->selected == nullptr || this->selected->readonly);
		this->SetDirty();
	}

	static constexpr std::pair<WidgetID, SettingsPresetPart> PART_WIDGETS[] = {
		{WID_SPR_PART_SETTINGS, SettingsPresetPart::Settings},
		{WID_SPR_PART_AI, SettingsPresetPart::Ai},
		{WID_SPR_PART_NEWGRF, SettingsPresetPart::NewGRF},
	}; ///< Widgets to toggle the parts.

	void UpdateWidgetSize(WidgetID widget, Dimension &size, [[maybe_unused]] const Dimension &padding, [[maybe_unused]] Dimension &fill, [[maybe_unused]] Dimension &resize) override
	{
		switch (widget) {
			case WID_SPR_LIST:
			case WID_SPR_CONTENT:
				this->line_height = GetCharacterHeight(FontSize::Normal) + WidgetDimensions::scaled.matrix.Vertical();
				size.height = 8 * this->line_height + WidgetDimensions::scaled.bevel.Vertical();
				break;

			case WID_SPR_DESCRIPTION:
				size.height = 4 * GetCharacterHeight(FontSize::Normal);
				break;
		}
	}

	void OnResize() override
	{
		const int padding = WidgetDimensions::scaled.bevel.Vertical();
		this->list_scrollbar->SetCapacity((this->GetWidget<NWidgetBase>(WID_SPR_LIST)->current_y - padding) / this->line_height);
		this->content_scrollbar->SetCapacity((this->GetWidget<NWidgetBase>(WID_SPR_CONTENT)->current_y - padding) / this->line_height);
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		switch (widget) {
			case WID_SPR_LIST: {
				const Rect ir = r.Shrink(WidgetDimensions::scaled.bevel);
				GfxFillRect(ir, GetThemedColour(PC_BLACK, ThemeColour::Window));
				Rect row = ir.WithHeight(this->line_height);
				auto [first, last] = this->list_scrollbar->GetVisibleRangeIterators(this->presets);
				for (auto it = first; it != last; ++it) {
					const bool is_selected = &*it == this->selected;
					if (is_selected) GfxFillRect(row, GetThemedColour(PC_DARK_BLUE, ThemeColour::WindowLine));
					DrawString(row.Shrink(WidgetDimensions::scaled.matrix), it->name, is_selected ? TextColour::White : TextColour::Orange);
					row = row.Translate(0, this->line_height);
				}
				break;
			}

			case WID_SPR_DESCRIPTION:
				if (this->selected != nullptr) DrawStringMultiLineWithClipping(r, this->selected->description, TextColour::Black);
				break;

			case WID_SPR_CONTENT: {
				const Rect ir = r.Shrink(WidgetDimensions::scaled.bevel);
				GfxFillRect(ir, GetThemedColour(PC_BLACK, ThemeColour::Window));
				Rect row = ir.WithHeight(this->line_height).Shrink(WidgetDimensions::scaled.matrix);
				if (this->contents.empty()) {
					DrawString(row, STR_SETTINGS_PRESET_CONTENT_NONE);
					break;
				}
				auto [first, last] = this->content_scrollbar->GetVisibleRangeIterators(this->contents);
				for (auto it = first; it != last; ++it) {
					StringID type = it->type == ContentType::Ai ? STR_CONTENT_TYPE_AI : STR_CONTENT_TYPE_NEWGRF;
					StringID str = it->present ? STR_SETTINGS_PRESET_CONTENT_PRESENT : it->unique_id == 0 ? STR_SETTINGS_PRESET_CONTENT_UNKNOWN : STR_SETTINGS_PRESET_CONTENT_MISSING;
					DrawString(row, GetString(str, type, it->name));
					row = row.Translate(0, this->line_height);
				}
				break;
			}
		}
	}

	void OnClick([[maybe_unused]] Point pt, WidgetID widget, int click_count) override
	{
		switch (widget) {
			case WID_SPR_LIST: {
				auto it = this->list_scrollbar->GetScrolledItemFromWidget(this->presets, pt.y, this, widget, WidgetDimensions::scaled.bevel.top, this->line_height);
				if (it == std::end(this->presets)) break;
				this->Select(&*it);
				if (click_count > 1 && this->GetActiveParts().Any()) this->OnClick(pt, WID_SPR_APPLY, 1);
				break;
			}

			case WID_SPR_PART_SETTINGS:
			case WID_SPR_PART_AI:
			case WID_SPR_PART_NEWGRF:
				for (auto [w, part] : PART_WIDGETS) {
					if (w == widget) this->parts.Flip(part);
				}
				this->UpdateContents();
				break;

			case WID_SPR_APPLY: {
				/* Applying might close this window. */
				SettingsPresetInfo preset = *this->selected;
				StartSettingsPresetRequest(preset, this->GetActiveParts());
				break;
			}

			case WID_SPR_SAVE:
				ShowQueryString(this->selected == nullptr || this->selected->readonly ? std::string_view{} : std::string_view{this->selected->name},
					STR_SETTINGS_PRESET_SAVE_QUERY, PRESET_NAME_MAX_LENGTH, this, CS_ALPHANUMERAL, {QueryStringFlag::AcceptUnchanged, QueryStringFlag::LengthIsInChars});
				break;

			case WID_SPR_DELETE:
				ShowQuery(GetEncodedString(STR_SETTINGS_PRESET_DELETE), GetEncodedString(STR_SETTINGS_PRESET_DELETE_QUERY, this->selected->name), this, [](Window *w, bool confirmed) {
					auto *self = static_cast<SettingsPresetWindow *>(w);
					if (!confirmed || self->selected == nullptr || self->selected->readonly) return;
					FioRemove(self->selected->filename);
					self->Reload();
				});
				break;
		}
	}

	/** Save the current configuration with the name that was entered. */
	void Save()
	{
		std::string filename = GetSettingsPresetFilename(this->save_name);
		if (!SaveSettingsPreset(filename, this->save_name, GetString(STR_SETTINGS_PRESET_SAVED_DESCRIPTION))) {
			ShowErrorMessage(GetEncodedString(STR_SETTINGS_PRESET_ERROR_SAVE), {}, WarningLevel::Error);
			return;
		}
		last_selected = std::move(filename);
		this->Reload();
	}

	void OnQueryTextFinished(std::optional<std::string> str) override
	{
		if (!str.has_value()) return;
		StrTrimInPlace(*str);
		if (str->empty()) return;

		this->save_name = std::move(*str);
		if (!FileExists(GetSettingsPresetFilename(this->save_name))) {
			this->Save();
			return;
		}
		ShowQuery(GetEncodedString(STR_SETTINGS_PRESET_SAVE), GetEncodedString(STR_SETTINGS_PRESET_OVERWRITE_QUERY, this->save_name), this, [](Window *w, bool confirmed) {
			if (confirmed) static_cast<SettingsPresetWindow *>(w)->Save();
		});
	}
};

/**
 * Show the window to choose and apply a preset.
 * @param parent The window with the settings of the new game.
 */
void ShowSettingsPresetWindow(Window *parent)
{
	CloseWindowByClass(WindowClass::GameOptions);
	new SettingsPresetWindow(parent);
}
