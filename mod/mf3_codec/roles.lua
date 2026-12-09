-- mf3_codec.roles: candidate member names of the native objects of a build proposal, chosen by the
-- position of the object in the dump (Lua 5.2, zero globals, AGENTS.md §2.6). Decision D-113.
--
-- Used only as a fallback by reflect.lua for a native class that exposes no member list (build 40444:
-- the metatables of native classes have no `__members`, first in-game run of tree mode). The
-- names are the documented tealdef fields that proposal.lua already reads; a name that fails to
-- read is remembered per class, so the cost of a wrong name is paid once. The lists are plain data:
-- adding a field the replay needs is one line here, with no change to the wire format.

local M = {}

M.NAMES = {
  root = { "toAdd", "toRemove", "constructionsToAdd", "constructionsToRemove", "old2new", "old2newByRank",
    "proposal", "streetProposal", "terrain" },
  street = { "addedNodes", "addedSegments", "removedNodes", "removedSegments", "nodesToAdd", "edgesToAdd",
    "nodesToRemove", "edgesToRemove", "edgeObjectsToAdd", "edgeObjectsToRemove", "nodeConfigsToAdd",
    "nodeConfigsToRemove", "frozenNodes", "new2oldNodes", "new2oldSegments", "old2newNodes",
    "old2newSegments" },
  node = { "entity", "comp" },
  nodecomp = { "position", "doubleSlipSwitch", "trafficLightPreference" },
  segment = { "entity", "type", "comp", "streetEdge", "playerOwned" },
  segcomp = { "node0", "node1", "tangent0", "tangent1", "type", "typeIndex", "roadType", "roadTemplate",
    "roadStyle", "roadDevelopmentLocked", "objects", "laneConfigs", "edgeDecorations", "position0",
    "position1", "distance" },
  streetedge = { "precedenceNode0", "precedenceNode1" },
  playerowned = { "player" },
  edgeobj = { "edgeEntity", "left", "model", "name", "param", "playerEntity", "segmentEntity" },
  nodecfg = { "entity", "comp" },
  nodecfgcomp = { "crosswalks", "doubleSlipSwitch", "laneConnections", "trafficLightConfig",
    "trafficLightPreference", "userModifiedLaneConnections", "userModifiedTrafficLightStates" },
  laneconn = { "lane0", "lane1", "segment0", "segment1", "withRoad", "withTram" },
  tlc = { "states", "trafficLightType", "canSkip", "duration", "lockedLanes", "minDuration" },
  lane = { "speed", "width", "height", "forward", "transportModes", "offset" },
  construction = { "fileName", "params", "construction", "transf", "playerEntity", "name",
    "setAsHeadquarterHack", "hq" },
  vec3 = { "x", "y", "z" },
  context = { "player", "checkTerrainAlignment", "cleanupStreetGraph", "gatherBuildings", "gatherFields" },
}

local function strip_index(path)
  return (path:gsub("%[%d+%]$", ""))
end

local function last_key(path)
  return path:match("([%w_]+)$")
end

local LIST_ROLE = {
  addedNodes = "node", nodesToAdd = "node",
  addedSegments = "segment", edgesToAdd = "segment",
  nodeConfigsToAdd = "nodecfg", edgeObjectsToAdd = "edgeobj",
  constructionsToAdd = "construction", toAdd = "construction",
  laneConfigs = "lane", laneConnections = "laneconn",
}
local FIELD_ROLE = {
  streetEdge = "streetedge", playerOwned = "playerowned", trafficLightConfig = "tlc",
  position = "vec3", tangent0 = "vec3", tangent1 = "vec3", position0 = "vec3", position1 = "vec3",
  context = "context",
}
local COMP_OF = { node = "nodecomp", segment = "segcomp", nodecfg = "nodecfgcomp" }

--- Role of the object at `path` ("$.proposal.proposal.addedNodes[1].comp" ...), or nil.
function M.role_of(path)
  if type(path) ~= "string" then return nil end
  if path == "$.proposal" then return "root" end
  if path == "$.context" then return "context" end
  local base = strip_index(path)
  local key = last_key(base)
  if key == nil then return nil end
  local indexed = base ~= path
  if path:match("^%$%.proposal%.proposal$") or path:match("^%$%.proposal%.streetProposal$") then
    return "street"
  end
  if indexed and LIST_ROLE[key] then return LIST_ROLE[key] end
  if key == "comp" and not indexed then
    local parent = base:match("^(.*)%.comp$")
    local prole = parent and M.role_of(parent) or nil
    return prole and COMP_OF[prole] or nil
  end
  if not indexed and FIELD_ROLE[key] then return FIELD_ROLE[key] end
  return nil
end

--- Candidate names for the object at `path`: names, role (or nil).
function M.candidates_for(path)
  local role = M.role_of(path)
  if role == nil then return nil end
  return M.NAMES[role], role
end

return M
