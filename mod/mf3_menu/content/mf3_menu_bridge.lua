-- mf3_menu_bridge: client of the bridge's lobby.* routes, used by the menu page.
--
-- `transport(body) -> reply | nil, err` is injected (in the game it is the os.getenv IPC channel of
-- mf3_native; in tests a fake). `ipc` is the mf3_menu_ipc module. Every method returns
-- (result_table, err, detail) and never throws: the menu state must survive a missing or
-- misbehaving bridge (menu_tile.md §6 risk 5). The bridge must answer without blocking; hashing and
-- network work happen on its own threads.
--
-- Routes (contract for game_bridge/, not implemented there yet; docs/research/menu_lobby_lua.md):
--   lobby.host       {name, port, save{id,name}, manifest{...}, options{...}} -> snapshot
--   lobby.join       {name, address, port}                                    -> snapshot
--   lobby.leave      {}                                                       -> snapshot
--   lobby.snapshot   {}                                                       -> snapshot
--   lobby.ready      {ready=bool}                                             -> snapshot
--   lobby.start      {}                                                       -> snapshot
--   lobby.mod_status {state, completed, total, active, errors{...}}           -> snapshot
--   lobby.loaded     {}                                                       -> snapshot
--   lobby.kick       {id}  host: remove the player with players[i].id from the lobby (D-130) -> snapshot
--   lobby.change_save {save{name}, manifest{...}}                            -> snapshot
--                    host, in the open lobby: select another save (D-131); while the bridge checks it the
--                    snapshot has save.changing, a refusal comes back as save.change_error{code, detail}
--   lobby.fetch_save {}                                                       -> snapshot
--                    join: download the host's save again (the bridge requests it by itself once when the
--                    local copy differs or is missing; this is the retry after a failure, D-129)
--   lobby.hashes     {mods{...}, mp_mods{...}}
--                    -> {pending=bool, hashes{[mod_id]=hex}, mp_self=hex, unavailable{...}}
--                    `mods`: ids whose own content hash is wanted; `mp_mods`: the MF3 mods whose aggregate
--                    digest is wanted (reply field mp_self, absent until all are ready). `hashes` holds every
--                    ready id even while `pending` is true; `unavailable` lists ids the bridge cannot hash
--                    (not installed as far as it can see, installed twice, unreadable).
--   lobby.refresh_index {}                                                    -> {pending=true}
--                    forget the package scan and every hash, so that mods installed since (Mod Hub
--                    downloads in the lobby) are found; lobby.hashes answers pending until the rescan is done

local M = {}
M.__index = M

local pcall, type = pcall, type

function M.new(transport, ipc)
  return setmetatable({ transport = transport, ipc = ipc }, M)
end

function M:call(route, tbl)
  if type(self.transport) ~= "function" then return nil, "no_transport" end
  local body, err = self.ipc.encode(route, tbl or {})
  if not body then return nil, "encode_" .. tostring(err) end
  local ok, reply, terr = pcall(self.transport, body)
  if not ok then return nil, "transport_error" end
  if reply == nil then return nil, terr or "no_reply" end
  return self.ipc.decode_reply(reply)
end

function M:host(args) return self:call("lobby.host", args) end
function M:join(args) return self:call("lobby.join", args) end
function M:leave() return self:call("lobby.leave") end
function M:snapshot() return self:call("lobby.snapshot") end
function M:set_ready(ready) return self:call("lobby.ready", { ready = ready and true or false }) end
function M:start() return self:call("lobby.start") end
function M:report_mod_status(status) return self:call("lobby.mod_status", status) end
function M:report_loaded() return self:call("lobby.loaded") end
function M:fetch_save() return self:call("lobby.fetch_save") end
function M:kick(id) return self:call("lobby.kick", { id = id }) end
function M:change_save(args) return self:call("lobby.change_save", args) end
function M:refresh_index() return self:call("lobby.refresh_index") end
function M:hashes(mod_ids, mp_ids)
  return self:call("lobby.hashes", { mods = mod_ids or {}, mp_mods = mp_ids or {} })
end

return M
