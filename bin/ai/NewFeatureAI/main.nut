/* NewFeatureAI: a company that prefers the features this fork adds to those of the original game. */

require("route.nut");
require("line.nut");

class NewFeatureAI extends AIController {
	lines = null;
	serial = 0;      // Number of plans tried so far; it chooses the next one.
	plain_serial = 0; // The same for the plans of ordinary lines.
	failures = 0;    // Number of plans in a row that came to nothing.
	seen_failures = null;

	constructor() {
		this.lines = [];
		this.seen_failures = {};
	}

	function Start();
	function Save() { return { lines = this.lines, serial = this.serial, plain_serial = this.plain_serial }; }
	function Load(version, data) {
		if ("lines" in data) this.lines = data.lines;
		if ("serial" in data) this.serial = data.serial;
		if ("plain_serial" in data) this.plain_serial = data.plain_serial;
	}
}

/** What to build next. Companies start at different places in this list. */
NewFeatureAI.PLANS <- [
	{ name = "deck_bus",      rail = false, from = "deck",    to = "deck",    style = 1,  mail = false, bridge = false, tram = false, dig = false },
	{ name = "metro",         rail = true,  from = "under",   to = "under",   style = -1, mail = false, bridge = false, tram = false, dig = false, towns = true },
	{ name = "deck_freight",  rail = true,  from = "deck",    to = "deck",    style = 1,  mail = false, bridge = false, tram = false, dig = false, towns = false },
	{ name = "dug_bus",       rail = false, from = "surface", to = "under",   style = -1, mail = false, bridge = false, tram = false, dig = true },
	{ name = "bridge_bus",    rail = false, from = "deck",    to = "deck",    style = 1,  mail = false, bridge = true,  tram = false, dig = false },
	{ name = "under_mail",    rail = false, from = "under",   to = "under",   style = -1, mail = true,  bridge = false, tram = false, dig = true },
	{ name = "tram",          rail = false, from = "deck",    to = "under",   style = 0,  mail = false, bridge = false, tram = true,  dig = false },
	{ name = "mixed_freight", rail = true,  from = "under",   to = "deck",    style = 0,  mail = false, bridge = false, tram = false, dig = true, towns = false },
	{ name = "mixed_bus",     rail = false, from = "surface", to = "deck",    style = 0,  mail = false, bridge = false, tram = false, dig = true },
	{ name = "deck_metro",    rail = true,  from = "deck",    to = "under",   style = 0,  mail = false, bridge = false, tram = false, dig = true, towns = true },
];

/** Ordinary lines, for the lines that do not show a feature. They run on the ground, and leave it at most where the way is blocked. */
NewFeatureAI.PLAIN_PLANS <- [
	{ name = "plain_bus",     rail = false, mail = false, towns = true },
	{ name = "plain_freight", rail = true,  mail = false, towns = false },
	{ name = "plain_train",   rail = true,  mail = false, towns = true },
	{ name = "plain_truck",   rail = false, mail = false, towns = false },
	{ name = "plain_mail",    rail = false, mail = true,  towns = true },
];

/** Percentage of the lines that show a feature, for each value of the setting "usage". */
NewFeatureAI.FEATURE_SHARE <- [0, 0, 30, 70, 100];

function NewFeatureAI::Start()
{
	/* The game refuses names that are taken, so try a few. */
	if (AICompany.GetName(AICompany.COMPANY_SELF).find("新機能") == null) {
		for (local i = 1; i < 20 && !AICompany.SetName("新機能テスト " + i); ++i);
	}
	AICompany.SetAutoRenewStatus(true);
	Report("start", { company = AICompany.ResolveCompanyID(AICompany.COMPANY_SELF), lines = this.lines.len(), loaded = this.serial > 0 ? 1 : 0 });
	if (this.serial == 0) {
		this.serial = AICompany.ResolveCompanyID(AICompany.COMPANY_SELF) * 3;
		this.plain_serial = AICompany.ResolveCompanyID(AICompany.COMPANY_SELF);
	}

	local next_plan = 0;
	while (true) {
		AICompany.SetLoanAmount(AICompany.GetMaxLoanAmount());
		this.HandleEvents();
		this.CheckLines();
		this.RenewLine();
		if (this.lines.len() < this.GetSetting("max_lines") && AIDate.GetCurrentDate() >= next_plan) {
			local ok = this.BuildNextLine();
			this.failures = ok ? 0 : this.failures + 1;
			next_plan = AIDate.GetCurrentDate() + (ok ? 20 : 5);
		}
		/* An uneven interval, so that a vehicle going back and forth is not always seen at the same place. */
		this.Sleep(74 * 3 + AIBase.RandRange(74 * 4));
	}
}

function NewFeatureAI::Failed(plan, step, extra = {})
{
	extra.plan <- plan.name;
	extra.step <- step;
	Report("skipped", extra);
	return false;
}

function NewFeatureAI::IsPlain(line)
{
	return "plain" in line && line.plain;
}

/** Should the next line show a feature? Keeps to the share of the setting. */
function NewFeatureAI::WantsFeature()
{
	local share = this.FEATURE_SHARE[this.GetSetting("usage")];
	if (share == 0 || share == 100) return share == 100;
	local shown = 0;
	foreach (line in this.lines) if (!this.IsPlain(line)) ++shown;
	local wanted = (shown + 1) * 100 <= share * (this.lines.len() + 1);
	/* Where one kind finds no place at all, try the other one from time to time. */
	return this.failures % 10 == 9 ? !wanted : wanted;
}

function NewFeatureAI::ChoosePlan()
{
	local focus = this.GetSetting("focus");
	if (!this.WantsFeature()) {
		for (local i = 0; i < this.PLAIN_PLANS.len(); ++i) {
			local plan = clone this.PLAIN_PLANS[this.plain_serial++ % this.PLAIN_PLANS.len()];
			if (AIGameSettings.IsDisabledVehicleType(plan.rail ? AIVehicle.VT_RAIL : AIVehicle.VT_ROAD)) continue;
			plan.plain <- true;
			plan.layers <- this.GetSetting("usage") > 0;
			plan.from <- "surface";
			plan.to <- "surface";
			plan.style <- focus == 1 ? 1 : focus == 2 ? -1 : 0;
			plan.bridge <- false;
			plan.tram <- false;
			plan.dig <- false;
			return plan;
		}
		return null;
	}
	for (local i = 0; i < this.PLANS.len(); ++i) {
		local plan = this.PLANS[this.serial++ % this.PLANS.len()];
		if (focus == 1 && plan.style < 0 || focus == 2 && plan.style > 0) continue;
		if (AIGameSettings.IsDisabledVehicleType(plan.rail ? AIVehicle.VT_RAIL : AIVehicle.VT_ROAD)) continue;
		return plan;
	}
	return null;
}

/** The best engine for a cargo on the current road or rail type. */
function NewFeatureAI::BestEngine(rail, wagon, cargo)
{
	local engines = AIEngineList(rail ? AIVehicle.VT_RAIL : AIVehicle.VT_ROAD);
	local best = null;
	local best_score = -1;
	foreach (e, _ in engines) {
		if (!AIEngine.IsBuildable(e)) continue;
		local score;
		if (rail) {
			if (AIEngine.IsWagon(e) != wagon) continue;
			local type = AIRail.GetCurrentRailType();
			if (!AIEngine.CanRunOnRail(e, type) || (!wagon && !AIEngine.HasPowerOnRail(e, type))) continue;
			if (wagon) {
				if (!AIEngine.CanRefitCargo(e, cargo) && AIEngine.GetCargoType(e) != cargo) continue;
				score = max(1, AIEngine.GetCapacity(e));
			} else {
				if (!AIEngine.CanPullCargo(e, cargo)) continue;
				score = AIEngine.GetPower(e) + AIEngine.GetMaxSpeed(e) * 5;
			}
		} else {
			if (!AIRoad.RoadVehHasPowerOnRoad(AIEngine.GetRoadType(e), AIRoad.GetCurrentRoadType())) continue;
			if (!AIEngine.CanRefitCargo(e, cargo) && AIEngine.GetCargoType(e) != cargo) continue;
			score = max(1, AIEngine.GetCapacity(e)) * AIEngine.GetMaxSpeed(e);
		}
		if (score > best_score) {
			best_score = score;
			best = e;
		}
	}
	return best;
}

function NewFeatureAI::ChooseTransportType(plan)
{
	if (plan.rail) {
		foreach (type, _ in AIRailTypeList()) {
			if (!AIRail.IsRailTypeAvailable(type)) continue;
			AIRail.SetCurrentRailType(type);
			return true;
		}
		return false;
	}
	foreach (type, _ in AIRoadTypeList(plan.tram ? AIRoad.ROADTRAMTYPES_TRAM : AIRoad.ROADTRAMTYPES_ROAD)) {
		if (!AIRoad.IsRoadTypeAvailable(type)) continue;
		AIRoad.SetCurrentRoadType(type);
		return true;
	}
	return false;
}

function NewFeatureAI::CargoOfTowns(mail)
{
	local effect = mail ? AICargo.TE_MAIL : AICargo.TE_PASSENGERS;
	foreach (cargo, _ in AICargoList()) {
		if (AICargo.GetTownEffect(cargo) == effect) return cargo;
	}
	return null;
}

/** Two places and a cargo: { a, b, cargo } with the tiles of the places. */
function NewFeatureAI::ChoosePlaces(plan)
{
	local low = 14;
	local high = plan.rail ? 75 : 50;
	if (!("towns" in plan) || plan.towns) {
		local cargo = this.CargoOfTowns(plan.mail);
		if (cargo == null) return null;
		local towns = AITownList();
		towns.Valuate(AITown.GetPopulation);
		towns.KeepAboveValue(150);
		towns.KeepTop(25);
		towns.Valuate(AIBase.RandItem);
		foreach (a, _ in towns) {
			local others = null;
			local chosen = false;
			if (AICargo.GetDistributionType(cargo) == AICargo.DT_TOWN_DESTINATION) {
				/* Passengers only appear when they can reach a town of this list. */
				others = AITownList_Destination(a);
				chosen = true;
			} else {
				others = AITownList();
				others.Valuate(AITown.GetPopulation);
			}
			others.RemoveItem(a);
			others.Sort(AIList.SORT_BY_VALUE, AIList.SORT_DESCENDING);
			foreach (b, population in others) {
				local distance = AIMap.DistanceManhattan(AITown.GetLocation(a), AITown.GetLocation(b));
				if (population < 100 || distance < low || distance > high || this.IsServed(a, b, plan.name)) continue;
				if (chosen) Used("town_destination");
				return { a = a, b = b, a_tile = AITown.GetLocation(a), b_tile = AITown.GetLocation(b), cargo = cargo, name = AITown.GetName(a) + "-" + AITown.GetName(b) };
			}
		}
		return null;
	}

	local cargos = AICargoList();
	cargos.Valuate(AIBase.RandItem);
	foreach (cargo, _ in cargos) {
		if (!AICargo.IsFreight(cargo)) continue;
		local type = AICargo.GetDistributionType(cargo);
		local partners = type == AICargo.DT_PARTNERS_PREFERRED || type == AICargo.DT_PARTNERS_ONLY;
		local producers = AIIndustryList_CargoProducing(cargo);
		producers.Valuate(AIIndustry.GetLastMonthProduction, cargo);
		producers.KeepAboveValue(30);
		producers.Sort(AIList.SORT_BY_VALUE, AIList.SORT_DESCENDING);
		foreach (a, _ in producers) {
			local receivers = partners ? AIIndustryList_Partner(a, cargo) : AIIndustryList_CargoAccepting(cargo);
			if (!partners) receivers.Valuate(AIBase.RandItem);
			foreach (b, _ in receivers) {
				local distance = AIMap.DistanceManhattan(AIIndustry.GetLocation(a), AIIndustry.GetLocation(b));
				if (distance < low || distance > high || this.IsServed(a, b, plan.name)) continue;
				if (partners) Used("industry_partner");
				return { a = a, b = b, a_tile = AIIndustry.GetLocation(a), b_tile = AIIndustry.GetLocation(b), cargo = cargo, name = AIIndustry.GetName(a) + "-" + AIIndustry.GetName(b) };
			}
		}
	}
	return null;
}

function NewFeatureAI::IsServed(a, b, plan)
{
	foreach (line in this.lines) if (line.a == a && line.b == b && line.plan == plan) return true;
	return false;
}

/** Tiles on the ground that go when one of our lines is removed, so that other lines must not depend on them. */
function NewFeatureAI::OwnTiles()
{
	local result = {};
	foreach (line in this.lines) {
		foreach (p in line.tiles) if (p[2]) result[p[0]] <- true;
		if (!this.IsPlain(line)) continue;
		foreach (g in line.ground) if (g[0] == "depot") result[g[1]] <- true;
	}
	return result;
}

/** Sites for a terminal. An ordinary railway station that finds no room on the ground is built off it, where that is allowed. */
function NewFeatureAI::FindSites(plan, place, center, other, cargo, producer, avoid)
{
	local sites = this.FindSitesAt(plan, place, center, other, cargo, producer, avoid);
	if (sites.len() > 0 || avoid == null || !plan.rail || !plan.layers) return sites;
	return this.FindSitesAt(plan, plan.style < 0 ? "under" : "deck", center, other, cargo, producer, null);
}

/** Up to some sites for a terminal near a place, best first. The tiles to avoid are given for ordinary stations on the ground. */
function NewFeatureAI::FindSitesAt(plan, place, center, other, cargo, producer, avoid)
{
	local radius = AIStation.GetCoverageRadius(plan.rail ? AIStation.STATION_TRAIN :
			(AIRoad.GetRoadVehicleTypeForCargo(cargo) == AIRoad.ROADVEHTYPE_BUS ? AIStation.STATION_BUS_STOP : AIStation.STATION_TRUCK_STOP));
	local tiles = AITileList();
	local range = plan.rail ? 9 : 6;
	local cx = AIMap.GetTileX(center), cy = AIMap.GetTileY(center);
	for (local x = max(4, cx - range); x <= min(AIMap.GetMapSizeX() - 5, cx + range); ++x) {
		for (local y = max(4, cy - range); y <= min(AIMap.GetMapSizeY() - 5, cy + range); ++y) tiles.AddItem(AIMap.GetTileIndex(x, y), 0);
	}
	if (producer) {
		tiles.Valuate(AITile.GetCargoProduction, cargo, 1, 1, radius);
		tiles.KeepAboveValue(0);
	} else {
		tiles.Valuate(AITile.GetCargoAcceptance, cargo, 1, 1, radius);
		tiles.KeepAboveValue(7);
	}
	tiles.Sort(AIList.SORT_BY_VALUE, AIList.SORT_DESCENDING);

	/* Leave towards the other place first. */
	local dx = AIMap.GetTileX(other) - cx, dy = AIMap.GetTileY(other) - cy;
	local along_x = dx > 0 ? 2 : 0, along_y = dy > 0 ? 1 : 3;
	local dirs = abs(dx) > abs(dy) ? [along_x, along_y, (along_y + 2) & 3] : [along_y, along_x, (along_x + 2) & 3];

	local sites = [];
	local tests = 0;
	foreach (tile, _ in tiles) {
		foreach (dir in dirs) {
			if (avoid != null) {
				local t = this.PlainSite(plan, tile, dir, cargo, avoid);
				++tests;
				if (t == null) continue;
				sites.append(t);
				break;
			}
			local depth = 1 + AIBase.RandRange(2);
			local t = plan.rail ? Terminal.Rail(tile, dir, place, depth, 4) : Terminal.Road(tile, dir, place, depth);
			if (t == null) continue;
			++tests;
			if (Terminal.Test(t, cargo)) {
				sites.append(t);
				break;
			}
		}
		if (sites.len() >= 3 || tests > (avoid != null ? 800 : 250)) break;
	}
	return sites;
}

/** A station on the ground at a tile, or null when there is no room for it. */
function NewFeatureAI::PlainSite(plan, tile, dir, cargo, avoid)
{
	foreach (side in plan.rail ? [1] : [1, 3]) {
		local t = plan.rail ? Terminal.Rail(tile, dir, "surface", 0, 4, true) : Terminal.Street(tile, dir, side);
		if (t == null) continue;
		local taken = false;
		foreach (at in t.tiles) if (at in avoid) taken = true;
		if (!taken && Terminal.Test(t, cargo)) return t;
	}
	return null;
}

function NewFeatureAI::Wait(cost)
{
	if (AIGameSettings.IsValid("difficulty.infinite_money") && AIGameSettings.GetValue("difficulty.infinite_money")) return true;
	for (local i = 0; i < 40; ++i) {
		if (AICompany.GetBankBalance(AICompany.COMPANY_SELF) > cost) return true;
		this.HandleEvents();
		this.CheckLines();
		this.Sleep(74 * 10);
	}
	return false;
}

function NewFeatureAI::BuildNextLine()
{
	local plan = this.ChoosePlan();
	if (plan == null) return false;
	if (!this.ChooseTransportType(plan)) return this.Failed(plan, "no road or rail type");
	local places = this.ChoosePlaces(plan);
	if (places == null) return this.Failed(plan, "no places");
	local cargo = places.cargo;
	local engine = this.BestEngine(plan.rail, false, cargo);
	local wagon = plan.rail ? this.BestEngine(true, true, cargo) : null;
	if (engine == null || (plan.rail && wagon == null)) return this.Failed(plan, "no vehicle");

	local plain = "plain" in plan;
	local avoid = plain ? this.OwnTiles() : null;
	local from = this.FindSites(plan, plan.from, places.a_tile, places.b_tile, cargo, true, avoid);
	if (from.len() == 0) return this.Failed(plan, "no site", { place = plan.from });
	local to = this.FindSites(plan, plan.to, places.b_tile, places.a_tile, cargo, false, avoid);
	if (to.len() == 0) return this.Failed(plan, "no site", { place = plan.to });

	/* Find a way between the first pair of sites that has one. */
	local a = null, b = null, pieces = null;
	for (local i = 0; i < 3 && pieces == null; ++i) {
		a = from[i % from.len()];
		b = to[i % to.len()];
		local blocked = {};
		local overlap = false;
		foreach (t in a.tiles) blocked[t] <- true;
		foreach (t in b.tiles) {
			if (t in blocked) overlap = true;
			blocked[t] <- true;
		}
		if (overlap) continue;
		local goal_tile = a.rail ? b.rows[0].top() : b.junction;
		local margin = plain ? 4 : 0;
		local finder = RouteFinder(plan.rail, plan.style, min(a.level, b.level) - 3 - margin, max(a.level, b.level) + 4 + margin, blocked,
				plain ? { layers = plan.layers, avoid = avoid } : null);
		pieces = finder.Find({ tile = a.next, dir = a.dir, level = a.level, surface = a.place == "surface" },
				{ tile = goal_tile, dir = (b.dir + 2) & 3, level = b.level, surface = b.place == "surface" }, plain ? 6000 : 2500);
	}
	if (pieces == null) return this.Failed(plan, "no route", { from = Where(from[0].stop), to = Where(to[0].stop) });

	local cost = 0;
	{
		local test = AITestMode();
		local accounting = AIAccounting();
		foreach (p in pieces) BuildPiece(plan.rail, p);
		Terminal.Test(a, cargo);
		Terminal.Test(b, cargo);
		cost = accounting.GetCosts() + AIEngine.GetPrice(engine) * 4;
	}
	if (!this.Wait(cost * 5 / 4)) return this.Failed(plan, "too expensive", { cost = cost });

	return this.BuildLine(plan, places, a, b, pieces, engine, wagon);
}

function NewFeatureAI::BuildLine(plan, places, a, b, pieces, engine, wagon)
{
	local cargo = places.cargo;
	local line = { plan = plan.name, name = places.name, rail = plan.rail, a = places.a, b = places.b, tiles = [], dug = [], bridges = [], vehicles = [], watch = {}, loaded = {}, order = {}, arrived = {}, delivered = false,
			built = AIDate.GetCurrentDate(), income = 0, closing = 0, cargo = cargo, stations = [], ground = [], plain = "plain" in plan };
	local features = {};
	local failed = null;
	line.surface <- false;
	local grounded = 0;
	foreach (p in pieces) if (p.surface) ++grounded;
	line.surface = grounded > 0;
	if (line.plain) {
		/* The same holds where a station on the ground meets a deck. A line that never leaves the ground has no such place. */
		local on_ground = grounded > 0 || a.plain || b.plain;
		local off_ground = grounded < pieces.len() || !a.plain || !b.plain;
		line.surface = on_ground && off_ground;
	}

	foreach (t in [a, b]) {
		/* Note the tiles first: a terminal that fails half way has to be removed as well. */
		if (t.plain) line.ground.extend(Terminal.GroundOf(t));
		else foreach (tile in t.tiles) line.tiles.append([tile, t.level, t.place == "surface"]);
		failed = Terminal.Build(t, cargo);
		if (failed != null) break;
		if (t.place != "surface") {
			features[t.place + (plan.rail ? "_platform" : "_stop")] <- true;
			features[t.place + "_depot"] <- true;
			if (plan.rail) features[t.place + "_signal"] <- true;
		}
	}
	if (failed == null) {
		foreach (p in JoinPieces(pieces)) {
			local ok = line.plain ? Insist(function () : (plan, p) { return BuildPiece(plan.rail, p); }) : BuildPiece(plan.rail, p);
			if (!p.plain) foreach (tile in Line.TilesOf(p)) line.tiles.append(tile);
			else if (plan.rail) line.ground.append(["rail", Step(p.tile, p.dir + 2), p.tile, Step(p.tile, p.exit)]);
			if (!ok) {
				failed = "piece " + p.type + " at " + Where(p.tile) + " level " + p.level;
				break;
			}
			Line.CountFeatures(plan.rail, p, features);
		}
	}
	if (failed != null) {
		Report("build_failed", { plan = plan.name, step = failed, error = AIError.GetLastErrorString() });
		Line.Demolish(line);
		return false;
	}
	if (plan.tram) features["layered_tram"] <- true;
	if (plan.bridge) this.JoinBridge(line, pieces, features);
	if (plan.dig) this.DigAbove(line, pieces, features);

	line.stations = [Terminal.StationOf(a), Terminal.StationOf(b)];
	line.depot <- [a.depot, a.level, a.place == "surface"];
	if (!this.BuyVehicles(line, plan, a, b, engine, wagon, features)) {
		Line.Demolish(line);
		return false;
	}
	foreach (feature, _ in features) Used(feature);
	Report("built", { plan = plan.name, id = this.serial, tiles = pieces.len(), ground = grounded, vehicles = line.vehicles.len(), from = Where(a.stop), to = Where(b.stop), level_from = a.level, level_to = b.level });
	line.id <- this.serial;
	Report("route", { id = this.serial, route = RouteText(a, b, pieces) });
	this.lines.append(line);
	return true;
}

/** Replace part of an elevated road one level above flat ground by a road bridge, which joins it without a slope. */
function NewFeatureAI::JoinBridge(line, pieces, features)
{
	local run = [];
	local best = [];
	foreach (p in pieces) {
		local suits = p.type == Piece.FLAT && p.dir == p.exit && !p.surface && AITile.GetSlope(p.tile) == AITile.SLOPE_FLAT &&
				AITile.GetMinHeight(p.tile) == p.level - 1 && AITile.IsBuildable(p.tile);
		if (!suits || (run.len() > 0 && run[0].dir != p.dir)) run = [];
		if (suits) run.append(p);
		if (run.len() > best.len()) best = clone run;
	}
	if (best.len() < 5) return this.Failed({ name = line.plan }, "no place for a bridge");
	local first = best[1];
	local last = best[min(best.len() - 2, 7)];
	local bridges = AIBridgeList_Length(AIMap.DistanceManhattan(first.tile, last.tile) + 1);
	if (bridges.IsEmpty()) return this.Failed({ name = line.plan }, "no bridge type");
	bridges.Valuate(AIBridge.GetMaxSpeed);
	if (!AILayer.Demolish(first.tile, last.tile, first.level) || !AILayer.BuildRoadBridge(bridges.Begin(), first.tile, last.tile)) {
		local error = AIError.GetLastErrorString();
		Report("build_failed", { plan = line.plan, step = "bridge " + Where(first.tile) + " " + Where(last.tile), error = error });
		/* Put the road back, so that the line still works. */
		AILayer.BuildRoad(Step(first.tile, first.dir + 2), first.tile, Step(last.tile, first.dir), first.level);
		return;
	}
	line.bridges.append(first.tile);
	features["deck_to_bridge"] <- true;
}

/** Open some tiles above a road or railway that runs one level below flat ground. */
function NewFeatureAI::DigAbove(line, pieces, features)
{
	local dug = 0;
	foreach (p in pieces) {
		if (dug >= 5) break;
		if (p.type != Piece.FLAT || p.surface || AITile.GetSlope(p.tile) != AITile.SLOPE_FLAT || AITile.GetMinHeight(p.tile) != p.level + 1 || !AITile.IsBuildable(p.tile)) continue;
		if (!AILayer.DigTiles(p.tile, p.tile)) {
			Report("build_failed", { plan = line.plan, step = "dig " + Where(p.tile), error = AIError.GetLastErrorString() });
			continue;
		}
		line.dug.append(p.tile);
		features[line.rail ? "dug_rail" : "dug_road"] <- true;
		++dug;
	}
}

function NewFeatureAI::BuyVehicles(line, plan, a, b, engine, wagon, features)
{
	local count = plan.rail ? 2 : 4;
	/* Trains do not see each other across a piece of track on the ground between two layers, and would meet head on. */
	if (plan.rail && line.surface) count = 1;
	for (local i = 0; i < count; ++i) {
		local depot = a;
		/* Use the depot at the other end as well. */
		if (i == count - 1 && i > 0) depot = b;
		local surface = depot.place == "surface";
		local v = this.BuyAt(depot, engine, plan.rail || AIEngine.GetCargoType(engine) == line.cargo ? AICargo.CT_INVALID : line.cargo);
		if (!AIVehicle.IsValidVehicle(v)) {
			Report("build_failed", { plan = plan.name, step = "vehicle", error = AIError.GetLastErrorString() });
			continue;
		}
		if (plan.rail) this.AddWagons(line, depot, v, wagon);
		local unload = "towns" in plan && !plan.towns ? AIOrder.OF_UNLOAD | AIOrder.OF_NO_LOAD : AIOrder.OF_NONE;
		local ok = AILayer.AppendStationOrder(v, line.stations[0], AIOrder.OF_NON_STOP_INTERMEDIATE) &&
				AILayer.AppendStationOrder(v, line.stations[1], AIOrder.OF_NON_STOP_INTERMEDIATE | unload);
		/* One vehicle also calls at the depot. */
		if (ok && i == 0 && !surface) ok = AILayer.AppendDepotOrder(v, depot.depot, depot.level);
		if (!ok || !AIVehicle.StartStopVehicle(v)) {
			Report("build_failed", { plan = plan.name, step = "orders", error = AIError.GetLastErrorString() });
		}
		line.vehicles.append(v);
		this.Sleep(74);
	}
	return line.vehicles.len() > 0;
}

/** Buy a vehicle in the depot of a terminal, refitted unless the cargo is CT_INVALID. */
function NewFeatureAI::BuyAt(terminal, engine, cargo)
{
	if (terminal.place != "surface") return AILayer.BuildVehicle(terminal.depot, terminal.level, engine, cargo);
	return cargo == AICargo.CT_INVALID ? AIVehicle.BuildVehicle(terminal.depot, engine) : AIVehicle.BuildVehicleWithRefit(terminal.depot, engine, cargo);
}

function NewFeatureAI::AddWagons(line, depot, train, wagon)
{
	for (local i = 0; i < 12; ++i) {
		local cargo = AIEngine.GetCargoType(wagon) == line.cargo ? AICargo.CT_INVALID : line.cargo;
		local w = this.BuyAt(depot, wagon, cargo);
		if (!AIVehicle.IsValidVehicle(w)) {
			Report("build_failed", { plan = line.plan, step = "wagon", error = AIError.GetLastErrorString() });
			return;
		}
		if (AIVehicle.GetLength(train) + AIVehicle.GetLength(w) > depot.length * 16) {
			AIVehicle.SellWagonChain(w, 0);
			return;
		}
		if (!AIVehicle.MoveWagonChain(w, 0, train, AIVehicle.GetNumWagons(train) - 1)) {
			Report("build_failed", { plan = line.plan, step = "couple", error = AIError.GetLastErrorString() });
			AIVehicle.SellWagonChain(w, 0);
			return;
		}
	}
}

function NewFeatureAI::HandleEvents()
{
	while (AIEventController.IsEventWaiting()) {
		local e = AIEventController.GetNextEvent();
		switch (e.GetEventType()) {
			case AIEvent.ET_VEHICLE_CRASHED: {
				local c = AIEventVehicleCrashed.Convert(e);
				Report("crashed", { vehicle = c.GetVehicleID(), at = Where(c.GetCrashSite()), reason = c.GetCrashReason(), line = this.PlanOf(c.GetVehicleID()) });
				break;
			}
			case AIEvent.ET_VEHICLE_LOST: {
				local v = AIEventVehicleLost.Convert(e).GetVehicleID();
				if (AIVehicle.IsValidVehicle(v)) Report("lost", { vehicle = v, at = Where(AILayer.GetVehicleTile(v)), level = AILayer.GetVehicleLevel(v), line = this.PlanOf(v) });
				break;
			}
		}
	}
}

function NewFeatureAI::PlanOf(vehicle)
{
	foreach (line in this.lines) foreach (v in line.vehicles) if (v == vehicle) return line.plan;
	return "none";
}

/** Look for vehicles that stand still, and for lines that earn something. */
function NewFeatureAI::CheckLines()
{
	local today = AIDate.GetCurrentDate();
	foreach (line in this.lines) {
		foreach (v in line.vehicles) {
			if (!AIVehicle.IsValidVehicle(v)) continue;
			local tile = AILayer.GetVehicleTile(v);
			/* Loaded once and empty again: the cargo has arrived somewhere. */
			if (AIVehicle.GetCargoLoad(v, line.cargo) > 0) line.loaded[v] <- true;
			else if (v in line.loaded) line.delivered = true;
			/* The order moves on when the vehicle has arrived, so this shows which ends it has reached. */
			local order = AIOrder.ResolveOrderPosition(v, AIOrder.ORDER_CURRENT);
			if (v in line.order && line.order[v] != order && line.order[v] < 2) line.arrived[line.order[v]] <- true;
			line.order[v] <- order;
			local state = AIVehicle.GetState(v);
			/* A vehicle on a short line can be back at the same place at every look, but then it earns something in between. */
			local profit = AIVehicle.GetProfitThisYear(v);
			local moving = state != AIVehicle.VS_RUNNING || !(v in line.watch) || line.watch[v][0] != tile || profit > line.watch[v][4];
			if (moving) {
				line.watch[v] <- [tile, today, false, 0, profit];
			} else if (++line.watch[v][3] >= 15 && today - line.watch[v][1] > 120 && !line.watch[v][2]) {
				/* Several looks are needed: building a line can take months, and a vehicle comes back to the same place. */
				line.watch[v][2] = true;
				Report("stuck", { vehicle = v, at = Where(tile), level = AILayer.GetVehicleLevel(v), line = line.plan, id = line.id, days = today - line.watch[v][1] });
			}
		}
		/* The first delivery shows that the whole line works. */
		if (line.income == 0) {
			if (this.HasDelivered(line)) {
				line.income = today;
				Report("running", { plan = line.plan, id = line.id, days = today - line.built });
			}
			if (line.income == 0 && today - line.built > 500) {
				line.income = -1;
				local at = "";
				foreach (v in line.vehicles) at += Where(AILayer.GetVehicleTile(v)) + "," + AILayer.GetVehicleLevel(v) + " ";
				/* Vehicles that reach both ends and still carry nothing found no cargo, which is no fault of the line:
				 * the station may have no houses around it, or nobody there wants to go to the other end. */
				Report(line.arrived.len() == 2 ? "no_cargo" : "no_delivery", { at = at, plan = line.plan, id = line.id, from = AIBaseStation.GetName(line.stations[0]), to = AIBaseStation.GetName(line.stations[1]) });
			}
		}
	}
}

/** A station gets a rating for a cargo when a vehicle has loaded it there. The towns at both ends have passengers and mail,
 * and the vehicles start at the station that they call at first, so a rating at the other end shows that one has made the journey. */
function NewFeatureAI::HasDelivered(line)
{
	if (line.delivered) return true;
	if (!AIStation.IsValidStation(line.stations[0]) || !AIStation.IsValidStation(line.stations[1])) return false;
	if (!AIStation.HasCargoRating(line.stations[0], line.cargo)) return false;
	if (AIStation.HasCargoRating(line.stations[1], line.cargo)) return true;
	foreach (v in line.vehicles) {
		if (AIVehicle.IsValidVehicle(v) && (AIVehicle.GetProfitThisYear(v) > 0 || AIVehicle.GetProfitLastYear(v) > 0)) return true;
	}
	return false;
}

/** Remove the oldest line after some years: this tests removal, and makes room for a new one. */
function NewFeatureAI::RenewLine()
{
	local years = this.GetSetting("renew_years");
	if (years == 0) return;
	local today = AIDate.GetCurrentDate();
	foreach (i, line in this.lines) {
		if (line.closing == 0) {
			if (today - line.built < years * 365) continue;
			line.closing = today;
			line.sent <- 0;
		}
		local left = [];
		local refused = false;
		foreach (v in line.vehicles) {
			if (!AIVehicle.IsValidVehicle(v)) continue;
			if (AIVehicle.IsStoppedInDepot(v)) {
				if (AIVehicle.SellVehicle(v)) continue;
			} else if (!AIOrder.IsGotoDepotOrder(v, AIOrder.ORDER_CURRENT) || (AIOrder.GetOrderFlags(v, AIOrder.ORDER_CURRENT) & AIOrder.OF_STOP_IN_DEPOT) == 0) {
				/* A vehicle that is turning round refuses for a moment. */
				if (!AIVehicle.SendVehicleToDepot(v) && line.sent == 0 && today - line.closing > 60) {
					refused = true;
					Report("depot_refused", { vehicle = v, line = line.plan, at = Where(AILayer.GetVehicleTile(v)), level = AILayer.GetVehicleLevel(v), error = AIError.GetLastErrorString() });
				}
			}
			left.append(v);
		}
		line.vehicles = left;
		if (refused) line.sent = 1;
		if (left.len() > 0) {
			if (today - line.closing > 400) {
				foreach (v in left) Report("depot_not_reached", { vehicle = v, line = line.plan, id = line.id, at = Where(AILayer.GetVehicleTile(v)), level = AILayer.GetVehicleLevel(v) });
				/* Give up on this line, but keep it: it can still be looked at in the saved game. */
				line.built = today + 100000;
				line.closing = 0;
			}
			return;
		}
		local remains = Line.Demolish(line);
		Report("removed", { plan = line.plan, id = line.id, left = remains });
		if (remains == 0 && !this.IsPlain(line)) Used(line.rail ? "remove_rail" : "remove_road");
		this.lines.remove(i);
		return;
	}
}
