/* Test AI for the features this fork adds: elevated and underground roads and railways, dug tiles, destinations. */

class NewFeatureAI extends AIInfo {
	function GetAuthor()      { return "openttd-patches"; }
	function GetName()        { return "NewFeatureAI"; }
	function GetShortName()   { return "NFAI"; }
	function GetDescription() { return "町や産業を道路と鉄道で結ぶAIです。高架、地下、垂直掘りなどの追加機能をどのくらい使うかを設定できます。"; }
	function GetVersion()     { return 2; }
	function MinVersionToLoad() { return 1; }
	function GetAPIVersion()  { return "16"; }
	function GetDate()        { return "2027-01-03"; }
	function CreateInstance() { return "NewFeatureAI"; }
	function UseAsRandomAI()  { return false; }

	function GetSettings() {
		AddSetting({ name = "usage", description = "新機能を使う度合い", default_value = 1, min_value = 0, max_value = 4, flags = CONFIG_INGAME });
		AddLabels("usage", { _0 = "使わない(地上だけ)", _1 = "必要なときだけ", _2 = "ときどき(路線の約3割)", _3 = "よく使う(路線の約7割)", _4 = "いつも使う" });
		AddSetting({ name = "focus", description = "使う新機能の種類", default_value = 0, min_value = 0, max_value = 2, flags = CONFIG_NONE });
		AddLabels("focus", { _0 = "すべて", _1 = "高架を中心に", _2 = "地下を中心に" });
		AddSetting({ name = "max_lines", description = "同時に持つ路線の数", default_value = 8, min_value = 1, max_value = 40, flags = CONFIG_NONE });
		AddSetting({ name = "renew_years", description = "路線を作り直すまでの年数(0はなし)", default_value = 3, min_value = 0, max_value = 50, flags = CONFIG_NONE });
	}
}

RegisterAI(NewFeatureAI());
