/* Test AI for the features this fork adds: elevated and underground roads and railways, dug tiles, destinations. */

class NewFeatureAI extends AIInfo {
	function GetAuthor()      { return "openttd-patches"; }
	function GetName()        { return "NewFeatureAI"; }
	function GetShortName()   { return "NFAI"; }
	function GetDescription() { return "高架、地下、垂直掘り、行き先モードなどの追加機能を積極的に使う、動作確認用のAIです。"; }
	function GetVersion()     { return 1; }
	function GetAPIVersion()  { return "16"; }
	function GetDate()        { return "2027-01-01"; }
	function CreateInstance() { return "NewFeatureAI"; }
	function UseAsRandomAI()  { return false; }

	function GetSettings() {
		AddSetting({ name = "focus", description = "使う機能", default_value = 0, min_value = 0, max_value = 2, flags = CONFIG_NONE });
		AddLabels("focus", { _0 = "すべて", _1 = "高架を中心に", _2 = "地下を中心に" });
		AddSetting({ name = "max_lines", description = "同時に持つ路線の数", default_value = 8, min_value = 1, max_value = 40, flags = CONFIG_NONE });
		AddSetting({ name = "renew_years", description = "路線を撤去して作り直すまでの年数(0は撤去しない)", default_value = 3, min_value = 0, max_value = 50, flags = CONFIG_NONE });
	}
}

RegisterAI(NewFeatureAI());
