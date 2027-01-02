/* Pieces of a route, and a path finder that goes over, under and along the ground. */

enum Piece {
	FLAT,   ///< Level road or rail, straight or a curve.
	UP,     ///< Slope that rises in the direction of travel.
	DOWN,   ///< Slope that falls in the direction of travel.
	PORTAL, ///< Entrance to the underground in a natural slope.
}

/* Directions as in the game: 0 north-east, 1 south-east, 2 south-west, 3 north-west. */
function Step(tile, dir, count = 1)
{
	local x = AIMap.GetTileX(tile);
	local y = AIMap.GetTileY(tile);
	switch (dir & 3) {
		case 0: x -= count; break;
		case 1: y += count; break;
		case 2: x += count; break;
		case 3: y -= count; break;
	}
	/* Stay clear of the edge of the map. */
	if (x < 3 || y < 3 || x >= AIMap.GetMapSizeX() - 3 || y >= AIMap.GetMapSizeY() - 3) return AIMap.TILE_INVALID;
	return AIMap.GetTileIndex(x, y);
}

/** Direction in which a tile rises evenly, -1 on flat land and -2 on other slopes. */
function UphillOf(tile)
{
	switch (AITile.GetSlope(tile)) {
		case AITile.SLOPE_FLAT: return -1;
		case AITile.SLOPE_NE: return 0;
		case AITile.SLOPE_SE: return 1;
		case AITile.SLOPE_SW: return 2;
		case AITile.SLOPE_NW: return 3;
	}
	return -2;
}

/** Was a command successful, or was there nothing left to do? Ordinary roads are often there already. */
function DoneOrThere(ok)
{
	return ok || AIError.GetLastError() == AIError.ERR_ALREADY_BUILT;
}

/** Build a piece of an ordinary line on the ground. On flat land this leaves the tiles around it alone, which can hold a ramp. */
function BuildPlainPiece(rail, p)
{
	local from = Step(p.tile, p.dir + 2);
	local to = Step(p.tile, p.exit);
	if (from == AIMap.TILE_INVALID || to == AIMap.TILE_INVALID) return false;
	if (rail) return AIRail.BuildRail(from, p.tile, to);
	if (AITile.GetSlope(p.tile) == AITile.SLOPE_FLAT) return DoneOrThere(AILayer.BuildRoad(from, p.tile, to, AITile.GetMinHeight(p.tile)));
	return DoneOrThere(AIRoad.BuildRoad(from, p.tile)) && DoneOrThere(AIRoad.BuildRoad(p.tile, to));
}

/** Build one piece, or test it in test mode. A flat piece can cover several tiles in a row. */
function BuildPiece(rail, p)
{
	if (p.plain) return BuildPlainPiece(rail, p);
	local from = Step(p.tile, p.dir + 2);
	switch (p.type) {
		case Piece.FLAT: {
			local to = Step(p.tile, p.exit, p.length);
			if (from == AIMap.TILE_INVALID || to == AIMap.TILE_INVALID) return false;
			return rail ? AILayer.BuildRail(from, p.tile, to, p.level) : AILayer.BuildRoad(from, p.tile, to, p.level);
		}
		case Piece.UP: {
			local to = Step(p.tile, p.dir);
			if (to == AIMap.TILE_INVALID) return false;
			return rail ? AILayer.BuildRailSlope(p.tile, to, p.level + 1) : AILayer.BuildRoadSlope(p.tile, to, p.level + 1);
		}
		case Piece.DOWN:
			if (from == AIMap.TILE_INVALID) return false;
			return rail ? AILayer.BuildRailSlope(p.tile, from, p.level) : AILayer.BuildRoadSlope(p.tile, from, p.level);
		case Piece.PORTAL:
			return AILayer.BuildPortal(rail ? AIVehicle.VT_RAIL : AIVehicle.VT_ROAD, p.tile);
	}
	return false;
}

/** Is there already a line where a piece would go? Lines are removed one by one, so they do not share anything. */
function IsTaken(p)
{
	foreach (level in p.type == Piece.UP ? [p.level, p.level + 1] : p.type == Piece.DOWN ? [p.level - 1, p.level] : [p.level]) {
		if (AILayer.HasRoad(p.tile, level) || AILayer.HasRail(p.tile, level)) return true;
	}
	return false;
}

/**
 * A route is a list of pieces. A node is the tile to build next, the direction of travel and the level at which it is entered,
 * and whether it is entered from the surface.
 */
class RouteFinder {
	rail = false;
	style = 0;       // > 0 prefers the open air, < 0 the underground.
	low = 0;
	high = 0;
	blocked = null;  // Tiles taken by the stations of the line.
	plain = null;    // For an ordinary line: whether it may leave the ground ("layers"), and the tiles to keep off ("avoid"). Otherwise null.

	constructor(rail, style, low, high, blocked, plain = null) {
		this.rail = rail;
		this.style = style;
		this.low = low;
		this.high = high;
		this.blocked = blocked;
		this.plain = plain;
	}

	function Key(n) {
		return (((n.tile * 64 + n.level + 16) * 4 + n.dir) * 2 + (n.surface ? 1 : 0)) * 3 + n.turn + 1;
	}

	function Options(n) {
		local t = n.tile, d = n.dir, z = n.level;
		local result = [];
		local up = UphillOf(t);
		local ground = AITile.GetMinHeight(t);
		local top = AITile.GetMaxHeight(t);
		local add = function (type, exit, level, surface, turn, cost) : (result, t, d, z) {
			result.append({ piece = { type = type, tile = t, dir = d, exit = exit, level = z, length = 1, surface = false, plain = false }, level = level, surface = surface, turn = turn, cost = cost });
		};

		if (n.surface && this.plain != null) {
			this.PlainOptions(n, add, result);
			return result;
		}
		if (n.surface) {
			if (ground != z || !AITile.IsBuildable(t)) return result;
			if (up == -1) {
				add(Piece.FLAT, d, z, true, 0, 12);
				result.top().piece.surface = true;
				add(Piece.UP, d, z + 1, false, 0, 14);
				add(Piece.DOWN, d, z - 1, false, 0, 14);
			} else if (up == d) {
				add(Piece.UP, d, z + 1, false, 0, 14);
				add(Piece.PORTAL, d, z, false, 0, 11);
			}
			return result;
		}

		local over = z > top;
		if (over || z < ground) {
			local extra = (over ? this.style < 0 : this.style > 0) ? 25 : 0;
			/* An ordinary line returns to the ground as soon as it can. */
			if (this.plain != null) extra += 15;
			add(Piece.FLAT, d, z, false, 0, 10 + extra);
			/* The junction of a railway terminal has curves itself, so the track next to it is straight. */
			foreach (turn in this.rail && n.prev == null ? [] : [-1, 1]) {
				/* Two equal curves in a row would be a turn of 90 degrees for a train. */
				if (this.rail && turn == n.turn) continue;
				add(Piece.FLAT, (d + turn + 4) & 3, z, false, turn, 16 + extra);
			}
			if (over || z + 1 < ground) add(Piece.UP, d, z + 1, false, 0, 22 + extra);
			else if (up == -1) add(Piece.UP, d, z + 1, true, 0, 24 + extra);
			if (!over || z - 1 > top) add(Piece.DOWN, d, z - 1, false, 0, 22 + extra);
			else if (ground == z - 1 && (up == -1 || up == ((d + 2) & 3))) add(Piece.DOWN, d, z - 1, true, 0, 24 + extra);
		} else if (ground == z && up == ((d + 2) & 3)) {
			add(Piece.PORTAL, d, z, true, 0, 18);
		}
		return result;
	}

	/** Is there a stop so close that the vehicles waiting for it could stand on a level crossing at this tile? */
	function IsNearStop(tile) {
		for (local dx = -6; dx <= 6; ++dx) {
			for (local dy = abs(dx) - 6; dy <= 6 - abs(dx); ++dy) {
				local t = AIMap.GetTileIndex(AIMap.GetTileX(tile) + dx, AIMap.GetTileY(tile) + dy);
				if (!AIMap.IsValidTile(t)) continue;
				if (!this.rail && t in this.blocked || AIRoad.IsDriveThroughRoadStationTile(t)) return true;
			}
		}
		return false;
	}

	/** Ways on from a tile on the ground for an ordinary line: along roads that are there, over slopes, and off the ground where that is worth it. */
	function PlainOptions(n, add, result) {
		local t = n.tile, d = n.dir;
		if (t in this.plain.avoid || AIBridge.IsBridgeTile(t) || AITunnel.IsTunnelTile(t) || AITile.IsStationTile(t) && !AIRoad.IsDriveThroughRoadStationTile(t)) return;
		local up = UphillOf(t);
		local ground = AITile.GetMinHeight(t);
		/* A ramp ends here, so the height has to fit. */
		if (n.prev != null && !n.prev.surface && (up != -1 || ground != n.level)) return;

		local road = AIRoad.IsRoadTile(t);
		local track = AIRail.IsRailTile(t);
		if (!road && !track && !AITile.IsBuildable(t)) return;
		local free = !road && !track;
		if ((this.rail ? road : track) && this.IsNearStop(t)) return;
		local cost = free ? 10 : 14;
		if (road && !this.rail) {
			/* A road of another company can be taken away. */
			cost = AICompany.ResolveCompanyID(AITile.GetOwner(t)) == AICompany.COMPANY_INVALID || AICompany.IsMine(AITile.GetOwner(t)) ? 7 : 20;
		} else if (up != -1) {
			cost += 4;
		}
		local first = result.len();
		add(Piece.FLAT, d, ground, true, 0, cost);
		/* Curves of a railway need a free tile, and both kinds are only built on flat land. */
		if (road && !this.rail || free && up == -1) {
			foreach (turn in this.rail && n.prev == null ? [] : [-1, 1]) {
				if (this.rail && turn == n.turn) continue;
				add(Piece.FLAT, (d + turn + 4) & 3, ground, true, turn, cost + 4);
			}
		}
		for (local i = first; i < result.len(); ++i) {
			result[i].piece.surface = true;
			result[i].piece.plain = true;
			result[i].piece.level = ground;
		}

		/* The road before a ramp is built on its own tile alone, so it has to be on flat land. */
		if (!this.plain.layers || !free || n.prev != null && n.prev.surface && UphillOf(n.prev.tile) != -1) return;
		local leave = result.len();
		if (up == -1) {
			add(Piece.UP, d, ground + 1, false, 0, this.style < 0 ? 75 : 50);
			add(Piece.DOWN, d, ground - 1, false, 0, this.style > 0 ? 75 : 50);
		} else if (up == d) {
			add(Piece.UP, d, ground + 1, false, 0, this.style < 0 ? 75 : 50);
			add(Piece.PORTAL, d, ground, false, 0, this.style > 0 ? 65 : 40);
		}
		for (local i = leave; i < result.len(); ++i) result[i].piece.level = ground;
	}

	function Estimate(n, goal) {
		if (this.plain != null) return AIMap.DistanceManhattan(n.tile, goal.tile) * 10;
		return AIMap.DistanceManhattan(n.tile, goal.tile) * 13 + abs(n.level - goal.level) * 14;
	}

	/** Find the pieces from the start node up to, but excluding, the goal node. Null when there is no way. */
	function Find(start, goal, limit) {
		local open = AIPriorityQueue();
		local closed = {};
		start.turn <- 0;
		start.cost <- 0;
		start.prev <- null;
		start.piece <- null;
		open.Insert(start, this.Estimate(start, goal));
		local test = AITestMode();
		local steps = 0;
		while (open.Count() > 0 && steps < limit) {
			local n = open.Pop();
			local key = this.Key(n);
			if (key in closed) continue;
			closed[key] <- true;
			if (n.tile == goal.tile && n.dir == goal.dir && (n.level == goal.level || this.plain != null && n.surface) && n.surface == goal.surface && (!this.rail || n.turn == 0)) {
				local pieces = [];
				while (n.prev != null) {
					pieces.append(n.piece);
					n = n.prev;
				}
				pieces.reverse();
				return pieces;
			}
			if (n.tile in this.blocked) continue;
			++steps;
			foreach (o in this.Options(n)) {
				if (!o.piece.plain && (o.level < this.low || o.level > this.high)) continue;
				/* Two changes between the surface and another level in a row leave mouths next to each
				 * other with no track in between, and a train finds no way through them. */
				if (this.rail && n.prev != null && n.prev.surface != n.surface && n.surface != o.surface) continue;
				local next = Step(n.tile, o.piece.exit);
				if (next == AIMap.TILE_INVALID) continue;
				/* On the ground, an ordinary line follows the land. */
				local m = { tile = next, dir = o.piece.exit, level = o.piece.plain ? AITile.GetMinHeight(next) : o.level, surface = o.surface, turn = o.turn, cost = n.cost + o.cost, prev = n, piece = o.piece };
				if (this.Key(m) in closed || this.CrossesItself(n, next) || IsTaken(o.piece) || !BuildPiece(this.rail, o.piece)) continue;
				open.Insert(m, m.cost + this.Estimate(m, goal));
			}
		}
		return null;
	}

	/** A route is tested before it is built, so it must not come back to one of its last tiles. */
	function CrossesItself(n, tile) {
		for (local i = 0; i < 12 && n != null; ++i, n = n.prev) {
			if (n.tile == tile) return true;
		}
		return false;
	}
}

/** Join straight level pieces, so that they are built with one command. */
function JoinPieces(pieces)
{
	local result = [];
	foreach (p in pieces) {
		if (result.len() > 0) {
			local q = result.top();
			if (p.type == Piece.FLAT && q.type == Piece.FLAT && !p.surface && !q.surface && p.level == q.level &&
					p.dir == p.exit && q.dir == q.exit && p.dir == q.dir && q.length < 20) {
				++q.length;
				continue;
			}
		}
		result.append(clone p);
	}
	return result;
}
