/* SPDX-License-Identifier: GPL-2.0-or-later */
/** @file elevated_rail.h Railways and roads on free-standing pillars above the terrain. */

#ifndef ELEVATED_RAIL_H
#define ELEVATED_RAIL_H

#include <optional>
#include <set>
#include <vector>
#include <climits>
#include <functional>
#include "command_func.h"
#include "company_type.h"
#include "direction_type.h"
#include "extraplanar_infra.h"
#include "tile_cmd.h"

/** Clearance argument for surface structures which can never stand below an elevated railway. */
static constexpr int ELEVATED_RAIL_NEVER_BELOW = INT_MAX;

const ExtraplanarInfraCell *FindElevatedRailCell(int level, TileIndex tile);
bool IsElevatedRailAbove(TileIndex tile);
bool IsElevatedGroundRamp(TileIndex tile);
bool IsRaisedBridgeHead(TileIndex tile);
bool IsBridgeHeadForDeck(TileIndex head, DiagDirection dir, int level);
const ExtraplanarInfraCell *FindElevatedRoadRamp(TileIndex tile);
bool IsElevatedLevel(int level, TileIndex tile);
bool IsElevatedRailStep(const struct ExtraplanarRouteStep &step);
int GetHighestElevatedRailLevel(TileIndex tile);
int GetElevatedFacilitySignHeight(const struct BaseStation *st);

bool IsElevatedRailDrag(TileIndex start, TileIndex end, Track track, int level);
CommandCost CheckElevatedRailSite(DoCommandFlags flags, TileIndex tile, int low, int high);
CommandCost CheckElevatedPlatformSite(int level, TileIndex tile, bool waypoint);
bool IsElevatedPlatformBelow(int level, TileIndex tile);
CommandCost CheckBuildBelowElevatedRail(TileIndex tile, int clearance);
CommandCost CheckElevatedRailTerraform(TileIndex tile, int z_min, int z_max);
Money ElevatedRailCost(TileIndex tile, int level);

DiagDirection GetWalledEntranceDirection(TileIndex tile);
bool IsWalledEntrance(TileIndex tile);
bool IsOpenCutJoined(TileIndex tile, DiagDirection side);

/** Flat tiles dug one level down between vertical walls, open to the sky. Their neighbours keep their shape. */
extern std::set<TileIndex> _open_cuts;
inline bool IsOpenCut(TileIndex tile) { return !_open_cuts.empty() && _open_cuts.contains(tile); }
void DrawOpenCut(TileInfo *ti);
void DrawOpenCutOutline(TileIndex tile);
/** How a drag from the surface view relates to the floors of dug tiles. */
enum class OpenCutDrag : uint8_t {
	None,  ///< No dug tile is touched.
	Floor, ///< Only dug tiles and entrances of one depth: the drag lays on their floor.
	Mixed, ///< Dug tiles and ground of another height, which cannot be joined directly.
};
OpenCutDrag ClassifyOpenCutDrag(const std::vector<TileIndex> &tiles, int &level);

std::optional<std::pair<int, TileIndex>> PickElevatedBelowCursor(bool rail, bool road, bool extend, TileIndex ground, bool beside = false);
TileIndex GetLevelTileBelowCursor(int level);
void SetElevatedMode(bool elevated);
void UpdateElevatedMode(TileIndex tile);
TileIndex BeginAutoHeight(TileIndex tile, bool rail, bool road, bool extend, bool from_ground = false, bool beside = false);
TileIndex BeginAutoRamp(TileIndex tile, bool rail, bool up);
bool IsAutoHeightActive();
void EndAutoHeight();
bool IsVehicleBelowEntranceRoof(const struct Vehicle *v);
void DrawWalledEntrance(TileInfo *ti);
bool HasUndergroundPortalBridgeClearance(TileIndex tile, DiagDirection uphill);

void RemoveElevatedGroundRamp(TileIndex tile);
CommandCost CheckElevatedRampRemoval(TileIndex tile);
void ChangeOwnerOfElevatedRail(Owner old_owner, Owner new_owner);

void DrawElevatedRail(const TileInfo *ti);
int GetElevatedViewCeiling(TileIndex tile);

struct Rect;
struct Window;
/** Whether something at the given level on the neighbouring tile in this direction connects to a ramp. */
using RampConnectionProc = std::function<bool(DiagDirection, int)>;

/** The ramp which the tool would build at the cursor. */
struct RampToolPreview {
	TileIndex tile = INVALID_TILE;
	int level = 0; ///< Elevation at which the ramp starts.
	bool up = false; ///< Whether it leads to the level above instead of the one below.
	bool valid = false; ///< Whether it can be built.
	DiagDirection direction = DiagDirection::Invalid; ///< Direction in which it leads.

	bool operator==(const RampToolPreview &) const = default;
};
extern RampToolPreview _ramp_tool_preview;

bool IsRampToolUsable(TileIndex tile, bool up);
bool IsUndergroundRampFloor(TileIndex tile);
int GetRampToolUpperLevel(TileIndex tile, bool up);
bool ShowRampToolError(TileIndex tile, bool up);
void ShowRampToolPreview(Window *w, TileIndex tile, bool up, DiagDirection uphill, bool valid, const RampConnectionProc &reaches);
void ClearRampToolPreview();
void FollowRamp(TileIndex tile, bool up, DiagDirection uphill, const RampConnectionProc &reaches);
DiagDirection ChooseRampDirection(TileIndex tile, bool up, const RampConnectionProc &reaches);
void DrawRampToolIcon(const Rect &r, bool up, bool lowered);

#endif /* ELEVATED_RAIL_H */
