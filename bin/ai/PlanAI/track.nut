/* Finding and building a single track that stays near the line of a plan. */

/* Directions as in the game: 0 north-east, 1 south-east, 2 south-west, 3 north-west. */
DX <- [-1, 0, 1, 0];
DY <- [0, 1, 0, -1];

function Step(tile, dir, count = 1)
{
	local x = AIMap.GetTileX(tile) + DX[dir & 3] * count;
	local y = AIMap.GetTileY(tile) + DY[dir & 3] * count;
	/* Stay clear of the edge of the map. */
	if (x < 3 || y < 3 || x >= AIMap.GetMapSizeX() - 3 || y >= AIMap.GetMapSizeY() - 3) return AIMap.TILE_INVALID;
	return AIMap.GetTileIndex(x, y);
}

function Where(tile)
{
	return AIMap.GetTileX(tile) + "," + AIMap.GetTileY(tile);
}

/** All tiles of a line that goes straight from point to point, so that tiles next to each other share an edge. */
function FillLine(points)
{
	local result = [points[0]];
	foreach (to in points) {
		local x = AIMap.GetTileX(result.top()), y = AIMap.GetTileY(result.top());
		local ex = AIMap.GetTileX(to), ey = AIMap.GetTileY(to);
		local w = abs(ex - x), h = abs(ey - y);
		local sx = ex > x ? 1 : -1, sy = ey > y ? 1 : -1;
		for (local i = 0, j = 0; i < w || j < h;) {
			if ((1 + 2 * i) * h < (1 + 2 * j) * w) {
				x += sx;
				++i;
			} else {
				y += sy;
				++j;
			}
			result.append(AIMap.GetTileIndex(x, y));
		}
	}
	return result;
}

/** The land near the line of a plan: for each tile the distance to the line, and the nearest place on the line. */
class Corridor {
	line = null;      // The tiles of the line.
	distance = null;
	place = null;

	constructor(line, from, to, width) {
		this.line = line;
		this.distance = {};
		this.place = {};
		local ring = [];
		for (local i = max(0, from); i <= min(line.len() - 1, to); ++i) {
			if (line[i] in this.distance) continue;
			this.distance[line[i]] <- 0;
			this.place[line[i]] <- i;
			ring.append(line[i]);
		}
		for (local d = 1; d <= width; ++d) {
			local next = [];
			foreach (tile in ring) {
				for (local dir = 0; dir < 4; ++dir) {
					local t = Step(tile, dir);
					if (t == AIMap.TILE_INVALID || t in this.distance) continue;
					this.distance[t] <- d;
					this.place[t] <- this.place[tile];
					next.append(t);
				}
			}
			ring = next;
		}
	}
}

enum Part { TRACK, BRIDGE, TUNNEL }

/** The cheapest kind of bridge of a length that does not slow the train down much, or null. Asked very often, so the answer is kept for a year. */
BRIDGE_TYPES <- { year = 0 };
function BridgeTypeFor(length)
{
	local year = AIDate.GetYear(AIDate.GetCurrentDate());
	if (BRIDGE_TYPES.year != year) {
		BRIDGE_TYPES.clear();
		BRIDGE_TYPES.year <- year;
	}
	if (length in BRIDGE_TYPES) return BRIDGE_TYPES[length];
	local types = AIBridgeList_Length(length);
	types.Valuate(AIBridge.GetMaxSpeed);
	types.Sort(AIList.SORT_BY_VALUE, AIList.SORT_ASCENDING);
	local type = null;
	foreach (t, speed in types) {
		type = t;
		if (speed >= 100) break;
	}
	BRIDGE_TYPES[length] <- type;
	return type;
}

/** Build one part of a track, or test it in test mode. */
function BuildPart(p)
{
	switch (p.type) {
		case Part.TRACK:
			return AIRail.BuildRail(Step(p.tile, p.dir + 2), p.tile, Step(p.tile, p.exit));
		case Part.BRIDGE: {
			local type = BridgeTypeFor(AIMap.DistanceManhattan(p.tile, p.end) + 1);
			return type != null && AIBridge.BuildBridge(AIVehicle.VT_RAIL, type, p.tile, p.end);
		}
		case Part.TUNNEL:
			return AITunnel.BuildTunnel(AIVehicle.VT_RAIL, p.tile);
	}
	return false;
}

/**
 * Finds a track between two platforms. A node is the tile to build next, the direction in which it is entered, and the
 * curve before it. Two equal curves in a row would be a turn of 90 degrees.
 */
class TrackFinder {
	static LIMIT = 40000;

	corridor = null;
	blocked = null;
	spare = null;     // Straight tracks that are replaced by the new track.
	tested = null;    // Tracks that have been tested already: whether they can be built.
	steps = 0;

	constructor(corridor, blocked, spare) {
		this.corridor = corridor;
		this.blocked = blocked;
		this.spare = spare;
		this.tested = {};
	}

	function CanBuild(p) {
		if (p.tile in this.spare) return p.dir == p.exit || AITile.GetSlope(p.tile) == AITile.SLOPE_FLAT;
		/* A track is the same in both directions. */
		local a = (p.dir + 2) & 3, b = p.exit;
		local key = p.tile * 16 + min(a, b) * 4 + max(a, b);
		if (!(key in this.tested)) this.tested[key] <- !AIRail.IsRailTile(p.tile) && !AIBridge.IsBridgeTile(p.tile) && BuildPart(p);
		return this.tested[key];
	}

	function Cost(p) {
		local d = this.corridor.distance[p.tile];
		local cost = (p.dir == p.exit ? 100 : 80) + d * d * 8;
		if (AITile.GetSlope(p.tile) != AITile.SLOPE_FLAT) cost += 60;
		if (AITile.HasTransportType(p.tile, AITile.TRANSPORT_ROAD)) cost += 150;
		return cost;
	}

	function Spans(n) {
		/* Bridges come after the tracks in the same table. */
		local key = -1 - (n.tile * 4 + n.dir);
		if (!(key in this.tested)) this.tested[key] <- this.FindSpans(n);
		return this.tested[key];
	}

	/** Bridges and tunnels are only tried where there is something to cross, or the land rises or falls. */
	function FindSpans(n) {
		local result = [];
		if (AIRail.IsRailTile(n.tile)) return result;
		local slope = AITile.GetSlope(n.tile);
		local ahead = Step(n.tile, n.dir);
		if (ahead == AIMap.TILE_INVALID) return result;

		if (slope != AITile.SLOPE_FLAT && AITile.GetMaxHeight(ahead) >= AITile.GetMaxHeight(n.tile)) {
			local end = AITunnel.GetOtherTunnelEnd(n.tile);
			if (AIMap.IsValidTile(end) && end != n.tile && end in this.corridor.distance) {
				local length = AIMap.DistanceManhattan(n.tile, end);
				local p = { type = Part.TUNNEL, tile = n.tile, end = end, dir = n.dir, exit = n.dir };
				if (length >= 2 && length <= 25 && Step(n.tile, n.dir, length) == end && BuildPart(p)) result.append(p);
			}
		}

		local level = AITile.GetMaxHeight(n.tile);
		if (AITile.IsBuildable(ahead) && AITile.GetMinHeight(ahead) >= level) return result;
		for (local length = 2; length <= 20; ++length) {
			local end = Step(n.tile, n.dir, length);
			if (end == AIMap.TILE_INVALID || !(end in this.corridor.distance)) break;
			if (AITile.GetMaxHeight(end) > level + 1) break;
			if (!AITile.IsBuildable(end) || AITile.GetMaxHeight(end) + 1 < level) continue;
			/* Both ends need the same height, apart from the foundation of one of them. */
			local p = { type = Part.BRIDGE, tile = n.tile, end = end, dir = n.dir, exit = n.dir };
			if (!BuildPart(p)) continue;
			result.append(p);
			break;
		}
		return result;
	}

	/** Find the parts from the start node up to, but excluding, the goal tile, which is entered in the direction of the goal. Null when there is no way. */
	function Find(start_tile, start_dir, goal_tile, goal_dir) {
		local corridor = this.corridor;
		local goal_place = corridor.place[goal_tile];
		local sign = goal_place >= corridor.place[start_tile] ? 1 : -1;
		local open = AIPriorityQueue();
		local closed = {};
		open.Insert({ tile = start_tile, dir = start_dir, turn = 0, cost = 0, prev = null, part = null }, 0);
		local test = AITestMode();
		this.steps = 0;
		while (open.Count() > 0 && this.steps < LIMIT) {
			local n = open.Pop();
			local key = (n.tile * 4 + n.dir) * 3 + n.turn + 1;
			if (key in closed) continue;
			closed[key] <- true;
			if (n.tile == goal_tile) {
				if (n.dir != goal_dir) continue;
				local parts = [];
				for (; n.prev != null; n = n.prev) parts.append(n.part);
				parts.reverse();
				return parts;
			}
			if (n.tile in this.blocked || this.CrossesItself(n)) continue;
			++this.steps;

			local options = [];
			foreach (turn in [0, -1, 1]) {
				if (turn != 0 && turn == n.turn) continue;
				local p = { type = Part.TRACK, tile = n.tile, end = n.tile, dir = n.dir, exit = (n.dir + turn + 4) & 3 };
				if (this.CanBuild(p)) options.append([p, turn, this.Cost(p)]);
			}
			foreach (p in this.Spans(n)) {
				local length = AIMap.DistanceManhattan(p.tile, p.end) + 1;
				options.append([p, 0, 250 + length * (p.type == Part.TUNNEL ? 170 : 150)]);
			}
			foreach (o in options) {
				local p = o[0];
				local next = Step(p.end, p.exit);
				if (next == AIMap.TILE_INVALID || !(next in corridor.distance)) continue;
				local m = { tile = next, dir = p.exit, turn = o[1], cost = n.cost + o[2], prev = n, part = p };
				if (((next * 4 + m.dir) * 3 + m.turn + 1) in closed) continue;
				/* Along the line, and for the last part straight to the goal. */
				local left = max((goal_place - corridor.place[next]) * sign * 75, AIMap.DistanceManhattan(next, goal_tile) * 75);
				open.Insert(m, m.cost + left);
			}
		}
		return null;
	}

	/** The track is tested before it is built, so it must not come back to a tile that it takes already. */
	function CrossesItself(n) {
		if (n.prev == null) return false;
		local tile = n.tile;
		/* The far end of a bridge or tunnel. Another track can go under the middle of a bridge. */
		local end = n.part.end;
		if (n.part.tile == tile) return true;
		n = n.prev;
		for (local i = 0; i < 80 && n.prev != null; ++i, n = n.prev) {
			local p = n.part;
			if (p.tile == tile || p.end == tile || p.tile == end || p.end == end) return true;
		}
		return false;
	}
}

/** Build all parts. Returns null, or the text of the error; then nothing is left of the track. */
function BuildParts(parts)
{
	foreach (i, p in parts) {
		local ok = false;
		for (local attempt = 0; attempt < 30 && !ok; ++attempt) {
			ok = BuildPart(p) || AIError.GetLastError() == AIError.ERR_ALREADY_BUILT;
			if (ok) break;
			/* A road vehicle can be in the way on a crossing. */
			if (AIError.GetLastError() != AIError.ERR_VEHICLE_IN_THE_WAY) break;
			AIController.Sleep(20);
		}
		if (ok) continue;
		local error = AIError.GetLastErrorString() + " (" + Where(p.tile) + ")";
		RemoveParts(parts.slice(0, i));
		return error;
	}
	return null;
}

function RemoveParts(parts)
{
	foreach (p in parts) {
		for (local attempt = 0; attempt < 10; ++attempt) {
			local ok;
			if (p.type == Part.TRACK) ok = AIRail.RemoveRail(Step(p.tile, p.dir + 2), p.tile, Step(p.tile, p.exit));
			else if (p.type == Part.BRIDGE) ok = AIBridge.RemoveBridge(p.tile);
			else ok = AITunnel.RemoveTunnel(p.tile);
			if (ok || AIError.GetLastError() != AIError.ERR_VEHICLE_IN_THE_WAY) break;
			AIController.Sleep(20);
		}
	}
}
