/* PlanAI: builds the railway that is drawn in a plan, with stations at the towns along it and a train. */

require("track.nut");

class PlanAI extends AIController {
	static PLATFORM = 4;     ///< Length of a platform in tiles.
	static SPARE = 6;        ///< Length of the track that is laid beyond the last platform.
	static TOWN_RANGE = 14;  ///< Distance between a town and the line.

	railway = null;          ///< What has been built; see BuildFirst.
	line = null;             ///< Tiles of the line that is being built, from the plan.
	cargo = null;
	failed = null;           ///< Lines that cannot be built, by their key.
	told = null;             ///< The last message, so that it is not repeated.

	constructor() {
		this.failed = {};
	}

	function Save() { return { railway = this.railway, failed = this.failed }; }
	function Load(version, data) {
		if ("railway" in data) this.railway = data.railway;
		if ("failed" in data) this.failed = data.failed;
	}
}

/** Report something for the test. The fields are "key=value". */
function Report(event, fields = {})
{
	local text = "PLAI|" + event;
	foreach (key, value in fields) text += "|" + key + "=" + value;
	AILog.Info(text);
}

/** Tell the player something, but not twice in a row. */
function PlanAI::Tell(text)
{
	if (this.told == text) return;
	this.told = text;
	AILog.Info(text);
}

function PlanAI::Start()
{
	for (local i = 1; i < 20 && AICompany.GetName(AICompany.COMPANY_SELF).find("計画鉄道") == null; ++i) AICompany.SetName(i == 1 ? "計画鉄道" : "計画鉄道 " + i);
	AICompany.SetAutoRenewStatus(true);
	foreach (cargo, _ in AICargoList()) {
		if (AICargo.GetTownEffect(cargo) == AICargo.TE_PASSENGERS) {
			this.cargo = cargo;
			break;
		}
	}
	Report("start", { loaded = this.railway != null ? 1 : 0 });
	if (this.railway != null) this.line = this.FindLineAgain();

	while (true) {
		AICompany.SetLoanAmount(AICompany.GetMaxLoanAmount());
		this.HandleEvents();
		if (this.cargo != null && this.SelectRailType()) {
			if (this.railway == null) {
				this.BuildFirst();
			} else {
				this.CheckTrain();
				if (this.line != null && !this.railway.complete) this.Extend();
			}
		}
		for (local day = 0; day < 10; ++day) {
			this.Sleep(74);
			this.HandleEvents();
		}
	}
}

/* ---- Trains ---- */

/** The best engine, or wagon, for the passengers on a rail type. */
function PlanAI::BestEngine(type, wagon, budget)
{
	local best = null, best_score = -1;
	foreach (e, _ in AIEngineList(AIVehicle.VT_RAIL)) {
		if (!AIEngine.IsBuildable(e) || AIEngine.IsWagon(e) != wagon || !AIEngine.CanRunOnRail(e, type)) continue;
		if (AIEngine.GetPrice(e) > budget) continue;
		local score;
		if (wagon) {
			if (!AIEngine.CanRefitCargo(e, this.cargo) && AIEngine.GetCargoType(e) != this.cargo) continue;
			score = AIEngine.GetCapacity(e);
			if (score <= 0) continue;
		} else {
			if (!AIEngine.HasPowerOnRail(e, type) || !AIEngine.CanPullCargo(e, this.cargo)) continue;
			score = min(AIEngine.GetPower(e), 2000) + AIEngine.GetMaxSpeed(e) * 5;
		}
		if (score > best_score) {
			best_score = score;
			best = e;
		}
	}
	return best;
}

function PlanAI::SelectRailType()
{
	if (this.railway != null) {
		AIRail.SetCurrentRailType(this.railway.rail_type);
		return true;
	}
	foreach (type, _ in AIRailTypeList()) {
		if (!AIRail.IsRailTypeAvailable(type) || this.BestEngine(type, false, 1 << 30) == null || this.BestEngine(type, true, 1 << 30) == null) continue;
		AIRail.SetCurrentRailType(type);
		return true;
	}
	this.Tell("旅客列車に使える車両がまだありません。");
	return false;
}

/** The money for a train. */
function PlanAI::TrainBudget()
{
	return max(40000, AICompany.GetMaxLoanAmount() / 5);
}

function PlanAI::BuyTrain()
{
	local r = this.railway;
	local type = AIRail.GetCurrentRailType();
	local engine = this.BestEngine(type, false, this.TrainBudget() / 2);
	local wagon = this.BestEngine(type, true, 1 << 30);
	if (engine == null || wagon == null) return false;
	local train = AIVehicle.BuildVehicle(r.depot, engine);
	if (!AIVehicle.IsValidVehicle(train)) return false;
	if (AIEngine.GetCapacity(engine) > 0 && AIEngine.GetCargoType(engine) != this.cargo) AIVehicle.RefitVehicle(train, this.cargo);
	for (local i = 0; i < 12; ++i) {
		local w = AIEngine.GetCargoType(wagon) == this.cargo ? AIVehicle.BuildVehicle(r.depot, wagon) : AIVehicle.BuildVehicleWithRefit(r.depot, wagon, this.cargo);
		if (!AIVehicle.IsValidVehicle(w)) break;
		if (AIVehicle.GetLength(train) + AIVehicle.GetLength(w) > PLATFORM * 16 || !AIVehicle.MoveWagonChain(w, 0, train, AIVehicle.GetNumWagons(train) - 1)) {
			AIVehicle.SellWagonChain(w, 0);
			break;
		}
	}
	if (AIVehicle.GetCapacity(train, this.cargo) == 0) {
		AIVehicle.SellVehicle(train);
		return false;
	}
	r.train = train;
	this.SetOrders();
	if (!AIVehicle.StartStopVehicle(train)) AILog.Warning("列車を出発させられません: " + AIError.GetLastErrorString());
	Report("train", { length = AIVehicle.GetLength(train), wagons = AIVehicle.GetNumWagons(train) });
	return true;
}

/** To the end of the line and back, calling at every station. */
function PlanAI::SetOrders()
{
	local r = this.railway;
	local calls = [];
	foreach (s in r.stations) calls.append(s.tile);
	for (local i = r.stations.len() - 2; i > 0; --i) calls.append(r.stations[i].tile);
	/* Keep going to the same station while the list changes. */
	local target = null;
	local current = AIOrder.ResolveOrderPosition(r.train, AIOrder.ORDER_CURRENT);
	if (AIOrder.IsValidVehicleOrder(r.train, current)) target = AIStation.GetStationID(AIOrder.GetOrderDestination(r.train, current));
	while (AIOrder.GetOrderCount(r.train) > 0 && AIOrder.RemoveOrder(r.train, 0));
	foreach (tile in calls) {
		if (!AIOrder.AppendOrder(r.train, tile, AIOrder.OF_NON_STOP_INTERMEDIATE)) AILog.Warning("列車に行き先を指示できません: " + AIError.GetLastErrorString());
	}
	foreach (i, tile in calls) {
		if (target != null && AIStation.GetStationID(tile) == target) {
			AIOrder.SkipToOrder(r.train, i);
			break;
		}
	}
}

function PlanAI::CheckTrain()
{
	local r = this.railway;
	if (r.train == null || !AIVehicle.IsValidVehicle(r.train)) {
		r.train = null;
		if (AICompany.GetBankBalance(AICompany.COMPANY_SELF) > this.TrainBudget()) this.BuyTrain();
		return;
	}
	if (!r.running && AIVehicle.GetProfitThisYear(r.train) + AIVehicle.GetProfitLastYear(r.train) > 0) {
		r.running = true;
		Report("running", { days = AIDate.GetCurrentDate() - r.built });
		this.Tell("列車が利益を出し始めました。");
	}
	/* A station gets a rating when the train has loaded there. */
	if (r.complete && !r.served) {
		r.served = true;
		local missing = "";
		foreach (s in r.stations) {
			if (AIStation.HasCargoRating(AIStation.GetStationID(s.tile), this.cargo)) continue;
			r.served = false;
			missing += Where(s.tile) + " ";
		}
		if (!r.served && AIDate.GetCurrentDate() - r.finished > 700) {
			r.finished = AIDate.GetCurrentDate();
			Report("unserved", { missing = missing, train = Where(AIVehicle.GetLocation(r.train)), state = AIVehicle.GetState(r.train), order = AIOrder.ResolveOrderPosition(r.train, AIOrder.ORDER_CURRENT) });
		}
		if (r.served) Report("served", { stations = r.stations.len(), profit = AIVehicle.GetProfitLastYear(r.train) });
	}
}

function PlanAI::HandleEvents()
{
	while (AIEventController.IsEventWaiting()) {
		local e = AIEventController.GetNextEvent();
		switch (e.GetEventType()) {
			case AIEvent.ET_VEHICLE_CRASHED:
				Report("crashed", { at = Where(AIEventVehicleCrashed.Convert(e).GetCrashSite()) });
				break;
			case AIEvent.ET_VEHICLE_LOST: {
				local v = AIEventVehicleLost.Convert(e).GetVehicleID();
				if (!AIVehicle.IsValidVehicle(v)) break;
				Report("lost", { at = Where(AIVehicle.GetLocation(v)), order = AIOrder.ResolveOrderPosition(v, AIOrder.ORDER_CURRENT), state = AIVehicle.GetState(v), days = AIDate.GetCurrentDate() - this.railway.built });
				break;
			}
		}
	}
}

/* ---- Lines of the plans ---- */

/** Names the line by what does not change when other plans are drawn. */
function LineKey(plan, points)
{
	return plan + ":" + points[0] + ":" + points.top() + ":" + points.len();
}

/**
 * The lines of a plan, as arrays of points. Lines that meet at their ends are joined, because one railway is
 * often drawn in many parts; where there is a choice, the one that goes on most straight is taken.
 */
function PlanAI::GetLines(plan)
{
	local parts = [];
	for (local i = 0; i < AIPlan.GetLineCount(plan) && i < 400; ++i) {
		local points = [];
		for (local j = 0; j < AIPlan.GetLineLength(plan, i); ++j) points.append(AIPlan.GetLineTile(plan, i, j));
		if (points.len() < 2) continue;
		local length = 0;
		for (local j = 1; j < points.len(); ++j) length += AIMap.DistanceManhattan(points[j - 1], points[j]);
		parts.append({ points = points, length = length, used = false });
	}
	parts.sort(function (a, b) { return b.length - a.length; });

	local result = [];
	foreach (first in parts) {
		if (first.used) continue;
		first.used = true;
		local points = clone first.points;
		for (local side = 0; side < 2; ++side) {
			while (true) {
				local end = points.top();
				local before = points[max(0, points.len() - 6)];
				local dx = AIMap.GetTileX(end) - AIMap.GetTileX(before), dy = AIMap.GetTileY(end) - AIMap.GetTileY(before);
				local best = null, best_score = 0.3, best_points = null;
				foreach (part in parts) {
					if (part.used) continue;
					for (local k = 0; k < 2; ++k) {
						local p = part.points;
						if (AIMap.DistanceManhattan(k == 0 ? p[0] : p.top(), end) > 3) continue;
						local q = clone p;
						if (k == 1) q.reverse();
						local to = q[min(q.len() - 1, 5)];
						local ex = AIMap.GetTileX(to) - AIMap.GetTileX(q[0]), ey = AIMap.GetTileY(to) - AIMap.GetTileY(q[0]);
						local size = sqrt((dx * dx + dy * dy).tofloat() * (ex * ex + ey * ey));
						local score = size > 0 ? (dx * ex + dy * ey) / size : 0;
						if (score > best_score) {
							best = part;
							best_score = score;
							best_points = q;
						}
					}
				}
				if (best == null) break;
				best.used = true;
				points.extend(best_points);
			}
			points.reverse();
		}
		result.append(points);
	}
	return result;
}

/** After loading a game: the line that the railway follows, or null when the plan has been changed. */
function PlanAI::FindLineAgain()
{
	if (!AIPlan.IsValidPlan(this.railway.plan)) return null;
	foreach (points in this.GetLines(this.railway.plan)) if (LineKey(this.railway.plan, points) == this.railway.key) return FillLine(points);
	return null;
}

/* ---- Stations ---- */

/** The towns near a line, in the order of the line: { town, place }. */
function PlanAI::TownsAlong(line)
{
	local result = [];
	foreach (town, _ in AITownList()) {
		local at = AITown.GetLocation(town);
		local best = TOWN_RANGE + 1, place = null;
		for (local i = 0; i < line.len(); ++i) {
			local d = AIMap.DistanceManhattan(at, line[i]);
			if (d < best) {
				best = d;
				place = i;
			} else if (d > best + 2 && d > TOWN_RANGE) {
				/* No tile that is nearer can come before this one. */
				i += d - max(best, TOWN_RANGE) - 1;
			}
		}
		if (place != null) result.append({ town = town, place = place });
	}
	result.sort(function (a, b) { return a.place - b.place; });
	return result;
}

/** The best place for a platform on the line near a town, as a station that can be given to BuildStation; null when there is none. */
function PlanAI::FindSite(town, place)
{
	local line = this.line;
	local corridor = Corridor(line, place - 20, place + 20, 10);
	local radius = AIStation.GetCoverageRadius(AIStation.STATION_TRAIN);
	local center = AITown.GetLocation(town);
	local sites = [];
	local test = AITestMode();
	foreach (tile, distance in corridor.distance) {
		if (AIMap.DistanceManhattan(tile, center) > 20 || !AITile.IsBuildable(tile)) continue;
		local at = corridor.place[tile];
		local p = line[max(0, at - 6)], q = line[min(line.len() - 1, at + 6)];
		local tx = AIMap.GetTileX(q) - AIMap.GetTileX(p), ty = AIMap.GetTileY(q) - AIMap.GetTileY(p);
		/* The track goes through the platform in the direction of the line. */
		for (local axis = 0; axis < 2; ++axis) {
			local along = axis == 0 ? tx : ty;
			if (abs(along) * 2 < abs(axis == 0 ? ty : tx) || along == 0) continue;
			local x = AIMap.GetTileX(tile), y = AIMap.GetTileY(tile);
			local w = axis == 0 ? PLATFORM : 1, h = axis == 0 ? 1 : PLATFORM;
			local accepted = AITile.GetCargoAcceptance(tile, this.cargo, w, h, radius);
			if (accepted < 8) continue;
			local score = (accepted + AITile.GetCargoProduction(tile, this.cargo, w, h, radius)) * 10 - distance * 25;

			local dir = axis == 0 ? (tx > 0 ? 2 : 0) : (ty > 0 ? 1 : 3);
			/* The first tile in the direction of the line. */
			local forward = dir == 2 || dir == 1;
			local first = forward ? tile : Step(tile, (dir + 2) & 3, PLATFORM - 1);
			if (first == AIMap.TILE_INVALID) continue;
			/* Some tiles at both ends have to be free, for the track and the depot. */
			local free = true;
			for (local i = -3; i < PLATFORM + 3 && free; ++i) {
				local t = Step(first, dir, i);
				free = t != AIMap.TILE_INVALID && AITile.IsBuildable(t) && (i < 0 || i >= PLATFORM || t in corridor.distance);
			}
			if (!free) continue;
			sites.append({ score = score, station = { town = town, place = at, tile = first, dir = dir } });
		}
	}
	sites.sort(function (a, b) { return b.score - a.score; });

	/* Houses can surround a place, so look whether a track can leave it at both ends. */
	local around = Corridor(line, place - 60, place + 60, this.GetSetting("deviation") * 3);
	foreach (i, site in sites) {
		local s = site.station;
		if (!this.BuildStation(s) || !CanLayEnds(s)) continue;
		if (!CanLeave(around, s, Step(s.tile, s.dir, PLATFORM), 1) || !CanLeave(around, s, Step(s.tile, s.dir + 2), -1)) continue;
		Report("site", { at = Where(s.tile), tries = i + 1 });
		return s;
	}
	Report("no_site", { town = AITown.GetName(town), sites = sites.len() });
	return null;
}

/** Whether straight track can be laid at both ends of a platform: some slopes do not allow it. */
function CanLayEnds(s)
{
	for (local i = -3; i < PlanAI.PLATFORM + 3; ++i) {
		if (i == 0) i = PlanAI.PLATFORM;
		if (!AIRail.BuildRail(Step(s.tile, s.dir, i - 1), Step(s.tile, s.dir, i), Step(s.tile, s.dir, i + 1))) return false;
	}
	return true;
}

/**
 * Whether there is free land from a station to some distance along the line, in the direction of the sign. This only
 * looks at the land, which is much faster than to search for a track. Roads have to be crossed straight.
 */
function CanLeave(corridor, station, start, sign)
{
	if (!(start in corridor.distance)) return false;
	/* The end of the line counts as well. */
	local goal = max(0, min(corridor.line.len() - 1, corridor.place[start] + sign * 25));
	local seen = {};
	for (local i = 0; i < PlanAI.PLATFORM; ++i) seen[Step(station.tile, station.dir, i)] <- true;
	seen[start] <- true;
	local open = [start];
	while (open.len() > 0) {
		local tile = open.pop();
		if ((corridor.place[tile] - goal) * sign >= 0) return true;
		for (local dir = 0; dir < 4; ++dir) {
			local next = Step(tile, dir);
			for (local i = 0; i < 4 && next != AIMap.TILE_INVALID && !AITile.IsBuildable(next); ++i) {
				next = AITile.HasTransportType(next, AITile.TRANSPORT_ROAD) || AITile.IsWaterTile(next) ? Step(next, dir) : AIMap.TILE_INVALID;
			}
			if (next == AIMap.TILE_INVALID || next in seen || !(next in corridor.distance) || !AITile.IsBuildable(next)) continue;
			seen[next] <- true;
			open.append(next);
		}
	}
	return false;
}

function PlanAI::BuildStation(s)
{
	local last = Step(s.tile, s.dir, PLATFORM - 1);
	return AIRail.BuildRailStation(min(s.tile, last), (s.dir & 1) == 0 ? AIRail.RAILTRACK_NE_SW : AIRail.RAILTRACK_NW_SE, 1, PLATFORM, AIStation.STATION_NEW);
}

function RemoveStation(s)
{
	AIRail.RemoveRailStationTileRectangle(s.tile, Step(s.tile, s.dir, PlanAI.PLATFORM - 1), false);
}

/** All stations of the line, in its order and not too near to each other. Larger towns go first. */
function PlanAI::ChooseStations()
{
	local towns = this.TownsAlong(this.line);
	towns.sort(function (a, b) { return AITown.GetPopulation(b.town) - AITown.GetPopulation(a.town); });
	local stations = [];
	local limit = this.GetSetting("max_stations");
	foreach (t in towns) {
		if (stations.len() >= limit) break;
		local near = false;
		foreach (s in stations) if (abs(s.place - t.place) < this.GetSetting("spacing")) near = true;
		if (near) continue;
		local site = this.FindSite(t.town, t.place);
		if (site != null) stations.append(site);
	}
	/* The places are only known now, so look at the distances again. */
	stations.sort(function (a, b) { return a.place - b.place; });
	for (local i = 1; i < stations.len();) {
		if (stations[i].place - stations[i - 1].place >= 8) ++i;
		else stations.remove(i);
	}
	return stations;
}

/* ---- Construction ---- */

/**
 * The straight track beyond a platform at the end of the railway, as tiles. It is only there so that the town leaves
 * space to extend the railway, and is replaced by the real track then.
 */
function GetSpareTrack(s, forward)
{
	local result = [];
	local dir = forward ? s.dir : (s.dir + 2) & 3;
	local tile = forward ? Step(s.tile, dir, PlanAI.PLATFORM) : Step(s.tile, dir);
	while (result.len() < PlanAI.SPARE) {
		local next = Step(tile, dir);
		if (next == AIMap.TILE_INVALID || !AIRail.IsRailTile(tile) || !AIRail.AreTilesConnected(Step(tile, dir + 2), tile, next)) break;
		result.append(tile);
		tile = next;
	}
	return result;
}

function LaySpareTrack(s, forward)
{
	local dir = forward ? s.dir : (s.dir + 2) & 3;
	local tile = forward ? Step(s.tile, dir, PlanAI.PLATFORM) : Step(s.tile, dir);
	for (local i = 0; i < PlanAI.SPARE; ++i) {
		local next = Step(tile, dir);
		if (next == AIMap.TILE_INVALID || !AITile.IsBuildable(tile) || !AIRail.BuildRail(Step(tile, dir + 2), tile, next)) break;
		tile = next;
	}
}

/** Returns whether all of it is gone: the train can stand on it. */
function RemoveSpareTrack(s, forward)
{
	local dir = forward ? s.dir : (s.dir + 2) & 3;
	local tiles = GetSpareTrack(s, forward);
	tiles.reverse();
	foreach (tile in tiles) {
		local ok = false;
		for (local attempt = 0; attempt < 50 && !ok; ++attempt) {
			ok = AIRail.RemoveRail(Step(tile, dir + 2), tile, Step(tile, dir));
			if (!ok) AIController.Sleep(20);
		}
		if (!ok) return false;
	}
	return true;
}

/** Find the track from one station to the next one. */
function PlanAI::FindTrack(a, b)
{
	local blocked = {};
	foreach (s in [a, b]) for (local i = 0; i < PLATFORM; ++i) blocked[Step(s.tile, s.dir, i)] <- true;
	local start = Step(a.tile, a.dir, PLATFORM), goal = b.tile;
	local spare = {};
	foreach (tile in GetSpareTrack(a, true)) spare[tile] <- true;
	foreach (tile in GetSpareTrack(b, false)) spare[tile] <- true;
	/* Towns can be in the way, so go farther round when nothing is found near the line. */
	foreach (factor in [1, 2, 3]) {
		local corridor = Corridor(this.line, a.place - 8 * factor, b.place + 8 * factor, this.GetSetting("deviation") * factor);
		if (!(start in corridor.distance) || !(goal in corridor.distance)) continue;
		local finder = TrackFinder(corridor, blocked, spare);
		local parts = finder.Find(start, a.dir, goal, b.dir);
		Report("search", { from = Where(a.tile), to = Where(b.tile), width = factor, steps = finder.steps, parts = parts == null ? -1 : parts.len() });
		if (parts != null) return parts;
	}
	return null;
}

/** The price of a track with the stations that are new. */
function PlanAI::GetCost(parts, stations)
{
	local test = AITestMode();
	local accounting = AIAccounting();
	foreach (p in parts) BuildPart(p);
	foreach (s in stations) this.BuildStation(s);
	return accounting.GetCosts() * 11 / 10;
}

/** How far the track is from the plan. */
function PlanAI::DescribeTrack(parts, a, b)
{
	local corridor = Corridor(this.line, a.place - 24, b.place + 24, this.GetSetting("deviation") * 3);
	local bridges = 0, tunnels = 0, far = 0, total = 0;
	foreach (p in parts) {
		if (p.type == Part.BRIDGE) ++bridges;
		if (p.type == Part.TUNNEL) ++tunnels;
		far = max(far, corridor.distance[p.tile]);
		total += corridor.distance[p.tile];
	}
	return { tiles = parts.len(), bridges = bridges, tunnels = tunnels, far = far, mean = parts.len() == 0 ? 0 : (total * 10 / parts.len()) / 10.0 };
}

/** Put a depot beside a straight piece of the track. Returns its tile, or null. */
function PlanAI::BuildDepot(parts)
{
	foreach (i, p in parts) {
		if (p.type != Part.TRACK || p.dir != p.exit) continue;
		/* With a curve next to it, the train would have to make a turn of 90 degrees. */
		if (i > 0 && parts[i - 1].dir != p.dir || i + 1 < parts.len() && parts[i + 1].exit != p.exit) continue;
		if (AITile.HasTransportType(p.tile, AITile.TRANSPORT_ROAD)) continue;
		foreach (side in [1, 3]) {
			local depot = Step(p.tile, p.dir + side);
			if (depot == AIMap.TILE_INVALID || !AITile.IsBuildable(depot)) continue;
			local back = Step(p.tile, p.dir + 2), front = Step(p.tile, p.dir);
			if (!AIRail.BuildRailDepot(depot, p.tile)) continue;
			/* The train can leave in both directions. */
			if (AIRail.BuildRail(depot, p.tile, front) && AIRail.BuildRail(depot, p.tile, back)) return depot;
			AIRail.RemoveRail(depot, p.tile, front);
			AITile.DemolishTile(depot);
		}
	}
	return null;
}

/** Choose a line and build its first part, between the two stations next to each other that have the most people. */
function PlanAI::BuildFirst()
{
	local plans = AIPlanList();
	if (plans.IsEmpty()) return this.Tell("計画がありません。「計画一覧表」で計画を描いて「公表にする」を押すと、線路を敷きます。");
	/* The plans of the companies first, the newest one before the others. Then the real railways, the main lines before the others. */
	plans.Sort(AIList.SORT_BY_ITEM, AIList.SORT_DESCENDING);
	local drawn = [], real = [];
	foreach (plan, _ in plans) {
		if (AIPlan.GetOwner(plan) == AICompany.COMPANY_INVALID) real.insert(0, plan);
		else drawn.append(plan);
	}
	drawn.extend(real);
	local poor = false;
	foreach (plan in drawn) {
		if (!AIPlan.IsValidPlan(plan)) continue;
		foreach (points in this.GetLines(plan)) {
			local key = LineKey(plan, points);
			if (key in this.failed) continue;
			this.line = FillLine(points);
			local result = this.line.len() < this.GetSetting("spacing") ? "線が短すぎます" : this.BuildFirstOf(plan, key);
			if (result == null) return;
			if (result == "money") {
				poor = true;
				continue;
			}
			this.failed[key] <- true;
			Report("skipped", { plan = plan, length = this.line.len(), why = result });
			AILog.Info("計画「" + AIPlan.GetName(plan) + "」の線(" + Where(points[0]) + " から " + Where(points.top()) + ")は見送ります: " + result);
		}
	}
	this.Tell(poor ? "資金がたまるのを待っています。" : "敷ける計画の線がありません。新しい計画が公表されるのを待っています。");
}

/** Returns null when the first part has been built, "money" when there is not enough of it, or else the reason. */
function PlanAI::BuildFirstOf(plan, key)
{
	local stations = this.ChooseStations();
	if (stations.len() < 2) return "駅を置ける町が沿線に2つありません";

	local pairs = [];
	for (local i = 0; i + 1 < stations.len(); ++i) {
		local a = stations[i], b = stations[i + 1];
		pairs.append({ a = a, b = b, people = min(AITown.GetPopulation(a.town), AITown.GetPopulation(b.town)) });
	}
	pairs.sort(function (a, b) { return b.people - a.people; });

	local poor = false, error = "町の間に線路を敷ける場所がありません";
	foreach (pair in pairs) {
		local a = pair.a, b = pair.b;
		local parts = this.FindTrack(a, b);
		if (parts == null) continue;
		if (this.GetCost(parts, [a, b]) + this.TrainBudget() > AICompany.GetBankBalance(AICompany.COMPANY_SELF)) {
			poor = true;
			continue;
		}
		if (!this.BuildStation(a)) {
			error = AIError.GetLastErrorString();
			continue;
		}
		if (!this.BuildStation(b)) {
			error = AIError.GetLastErrorString();
			RemoveStation(a);
			continue;
		}
		local result = BuildParts(parts);
		local depot = result == null ? this.BuildDepot(parts) : null;
		if (depot == null) {
			error = result == null ? "車庫を置く場所がありません" : result;
			if (result == null) RemoveParts(parts);
			RemoveStation(a);
			RemoveStation(b);
			continue;
		}
		this.railway = { plan = plan, key = key, rail_type = AIRail.GetCurrentRailType(), stations = [a, b], depot = depot, train = null, running = false,
				built = AIDate.GetCurrentDate(), complete = false, served = false, errors = 0, closed = [false, false] };
		Report("built", this.DescribeTrack(parts, a, b));
		AILog.Info("計画「" + AIPlan.GetName(plan) + "」に沿って、" + AITown.GetName(a.town) + "と" + AITown.GetName(b.town) + "の間に線路を敷きました。");
		LaySpareTrack(a, false);
		LaySpareTrack(b, true);
		if (!this.BuyTrain()) AILog.Warning("列車を買えません: " + AIError.GetLastErrorString());
		return null;
	}
	return poor ? "money" : error;
}

/** Build the track on to the next town, at one end or the other, when there is money for it. */
function PlanAI::Extend()
{
	local r = this.railway;
	if (r.train == null || !r.running) return;
	local limit = this.GetSetting("max_stations");
	if (r.stations.len() >= limit || (r.closed[0] && r.closed[1])) {
		r.complete = true;
		r.finished <- AIDate.GetCurrentDate();
		Report("complete", { stations = r.stations.len() });
		this.Tell("計画の線を敷き終わりました。駅は" + r.stations.len() + "か所です。");
		return;
	}
	for (local side = 0; side < 2; ++side) {
		if (r.closed[side]) continue;
		local from = side == 1 ? r.stations.top() : r.stations[0];
		local next = this.NextStation(from, side);
		if (next == null) {
			r.closed[side] = true;
			Report("end", { side = side, at = Where(from.tile) });
			continue;
		}
		local a = side == 1 ? from : next.station, b = side == 1 ? next.station : from;
		if (next.cost + 20000 > AICompany.GetBankBalance(AICompany.COMPANY_SELF)) {
			this.Tell(AITown.GetName(next.station.town) + "まで延ばす資金がたまるのを待っています。");
			continue;
		}
		if (!this.BuildStation(next.station)) continue;
		local error = RemoveSpareTrack(from, side == 1) ? BuildParts(next.parts) : AIError.GetLastErrorString();
		if (error != null) {
			LaySpareTrack(from, side == 1);
			RemoveStation(next.station);
			AILog.Warning("線路を延ばせませんでした: " + error);
			/* Often the town has grown during the search, so try again some times. */
			if (++r.errors >= 8) r.closed[side] = true;
			continue;
		}
		r.errors = 0;
		if (side == 1) r.stations.append(next.station);
		else r.stations.insert(0, next.station);
		LaySpareTrack(next.station, side == 1);
		this.SetOrders();
		Report("extended", this.DescribeTrack(next.parts, a, b));
		this.Tell(AITown.GetName(next.station.town) + "まで線路を延ばしました。");
		return;
	}
}

/** The nearest station after an end of the railway that a track can be built to: { station, parts, cost }, or null. */
function PlanAI::NextStation(from, side)
{
	local towns = this.TownsAlong(this.line);
	if (side == 0) towns.reverse();
	local tried = 0;
	foreach (t in towns) {
		local distance = side == 1 ? t.place - from.place : from.place - t.place;
		if (distance < this.GetSetting("spacing")) continue;
		local served = false;
		foreach (s in this.railway.stations) if (s.town == t.town) served = true;
		if (served) continue;
		local station = this.FindSite(t.town, t.place);
		if (station == null || (side == 1 ? station.place - from.place : from.place - station.place) < 8) continue;
		if (++tried > 3) break;
		local parts = side == 1 ? this.FindTrack(from, station) : this.FindTrack(station, from);
		if (parts == null) continue;
		return { station = station, parts = parts, cost = this.GetCost(parts, [station]) };
	}
	return null;
}
