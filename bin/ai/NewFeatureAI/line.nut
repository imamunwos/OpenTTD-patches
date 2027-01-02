/* Stations, building and removing of a line between two places. */

/** Report something for utils/ai_test/run.py. The fields are "key=value". */
function Report(event, fields = {})
{
	local text = "NFAI|" + event;
	foreach (key, value in fields) text += "|" + key + "=" + value;
	AILog.Info(text);
}

function Used(feature)
{
	Report("used", { feature = feature });
}

/** Carry out an action, and wait a little when a vehicle is in the way. Not for test mode. */
function Insist(action)
{
	for (local i = 0; i < 10; ++i) {
		if (DoneOrThere(action())) return true;
		if (AIError.GetLastError() != AIError.ERR_VEHICLE_IN_THE_WAY) return false;
		AIController.Sleep(15);
	}
	return false;
}

/** Tiles of the ends of a line, all given by the tile in the middle and the direction towards the other end. */
class Terminal {
	/**
	 * Road: a stub to turn round on, the stop, a junction with the depot beside it.
	 * @param place "deck", "under" or "surface".
	 */
	static function Road(tile, dir, place, depth) {
		local t = { rail = false, plain = false, place = place, dir = dir, stop = tile, stub = Step(tile, dir + 2), junction = Step(tile, dir), depot = null, next = Step(tile, dir, 2) };
		if (t.stub == AIMap.TILE_INVALID || t.next == AIMap.TILE_INVALID) return null;
		t.depot = Step(t.junction, dir + 1);
		if (t.depot == AIMap.TILE_INVALID) return null;
		t.tiles <- [t.stub, t.stop, t.junction, t.depot];
		if (!Terminal.SetLevel(t, depth)) return null;
		return t;
	}

	/** Stop of an ordinary line on the ground: on a street that is there, or on free land. The depot stands beside the next tile. */
	static function Street(tile, dir, side) {
		local t = { rail = false, plain = true, place = "surface", dir = dir, stop = tile, stub = Step(tile, dir + 2), junction = Step(tile, dir), depot = null, next = Step(tile, dir, 2) };
		if (t.stub == AIMap.TILE_INVALID || t.next == AIMap.TILE_INVALID) return null;
		t.depot = Step(t.junction, dir + side);
		if (t.depot == AIMap.TILE_INVALID || AIRoad.IsRoadTile(t.depot) || !AITile.IsBuildable(t.depot)) return null;
		t.tiles <- [t.stub, t.stop, t.junction, t.depot];
		foreach (at in [t.stub, t.stop, t.junction]) {
			if (AITile.GetSlope(at) != AITile.SLOPE_FLAT || AITile.IsStationTile(at) || AIRail.IsLevelCrossingTile(at)) return null;
			if (!AIRoad.IsRoadTile(at) && !AITile.IsBuildable(at)) return null;
		}
		t.level <- AITile.GetMinHeight(tile);
		return t;
	}

	/** Rail: two platforms with a depot behind each of them, a signal for each of them, and a junction. */
	static function Rail(tile, dir, place, depth, length, plain = false) {
		local t = { rail = true, plain = plain, place = place, dir = dir, stop = tile, length = length, rows = [[], []], depot = Step(tile, dir + 2), next = Step(tile, dir, length + 3) };
		local side = dir + 1;
		if (t.depot == AIMap.TILE_INVALID || t.next == AIMap.TILE_INVALID) return null;
		t.depot2 <- Step(t.depot, side);
		if (t.depot2 == AIMap.TILE_INVALID) return null;
		t.tiles <- [t.depot, t.depot2];
		for (local row = 0; row < 2; ++row) {
			for (local i = 0; i < length + 3; ++i) {
				local at = Step(tile, dir, i);
				if (row == 1 && at != AIMap.TILE_INVALID) at = Step(at, side);
				if (at == AIMap.TILE_INVALID) return null;
				t.rows[row].append(at);
				t.tiles.append(at);
			}
		}
		if (!Terminal.SetLevel(t, depth)) return null;
		return t;
	}

	/** Single pieces of track of a station on the ground: the tile before, the tile and the tile after. */
	static function Tracks(t) {
		local n = t.length, a = t.rows[0], b = t.rows[1];
		return [[a[n - 1], a[n], a[n + 1]], [a[n], a[n + 1], a[n + 2]], [a[n + 1], a[n + 2], t.next],
				[b[n - 1], b[n], b[n + 1]], [b[n], b[n + 1], b[n + 2]], [b[n + 1], b[n + 2], a[n + 2]], [b[n + 2], a[n + 2], t.next]];
	}

	/** What has to be removed again of a station on the ground. Roads stay: others may use them by then. */
	static function GroundOf(t) {
		if (!t.rail) return [["stop", t.stop], ["depot", t.depot]];
		local result = [["platforms", t.rows[0][0], t.rows[1][t.length - 1]], ["depot", t.depot], ["depot", t.depot2]];
		foreach (track in Terminal.Tracks(t)) result.append(["rail", track[0], track[1], track[2]]);
		return result;
	}

	/** Build a station of an ordinary line on the ground, like Build. */
	static function BuildPlain(t, cargo) {
		local act = Terminal.testing[0] ? function (action) { return DoneOrThere(action()); } : Insist;
		if (!t.rail) {
			local kind = AIRoad.GetRoadVehicleTypeForCargo(cargo);
			if (!act(function () : (t, kind) { return AIRoad.BuildRoad(t.stub, t.junction); })) return "street";
			if (!act(function () : (t, kind) { return AIRoad.BuildDriveThroughRoadStation(t.stop, t.junction, kind, AIStation.STATION_NEW); })) return "stop";
			if (!act(function () : (t, kind) { return AILayer.BuildRoad(t.stop, t.junction, t.next, t.level); })) return "junction";
			if (!act(function () : (t, kind) { return AIRoad.BuildRoadDepot(t.depot, t.junction); })) return "depot";
			if (!Terminal.testing[0] && !act(function () : (t, kind) { return AIRoad.BuildRoad(t.depot, t.junction); })) return "depot road";
			return null;
		}

		local n = t.length, a = t.rows[0], b = t.rows[1];
		local corner = min(a[0], min(b[0], min(a[n - 1], b[n - 1])));
		if (!AIRail.BuildRailStation(corner, (t.dir & 1) == 0 ? AIRail.RAILTRACK_NE_SW : AIRail.RAILTRACK_NW_SE, 2, n, AIStation.STATION_NEW)) return "platforms";
		if (!AIRail.BuildRailDepot(t.depot, a[0]) || !AIRail.BuildRailDepot(t.depot2, b[0])) return "depot";
		foreach (track in Terminal.Tracks(t)) if (!AIRail.BuildRail(track[0], track[1], track[2])) return "track";
		if (Terminal.testing[0]) return null;
		/* The tile in front of a signal is the one that the trains come from. */
		foreach (row in t.rows) if (!AIRail.BuildSignal(row[n], row[n - 1], AIRail.SIGNALTYPE_PBS)) return "signal";
		return null;
	}

	static function SetLevel(t, depth) {
		local top = 0;
		local ground = 1000;
		foreach (tile in t.tiles) {
			top = max(top, AITile.GetMaxHeight(tile));
			ground = min(ground, AITile.GetMinHeight(tile));
		}
		switch (t.place) {
			case "deck": t.level <- top + depth; break;
			case "under": t.level <- ground - depth; break;
			default:
				if (t.plain) {
					/* Platforms and depots can stand on a slope, curves of the track not. */
					foreach (tile in t.tiles) if (!AITile.IsBuildable(tile) || AIRoad.IsRoadTile(tile) || AITile.GetMaxHeight(tile) != top || AITile.IsSteepSlope(AITile.GetSlope(tile))) return false;
					foreach (row in t.rows) for (local i = t.length; i < row.len(); ++i) if (AITile.GetSlope(row[i]) != AITile.SLOPE_FLAT) return false;
					t.level <- top;
					return true;
				}
				if (top != ground) return false;
				foreach (tile in t.tiles) if (!AITile.IsBuildable(tile)) return false;
				t.level <- ground;
		}
		return t.level > -12;
	}

	/** Build the terminal, or test it in test mode. Returns null, or the name of the step that failed. */
	static function Build(t, cargo) {
		if (t.plain) return Terminal.BuildPlain(t, cargo);
		local z = t.level;
		if (!t.rail) {
			local kind = AIRoad.GetRoadVehicleTypeForCargo(cargo);
			local beyond = Step(t.stub, t.dir + 2);
			if (beyond == AIMap.TILE_INVALID) return "stub";
			if (t.place == "surface") {
				if (!AIRoad.BuildDriveThroughRoadStation(t.stop, t.junction, kind, AIStation.STATION_NEW)) return "stop";
			} else if (!AILayer.BuildRoadStation(t.stop, t.junction, z, kind, true, AIStation.STATION_NEW)) {
				return "stop";
			}
			if (!AILayer.BuildRoad(t.stop, t.stub, beyond, z)) return "stub";
			if (!AILayer.BuildRoad(t.stop, t.junction, t.next, z)) return "junction";
			if (t.place == "surface" ? !AIRoad.BuildRoadDepot(t.depot, t.junction) : !AILayer.BuildRoadDepot(t.depot, t.junction, z)) return "depot";
			if (!Terminal.testing[0] && !AILayer.BuildRoad(t.stop, t.junction, t.depot, z)) return "depot road";
			return null;
		}

		local n = t.length;
		local corner = min(t.rows[0][0], min(t.rows[1][0], min(t.rows[0][n - 1], t.rows[1][n - 1])));
		local direction = (t.dir & 1) == 0 ? AIRail.RAILTRACK_NE_SW : AIRail.RAILTRACK_NW_SE;
		if (!AILayer.BuildRailStation(corner, direction, 2, n, z, AIStation.STATION_NEW)) return "platforms";
		if (!AILayer.BuildRailDepot(t.depot, t.stop, z)) return "depot";
		local a = t.rows[0];
		local b = t.rows[1];
		if (!AILayer.BuildRailDepot(t.depot2, b[0], z)) return "depot";
		if (!AILayer.BuildRail(a[n - 1], a[n], t.next, z)) return "main track";
		if (!AILayer.BuildRail(b[n - 1], b[n], b[n + 2], z)) return "side track";
		if (!AILayer.BuildRail(b[n + 1], b[n + 2], a[n + 2], z)) return "junction";
		if (Terminal.testing[0]) return null;
		if (!AILayer.BuildRail(b[n + 2], a[n + 2], t.next, z)) return "junction";
		if (!AILayer.BuildSignal(a[n], a[n + 1], z, false) || !AILayer.BuildSignal(b[n], b[n + 1], z, false)) return "signal";
		return null;
	}

	/** Some steps need the one before them, so they cannot be tested. */
	static testing = [false];

	static function Test(t, cargo) {
		foreach (tile in t.tiles) if (AILayer.HasRoad(tile, t.level) || AILayer.HasRail(tile, t.level)) return false;
		local mode = AITestMode();
		Terminal.testing[0] = true;
		local failed = Terminal.Build(t, cargo);
		Terminal.testing[0] = false;
		return failed == null;
	}

	static function StationOf(t) {
		return t.place == "surface" ? AIStation.GetStationID(t.stop) : AILayer.GetStationID(t.stop, t.level);
	}
}

class Line {
	/** Remove everything of a line. Returns the number of tiles that could not be cleared. */
	static function Demolish(line) {
		local left = 0;
		foreach (t in line.dug) {
			AILayer.Demolish(t, t, AITile.GetMinHeight(t) - 1);
			if (AILayer.IsDugTile(t)) AITile.DemolishTile(t);
			if (AILayer.IsDugTile(t)) {
				++left;
				Report("remove_failed", { what = "dug", at = Where(t), error = AIError.GetLastErrorString() });
			}
		}
		foreach (b in line.bridges) {
			AITile.DemolishTile(b);
			if (AIBridge.IsBridgeTile(b)) {
				++left;
				Report("remove_failed", { what = "bridge", at = Where(b), error = AIError.GetLastErrorString() });
			}
		}
		if ("ground" in line) foreach (g in line.ground) left += Line.DemolishGround(g);
		foreach (p in line.tiles) {
			local tile = p[0], level = p[1], surface = p[2];
			for (local attempt = 0; attempt < 10; ++attempt) {
				if (surface) AITile.DemolishTile(tile);
				else AILayer.Demolish(tile, tile, level);
				/* Another company can have been quicker, if the line was not completed. */
				if (!Line.IsLeft(p) || AIError.GetLastError() == AIError.ERR_OWNED_BY_ANOTHER_COMPANY) break;
				/* A vehicle of another line can be in the way. */
				AIController.Sleep(20);
			}
			if (Line.IsLeft(p) && AIError.GetLastError() != AIError.ERR_OWNED_BY_ANOTHER_COMPANY) {
				++left;
				Report("remove_failed", { what = surface ? "surface" : "layer", at = Where(tile), level = level, error = AIError.GetLastErrorString() });
			}
		}
		return left;
	}

	/** Remove a part of an ordinary line on the ground. Returns the number of parts that are left, 0 or 1. */
	static function DemolishGround(g) {
		for (local attempt = 0; attempt < 20; ++attempt) {
			if (!Line.IsGroundLeft(g)) return 0;
			switch (g[0]) {
				case "stop": AIRoad.RemoveRoadStation(g[1]); break;
				case "depot": AITile.DemolishTile(g[1]); break;
				case "platforms": AIRail.RemoveRailStationTileRectangle(g[1], g[2], false); break;
				case "rail": AIRail.RemoveRail(g[1], g[2], g[3]); break;
			}
			/* Another company can have been quicker, if the line was not completed. */
			if (!Line.IsGroundLeft(g) || AIError.GetLastError() == AIError.ERR_OWNED_BY_ANOTHER_COMPANY) return 0;
			AIController.Sleep(20);
		}
		Report("remove_failed", { what = g[0], at = Where(g[g[0] == "rail" ? 2 : 1]), error = AIError.GetLastErrorString() });
		return 1;
	}

	static function IsGroundLeft(g) {
		switch (g[0]) {
			case "stop": return AIRoad.IsDriveThroughRoadStationTile(g[1]) && AIStation.IsValidStation(AIStation.GetStationID(g[1]));
			case "depot": return (AIRoad.IsRoadDepotTile(g[1]) || AIRail.IsRailDepotTile(g[1])) && AICompany.IsMine(AITile.GetOwner(g[1]));
			case "platforms": return AIRail.IsRailStationTile(g[1]) && AIStation.IsValidStation(AIStation.GetStationID(g[1]));
			case "rail": return AIRail.AreTilesConnected(g[1], g[2], g[3]);
		}
		return false;
	}

	static function IsLeft(p) {
		if (p[2]) return AICompany.IsMine(AITile.GetOwner(p[0]));
		return AILayer.HasRoad(p[0], p[1]) || AILayer.HasRail(p[0], p[1]);
	}

	/** The tile, level and whether it is on the surface, for each tile that a piece covers. */
	static function TilesOf(p) {
		local result = [];
		for (local i = 0; i < p.length; ++i) {
			local tile = Step(p.tile, p.exit, i);
			local ground = AITile.GetMinHeight(tile);
			local flat = AITile.GetSlope(tile) == AITile.SLOPE_FLAT;
			local surface = p.surface || p.type == Piece.PORTAL;
			local level = p.level;
			if (p.type == Piece.UP) {
				/* A slope with one end on the ground takes the surface tile. */
				if (ground == p.level || (flat && ground == p.level + 1)) surface = true;
			} else if (p.type == Piece.DOWN) {
				level = p.level - 1;
				if (ground == p.level - 1 || (flat && ground == p.level)) surface = true;
			}
			result.append([tile, level, surface]);
		}
		return result;
	}

	/** Which features a piece shows. */
	static function CountFeatures(rail, p, features) {
		local name = rail ? "_rail" : "_road";
		local top = AITile.GetMaxHeight(p.tile);
		local ground = AITile.GetMinHeight(p.tile);
		local tiles = Line.TilesOf(p);
		local surface = tiles[0][2];
		local key = null;
		switch (p.type) {
			case Piece.FLAT:
				if (p.surface) return;
				key = (p.level > top ? "deck" : "under") + name;
				if (p.dir != p.exit) features[key + "_curve"] <- true;
				break;
			case Piece.PORTAL: key = "portal" + name; break;
			default: {
				local upper = p.type == Piece.UP ? p.level + 1 : p.level;
				if (!surface) key = (upper > top ? "deck_slope" : "under_slope") + name;
				else key = (upper > ground ? "ground_to_deck" : "flat_entrance") + name;
			}
		}
		features[key] <- true;
	}
}

function Where(tile)
{
	return AIMap.GetTileX(tile) + "," + AIMap.GetTileY(tile);
}

/** The whole line in one text: letter of the piece, tile, level at which it is entered, direction of travel, and of leaving. */
function RouteText(a, b, pieces)
{
	local text = Where(a.stop) + "," + a.level + a.place;
	foreach (p in pieces) text += " " + ["F", "U", "D", "P"][p.type] + (p.surface ? "s" : "") + Where(p.tile) + "," + p.level + "," + p.dir + p.exit;
	return text + " " + Where(b.stop) + "," + b.level + b.place;
}
