/* An AI that builds the railway that is drawn in a plan. */

class PlanAI extends AIInfo {
	function GetAuthor()      { return "openttd-patches"; }
	function GetName()        { return "PlanAI"; }
	function GetShortName()   { return "PLAI"; }
	function GetDescription() { return "地図に描かれた計画(公表したもの、実際の地図の鉄道の下書き)に沿って単線を敷き、沿線の町に駅を置いて列車を走らせるAIです。"; }
	function GetVersion()     { return 1; }
	function GetAPIVersion()  { return "16"; }
	function GetDate()        { return "2027-01-03"; }
	function CreateInstance() { return "PlanAI"; }
	function UseAsRandomAI()  { return false; }

	function GetSettings() {
		AddSetting({ name = "max_stations", description = "1本の路線に置く駅の数の上限", default_value = 10, min_value = 2, max_value = 40, flags = CONFIG_INGAME });
		AddSetting({ name = "spacing", description = "駅と駅の間の最小のマス数", default_value = 15, min_value = 8, max_value = 100, flags = CONFIG_NONE });
		AddSetting({ name = "deviation", description = "計画の線から離れてよいマス数", default_value = 6, min_value = 2, max_value = 15, flags = CONFIG_NONE });
	}
}

RegisterAI(PlanAI());
