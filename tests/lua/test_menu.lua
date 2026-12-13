-- Tests of mod/mf3_menu (main-menu Multiplayer tile, D-102) on fake game environments. They check the
-- logic of the Lua layer only; nothing here proves how the game's menu state behaves (probes M3-M10).
local ROOT = (arg and arg[0] or ""):match("^(.*)[/\\]tests[/\\]lua[/\\]run%.lua$")
ROOT = (ROOT and ROOT ~= "" and (ROOT .. "/") or "")
local DIR = ROOT .. "mod/mf3_menu/content/"

local NAMES = { "ipc", "bridge", "manifest", "modcheck", "gate", "loader", "lobby", "view", "page", "layout", "ports", "ui_theme", "ui_model", "ui_kit", "ui_game", "compat_data", "compat" }

local function load_module(name)
  return assert(loadfile(DIR .. name .. ".lua"))()
end

return function(t)
  local M = {}
  for _, n in ipairs(NAMES) do M[n] = load_module("mf3_menu_" .. n) end
  local ipc = M.ipc

  -- no globals ---------------------------------------------------------------------------------
  t.test("menu: no module writes or reads an undeclared global", function()
    local allowed = {}
    for _, n in ipairs({ "assert", "error", "ipairs", "next", "pairs", "pcall", "select", "setmetatable", "getmetatable",
      "tonumber", "tostring", "type", "string", "table", "math", "os", "rawget", "rawset", "print", "require" }) do
      allowed[n] = true
    end
    local files = { "mf3_menu" }
    for _, n in ipairs(NAMES) do files[#files + 1] = "mf3_menu_" .. n end
    for _, f in ipairs(files) do
      local env = setmetatable({}, {
        __index = function(_, k)
          if allowed[k] then return _G[k] end
          error(f .. ": read of global " .. tostring(k))
        end,
        __newindex = function(_, k) error(f .. ": write of global " .. tostring(k)) end,
      })
      local chunk = assert(loadfile(DIR .. f .. ".lua", "t", env))
      local ok, err = pcall(chunk)
      if not ok then error(err) end
    end
  end)

  -- ipc ----------------------------------------------------------------------------------------
  t.test("ipc: nested table with awkward keys and values round-trips", function()
    local src = {
      name = "Dan 100%\nline2:=x", port = 27150, flag = true, empty = {},
      mod_params = { [""] = { ["advancedOptions.cargoIncome"] = 3, ["123"] = 7 }, budok_1 = { monorail = 16 } },
      list = { { id = "a", n = 1 }, { id = "b", n = 2 } },
    }
    local body = assert(ipc.encode("lobby.host", src))
    local route, back = ipc.decode(body)
    t.eq(route, "lobby.host")
    t.deep_eq(back, src)
  end)

  t.test("ipc: encoding is deterministic", function()
    local a = ipc.encode("r", { z = 1, a = 2, m = { 3, 4 } })
    local b = ipc.encode("r", { m = { 3, 4 }, a = 2, z = 1 })
    t.eq(a, b)
  end)

  t.test("ipc: floats, functions and cycles are refused, never thrown", function()
    local _, e1 = ipc.encode("r", { x = 1.5 })
    t.eq(e1, "float_not_allowed")
    local _, e2 = ipc.encode("r", { x = print })
    t.truthy(e2:find("unsupported_type", 1, true))
    local cyc = {}
    cyc.self = cyc
    local _, e3 = ipc.encode("r", cyc)
    t.eq(e3, "too_deep")
    local _, e4 = ipc.encode("bad route", {})
    t.eq(e4, "bad_route")
  end)

  t.test("ipc: malformed input is rejected with a reason", function()
    t.is_nil_err(ipc.decode("r\nnoequals"), select(2, ipc.decode("r\nnoequals")), "bad_line")
    t.eq(select(2, ipc.decode("r\na=i:12x")), "bad_integer")
    t.eq(select(2, ipc.decode("r\na=s:%zz")), "bad_escape")
    t.eq(select(2, ipc.decode("r\na=i:1\na=i:2")), "duplicate_path")
    t.eq(select(2, ipc.decode("r\na=i:1\na.b=i:2")), "path_conflict")
    t.eq(select(2, ipc.decode("r\na=q:1")), "bad_tag")
    t.eq(select(2, ipc.decode(string.rep("x", ipc.MAX_BODY + 1))), "too_large")
    t.eq(select(2, ipc.decode(nil)), "not_a_string")
  end)

  t.test("ipc: truncated and mutated bodies never throw", function()
    local body = assert(ipc.encode("lobby.join", { name = "A b", address = "10.0.0.2", port = 27150, l = { 1, 2, 3 } }))
    for i = 1, #body do
      local ok = pcall(ipc.decode, body:sub(1, i))
      t.truthy(ok, "truncated at " .. i)
      local mutated = body:sub(1, i - 1) .. string.char((body:byte(i) + 1) % 256) .. body:sub(i + 1)
      t.truthy(pcall(ipc.decode, mutated), "mutated at " .. i)
    end
  end)

  t.test("ipc: replies", function()
    t.deep_eq(ipc.decode_reply("ok"), {})
    t.deep_eq(ipc.decode_reply(assert(ipc.encode_reply({ phase = "lobby", rev = 3 }))), { phase = "lobby", rev = 3 })
    local r, code, detail = ipc.decode_reply(assert(ipc.encode_error("port_in_use", { detail = "27150" })))
    t.eq(r, nil)
    t.eq(code, "port_in_use")
    t.eq(detail.detail, "27150")
    t.eq(select(2, ipc.decode_reply("garbage")), "bad_reply")
  end)

  -- bridge client ------------------------------------------------------------------------------
  t.test("bridge: routes, errors and a throwing transport", function()
    local seen
    local b = M.bridge.new(function(body)
      seen = body
      return ipc.encode_reply({ phase = "idle" })
    end, ipc)
    t.deep_eq(b:snapshot(), { phase = "idle" })
    t.eq(seen, "lobby.snapshot")
    b:set_ready(true)
    t.eq(seen, "lobby.ready\nready=b:true")
    local boom = M.bridge.new(function() error("x") end, ipc)
    t.eq(select(2, boom:snapshot()), "transport_error")
    local none = M.bridge.new(nil, ipc)
    t.eq(select(2, none:snapshot()), "no_transport")
    local down = M.bridge.new(function() return nil, "bridge_down" end, ipc)
    t.eq(select(2, down:snapshot()), "bridge_down")
    local refused = M.bridge.new(function() return ipc.encode_error("port_in_use", { detail = "x" }) end, ipc)
    local r, code, detail = refused:host({ port = 1 })
    t.eq(r, nil)
    t.eq(code, "port_in_use")
    t.eq(detail.detail, "x")
  end)

  -- manifest (host) ----------------------------------------------------------------------------
  local function save_info(spec)
    local descs, mods = {}, {}
    for _, m in ipairs(spec) do
      descs[#descs + 1] = { modId = { name = m[1] }, modSource = m[2], modhubModId = { value = m[3] or "" }, name = m[4] or m[1] }
      if m[2] ~= "DLC" or m.in_mods then mods[#mods + 1] = { name = m[1] } end
    end
    return { mods = mods, metadata = { gameModDescs = descs }, modParams = spec.params or {} }
  end

  t.test("manifest: classification, load order, DLCs and mp_self", function()
    local info = save_info({
      { "urbangames_deluxe_upgrade_pack", "DLC" },
      { "release_mod_1", "BuiltInMods" },
      { "hub_b_1", "mod.io", "222" },
      { "mf3_bridge_1", "UserMods" },
      { "hub_a_1", "mod.io", "111" },
      params = { hub_a_1 = { capacity = 16 }, [""] = { ["map.size"] = 2 } },
    })
    local r = M.manifest.build(info, { mp_version = "0.1" })
    t.eq(r.ok, true)
    local ids, kinds = {}, {}
    for i, m in ipairs(r.manifest.mods) do ids[i], kinds[i] = m.mod_id, m.kind end
    t.deep_eq(ids, { "release_mod_1", "hub_b_1", "mf3_bridge_1", "hub_a_1" })
    t.deep_eq(kinds, { "builtin", "modhub", "mp_self", "modhub" })
    t.deep_eq(r.manifest.dlcs, { "urbangames_deluxe_upgrade_pack" })
    t.eq(r.manifest.mods[2].modhub_mod_id, "222")
    t.eq(r.manifest.mod_params.hub_a_1.capacity, 16)
    t.eq(r.manifest.mod_params[""]["map.size"], 2)
    t.eq(r.manifest.mp_self.version, "0.1")
    -- the manifest can be sent over the channel as it is
    t.truthy(ipc.encode("lobby.host", { manifest = r.manifest }))
  end)

  t.test("manifest: local and staging mods block hosting", function()
    local r = M.manifest.build(save_info({ { "mine_1", "UserMods" }, { "stage_1", "StagingArea" }, { "ok_1", "mod.io", "9" } }))
    t.eq(r.ok, false)
    t.eq(r.code, "HOST_UNSUPPORTED_LOCAL_MOD")
    t.eq(#r.blocked, 2)
    t.eq(r.blocked[1].mod_id, "mine_1")
  end)

  t.test("manifest: non-integer mod parameters are refused, DLC absent from mods is still listed", function()
    local info = save_info({ { "dlc_a", "DLC" }, params = { x_1 = { v = 1.5 } } })
    local r = M.manifest.build(info)
    t.eq(r.ok, false)
    t.eq(r.code, "MODPARAM_NOT_INTEGER")
    t.deep_eq(r.manifest.dlcs, { "dlc_a" })
  end)

  t.test("manifest: tolerates odd or hostile input", function()
    t.eq(M.manifest.build(nil).ok, true)
    t.eq(M.manifest.build({}).ok, true)
    local hostile = setmetatable({}, { __index = function() error("boom") end })
    t.eq(M.manifest.build(hostile).ok, true)
  end)

  -- modcheck (join) ----------------------------------------------------------------------------
  local function local_port(st)
    st = st or {}
    return {
      exists = function(id) return (st.installed or {})[id] ~= nil end,
      source = function(id) return (st.installed or {})[id] and st.installed[id].source or nil end,
      content_hash = function(id) return st.hashes and st.hashes[id] or (st.installed or {})[id] and st.installed[id].hash end,
      mp_hash = function(ids) if st.mp_seen then st.mp_seen[#st.mp_seen + 1] = ids end return st.mp end,
      forget = function() st.forgets = (st.forgets or 0) + 1 end,
    }
  end
  local manifest = {
    rev = 1, mp_self = { content_hash = "mphash" }, dlcs = { "dlc_a" },
    mods = {
      { mod_id = "mf3_ui_1", kind = "mp_self" },
      { mod_id = "b_1", kind = "builtin" },
      { mod_id = "h_1", kind = "modhub", modhub_mod_id = "11", content_hash = "H1" },
      { mod_id = "h_2", kind = "modhub", modhub_mod_id = "12", content_hash = "H2" },
    },
  }

  t.test("modcheck: everything present and equal is ready", function()
    local lp = local_port({ mp = "mphash", installed = {
      dlc_a = { source = "DLC" }, mf3_ui_1 = { source = "UserMods" }, b_1 = { source = "BuiltInMods" },
      h_1 = { source = "mod.io", hash = "H1" }, h_2 = { source = "mod.io", hash = "H2" } } })
    local d = M.modcheck.diff(manifest, lp)
    t.eq(d.ready, true)
    t.eq(#d.errors, 0)
    t.eq(d.counts.MATCH, 5)
  end)

  t.test("modcheck: missing, overridden, differing and pending are told apart", function()
    local lp = local_port({ mp = "other", installed = { b_1 = {}, h_1 = { source = "StagingArea", hash = "H1" } } })
    local d = M.modcheck.diff(manifest, lp)
    t.eq(d.ready, false)
    local by = {}
    for _, e in ipairs(d.entries) do by[e.mod_id] = e.state end
    t.eq(by.mf3, "MP_MOD_MISMATCH")
    t.eq(by.dlc_a, "MISSING_DLC")
    t.eq(by.h_1, "STAGING_OVERRIDE")
    t.eq(by.h_2, "MISSING_MODHUB")
    t.eq(#d.downloadable, 1)
    local lp2 = local_port({ mp = "mphash", installed = { dlc_a = {}, b_1 = {}, h_1 = { source = "mod.io", hash = "XX" }, h_2 = { source = "mod.io", hash = "pending" } } })
    local d2 = M.modcheck.diff(manifest, lp2)
    local by2 = {}
    for _, e in ipairs(d2.entries) do by2[e.mod_id] = e.state end
    t.eq(by2.h_1, "HASH_MISMATCH")
    t.eq(by2.h_2, "PENDING")
    t.eq(d2.pending, true)
    -- after our own download a mismatch means the host is outdated
    local d3 = M.modcheck.diff(manifest, lp2, { verified = { h_1 = true } })
    for _, e in ipairs(d3.entries) do by2[e.mod_id] = e.state end
    t.eq(by2.h_1, "HOST_OUTDATED_MOD")
  end)

  t.test("modcheck: a host without hashes is accepted but marked unverified", function()
    local m = { rev = 1, dlcs = {}, mods = { { mod_id = "h_1", kind = "modhub", modhub_mod_id = "1" } } }
    local d = M.modcheck.diff(m, local_port({ installed = { h_1 = { source = "mod.io", hash = "any" } } }))
    t.eq(d.ready, true)
    t.eq(d.entries[1].detail, "unverified")
  end)

  t.test("modcheck: built-in mods are compared by content hash", function()
    local m = { rev = 1, dlcs = {}, mods = {
      { mod_id = "b_1", kind = "builtin", content_hash = "B1" },
      { mod_id = "b_2", kind = "builtin", content_hash = "B2" },
      { mod_id = "b_3", kind = "builtin", content_hash = "B3" },
      { mod_id = "b_4", kind = "builtin", content_hash = "B4" },
      { mod_id = "b_5", kind = "builtin" } } }
    local lp = local_port({ installed = {
      b_1 = { source = "BuiltInMods", hash = "B1" }, b_2 = { source = "BuiltInMods", hash = "other" },
      b_3 = { source = "BuiltInMods", hash = "pending" }, b_4 = { source = "BuiltInMods", hash = "unavailable" },
      b_5 = { source = "BuiltInMods", hash = "never asked" } } })
    local d = M.modcheck.diff(m, lp)
    local by = {}
    for _, e in ipairs(d.entries) do by[e.mod_id] = e end
    t.eq(by.b_1.state, "MATCH")
    t.eq(by.b_2.state, "HASH_MISMATCH")
    t.eq(by.b_3.state, "PENDING")
    t.eq(by.b_4.state, "HASH_MISMATCH")
    t.eq(by.b_4.detail, "unavailable")
    t.eq(by.b_5.state, "MATCH")
    t.eq(by.b_5.detail, "unverified")
    t.eq(d.ready, false)
    t.eq(d.pending, true)
    -- a built-in mod that is missing is still told apart from one that differs
    local d2 = M.modcheck.diff(m, local_port({ installed = {} }))
    t.eq(d2.counts.MISSING_BUILTIN, 5)
    -- and a built-in mod is never offered for download
    t.eq(#d2.downloadable, 0)
  end)

  t.test("modcheck: a different MF3 version blocks, an unknown local version is not compared", function()
    local m = { rev = 1, dlcs = {}, mp_self = { version = "0.2", content_hash = "mphash" }, mods = {
      { mod_id = "mf3_ui_1", kind = "mp_self" } } }
    local lp = local_port({ mp = "mphash", installed = { mf3_ui_1 = {} } })
    local same = M.modcheck.diff(m, lp, { mp_version = "0.2" })
    t.eq(same.ready, true)
    local other = M.modcheck.diff(m, lp, { mp_version = "0.3" })
    t.eq(other.ready, false)
    t.eq(other.entries[1].state, "MP_MOD_MISMATCH")
    t.eq(other.entries[1].detail, "version")
    t.eq(other.errors[1].code, "MP_MOD_MISMATCH")
    -- the hash is not asked for once the version already differs
    local seen = {}
    M.modcheck.diff(m, local_port({ mp = "mphash", mp_seen = seen, installed = { mf3_ui_1 = {} } }), { mp_version = "0.3" })
    t.eq(#seen, 0)
    -- nothing to compare with: the digest decides
    t.eq(M.modcheck.diff(m, lp).ready, true)
    t.eq(M.modcheck.diff(m, lp, { mp_version = "" }).ready, true)
    local no_host_version = { rev = 1, dlcs = {}, mp_self = { content_hash = "mphash" }, mods = m.mods }
    t.eq(M.modcheck.diff(no_host_version, lp, { mp_version = "0.3" }).ready, true)
  end)

  t.test("modcheck: the MF3 digest is asked for the ids of the manifest's mp_self entries", function()
    local seen = {}
    local m = { rev = 1, dlcs = {}, mp_self = { content_hash = "mphash" }, mods = {
      { mod_id = "b_1", kind = "builtin" }, { mod_id = "mf3_ui_1", kind = "mp_self" },
      { mod_id = "mf3_bridge_1", kind = "mp_self" } } }
    local lp = local_port({ mp = "mphash", mp_seen = seen, installed = { b_1 = {}, mf3_ui_1 = {}, mf3_bridge_1 = {} } })
    local d = M.modcheck.diff(m, lp)
    t.eq(d.ready, true)
    t.deep_eq(seen[1], { "mf3_ui_1", "mf3_bridge_1" })
    -- a digest the bridge cannot compute (an MF3 mod is installed twice) blocks like a mismatch
    local d2 = M.modcheck.diff(m, local_port({ mp = "unavailable", installed = { b_1 = {}, mf3_ui_1 = {}, mf3_bridge_1 = {} } }))
    local mf3
    for _, e in ipairs(d2.entries) do if e.mod_id == "mf3" then mf3 = e end end
    t.eq(mf3.state, "MP_MOD_MISMATCH")
    t.eq(mf3.detail, "unavailable")
    -- a host that sends a digest but lists no MF3 mod cannot be verified: blocked, never "pending"
    local m2 = { rev = 1, dlcs = {}, mp_self = { content_hash = "mphash" }, mods = {} }
    local d3 = M.modcheck.diff(m2, local_port({ mp = "mphash" }))
    t.eq(d3.pending, false)
    t.eq(d3.entries[1].state, "MP_MOD_MISMATCH")
    t.eq(d3.entries[1].detail, "no_mp_mods")
  end)

  t.test("ports: content_hash and mp_hash read the lobby.hashes reply", function()
    local calls, reply = {}, nil
    local bridge = { hashes = function(_, mods, mp) calls[#calls + 1] = { mods = mods, mp = mp } return reply end }
    local lp = M.ports.local_port({}, bridge, function() return { "fallback_1" } end)
    reply = { pending = true, hashes = {}, unavailable = {} }
    t.eq(lp.content_hash("a_1"), "pending")
    reply = { pending = true, hashes = { a_1 = "AA" } } -- ready ids are used even while others are pending
    t.eq(lp.content_hash("a_1"), "AA")
    reply = nil
    t.eq(lp.content_hash("a_1"), "AA") -- cached
    t.eq(lp.content_hash("b_1"), nil)  -- no reply from the bridge
    reply = { pending = false, hashes = {}, unavailable = { "c_1" } }
    t.eq(lp.content_hash("c_1"), "unavailable")
    reply = { pending = true, hashes = {}, mp_self = "" }
    t.eq(lp.mp_hash({ "mf3_ui_1" }), "pending")
    reply = { pending = false, hashes = {}, mp_self = "ff00", unavailable = {} }
    t.eq(lp.mp_hash({ "mf3_ui_1", "mf3_bridge_1" }), "ff00")
    t.deep_eq(calls[#calls].mods, {})
    t.deep_eq(calls[#calls].mp, { "mf3_ui_1", "mf3_bridge_1" })
    reply = { pending = false, hashes = {}, unavailable = { "mf3_ui_1" } }
    t.eq(lp.mp_hash({ "mf3_ui_1" }), "unavailable")
    reply = { pending = true, hashes = {} }
    lp.mp_hash() -- without ids it falls back to the provider
    t.deep_eq(calls[#calls].mp, { "fallback_1" })
  end)

  t.test("ports: forget drops the cached hashes and asks the bridge to rescan", function()
    local refreshes, reply = 0, { pending = false, hashes = { a_1 = "AA" } }
    local bridge = {
      hashes = function() return reply end,
      refresh_index = function() refreshes = refreshes + 1; return { pending = true } end,
    }
    local lp = M.ports.local_port({}, bridge)
    t.eq(lp.content_hash("a_1"), "AA")
    lp.forget()
    t.eq(refreshes, 1)
    reply = { pending = true, hashes = {} }
    t.eq(lp.content_hash("a_1"), "pending") -- asked again, not answered from the cache
    reply = { pending = false, hashes = { a_1 = "BB" } }
    t.eq(lp.content_hash("a_1"), "BB")
  end)

  t.test("bridge client: lobby.hashes carries both lists through the codec", function()
    local sent
    local client = M.bridge.new(function(body) sent = body return "ok\npending=b:false\nmp_self=s:ab" end, ipc)
    local res = client:hashes({ "a_1" }, { "mf3_ui_1" })
    t.eq(res.mp_self, "ab")
    local route, body = ipc.decode(sent)
    t.eq(route, "lobby.hashes")
    t.eq(body.mods[1], "a_1")
    t.eq(body.mp_mods[1], "mf3_ui_1")
    client:hashes({ "a_1" })
    local _, body2 = ipc.decode(sent)
    t.deep_eq(body2.mp_mods, {})
  end)

  t.test("modcheck: messages", function()
    t.truthy(M.modcheck.message("MISSING_DLC", "x"):find("x", 1, true))
    t.eq(M.modcheck.message("NOPE"), "NOPE")
  end)

  local function fake_hub(opts)
    opts = opts or {}
    local hub = { logged = opts.logged ~= false, subs = {}, states = {}, refreshed = 0 }
    function hub.logged_in() return hub.logged end
    function hub.subscribe(id, cb) hub.subs[#hub.subs + 1] = id; if opts.sub_fail then cb(false, "x") else cb(true) end end
    function hub.install_state(id) return hub.states[id] or "Downloading" end
    function hub.refresh() hub.refreshed = hub.refreshed + 1 end
    return hub
  end

  t.test("downloader: subscribe, install, refresh once, mods become visible", function()
    local now, installed = 0, {}
    local hub = fake_hub()
    local lp = { exists = function(id) return installed[id] == true end }
    local dl = M.modcheck.Downloader.new(hub, lp, function() return now end, { max_parallel = 1, poll_s = 0.5 })
    t.truthy(dl:start({ { mod_id = "h_1", modhub_mod_id = "11" }, { mod_id = "h_2", modhub_mod_id = "12" } }))
    dl:step()
    t.eq(#hub.subs, 1) -- max_parallel respected
    now = 1; hub.states["11"] = "Installed"; installed.h_1 = true; dl:step()
    now = 2; dl:step()
    t.eq(#hub.subs, 2)
    now = 3; hub.states["12"] = "Installed"; installed.h_2 = true
    local sum = dl:step()
    now = 4; sum = dl:step()
    t.eq(sum.state, "done")
    t.eq(sum.done, 2)
    t.eq(hub.refreshed, 1)
  end)

  t.test("downloader: not logged in, failed subscribe, full disk, invisible install", function()
    local lp = { exists = function() return false end }
    local d1 = M.modcheck.Downloader.new(fake_hub({ logged = false }), lp, function() return 0 end)
    local ok, err = d1:start({ { mod_id = "a", modhub_mod_id = "1" } })
    t.eq(ok, nil)
    t.eq(err, "MODHUB_NOT_LOGGED_IN")
    t.eq(d1:summary().state, "failed")

    local now = 0
    local d2 = M.modcheck.Downloader.new(fake_hub({ sub_fail = true }), lp, function() return now end)
    d2:start({ { mod_id = "a", modhub_mod_id = "1" } })
    t.eq(d2:step().state, "failed")
    t.eq(d2:summary().errors[1].code, "MODHUB_UNAVAILABLE")

    local hub3 = fake_hub()
    local d3 = M.modcheck.Downloader.new(hub3, lp, function() return now end, { visible_timeout_s = 5 })
    d3:start({ { mod_id = "a", modhub_mod_id = "1" } })
    d3:step()
    hub3.states["1"] = "InsufficientSpace"
    now = 1
    local s3 = d3:step()
    t.eq(s3.errors[1].code, "INSUFFICIENT_SPACE")

    local hub4 = fake_hub()
    local d4 = M.modcheck.Downloader.new(hub4, lp, function() return now end, { visible_timeout_s = 5 })
    now = 10
    d4:start({ { mod_id = "a", modhub_mod_id = "1" } })
    d4:step()
    hub4.states["1"] = "Installed"
    now = 11; d4:step() -- installed, refreshed, not visible
    now = 17
    t.eq(d4:step().state, "restart_required")
  end)

  t.test("downloader: nothing to do is done at once", function()
    local dl = M.modcheck.Downloader.new(fake_hub(), {}, function() return 0 end)
    t.truthy(dl:start({}))
    t.eq(dl:summary().state, "done")
  end)

  -- gate ---------------------------------------------------------------------------------------
  t.test("gate: an early Start click does nothing, release starts the world once", function()
    local calls, logs = 0, {}
    local app = { startReadyGame = function() calls = calls + 1 end }
    local g = M.gate.new(app, function(m) logs[#logs + 1] = m end)
    t.truthy(g:install())
    app.startReadyGame() -- the game's Start button
    t.eq(calls, 0)
    t.eq(#logs, 1)
    g:set_open(true)
    app.startReadyGame()
    t.eq(calls, 1)
    g:set_open(false)
    t.truthy(g:release())
    t.eq(calls, 2)
    t.eq(g:release(), false) -- once
    g:uninstall()
    app.startReadyGame()
    t.eq(calls, 3)
  end)

  t.test("gate: a callable-table startReadyGame is wrapped and released once", function()
    local calls = 0
    local app = { startReadyGame = setmetatable({}, { __call = function() calls = calls + 1 end }) }
    local g = M.gate.new(app)
    t.eq(g:install(), true)
    app.startReadyGame()
    t.eq(calls, 0)
    t.eq(g:release(), true)
    t.eq(calls, 1)
    g:uninstall()
    t.eq(type(app.startReadyGame), "table")
  end)

  t.test("gate: read-only app and missing function are reported", function()
    local ro = setmetatable({}, { __index = { startReadyGame = function() end }, __newindex = function() error("ro") end })
    t.eq(select(2, M.gate.new(ro):install()), "app_readonly")
    local silent = setmetatable({}, { __index = { startReadyGame = function() end }, __newindex = function() end })
    t.eq(select(2, M.gate.new(silent):install()), "app_readonly")
    t.eq(select(2, M.gate.new({}):install()), "no_startReadyGame")
    local ok, err = M.gate.new({ startReadyGame = function() error("e") end }):release()
    t.eq(ok, nil)
    t.truthy(err:find("e", 1, true))
  end)

  -- loader -------------------------------------------------------------------------------------
  local function load_env(opts)
    opts = opts or {}
    local env = { calls = {}, ready = false }
    env.app = {
      setWaitForStartReadyGame = function() env.calls[#env.calls + 1] = "wait" end,
      loadGame = function(id, editor, details) env.calls[#env.calls + 1] = "load"; env.loaded = { id = id, editor = editor, details = details } end,
      isWaitForStartReadyGame = function() return true end,
      getProgressMonitor = function() return { getProgress = function() return env.progress or 0 end } end,
    }
    env.api = { type = { SaveGameDetails = { new = function(info) return { base = info } end } } }
    env.saves = {
      find = function(name) if name == "Alpha" then return { ref = "alpha" } end end,
      info = function(ref, cb)
        if opts.async then env.pending = cb else if opts.no_info then cb(nil, "gone") else cb({ name = "info" }) end end
      end,
    }
    return env
  end

  t.test("loader: mod list keeps DLCs and load order and appends MF3 mods", function()
    local ids = M.loader.mod_list({ dlcs = { "dlc" }, mods = { { mod_id = "a" }, { mod_id = "mf3_ui_1" } } }, { "mf3_ui_1", "mf3_menu_1" })
    t.deep_eq(ids, { "dlc", "a", "mf3_ui_1", "mf3_menu_1" })
  end)

  t.test("loader: wait-for-start precedes loadGame, details carry the host's mods", function()
    local env = load_env()
    local l = M.loader.new(env)
    local manifest = { dlcs = {}, mods = { { mod_id = "a" } }, mod_params = { a = { x = 1 } } }
    t.truthy(l:begin({ name = "Alpha" }, manifest, { "mf3_menu_1" }))
    t.deep_eq(env.calls, { "wait", "load" })
    t.deep_eq(env.loaded.details.mods, { "a", "mf3_menu_1" })
    t.eq(env.loaded.details.modParams.a.x, 1)
    t.eq(env.loaded.editor, false)
    t.eq(l:poll(), "loading")
    env.progress = 1
    t.eq(l:poll(), "ready")
  end)

  t.test("loader: the poll logs what it reads when it changes, and a failing read does not report ready", function()
    local env = load_env()
    local lines = {}
    env.log = function(m) lines[#lines + 1] = m end
    local l = M.loader.new(env)
    l:begin({ name = "Alpha" }, { dlcs = {}, mods = {} }, {})
    env.progress = 0.5
    l:poll(); l:poll()
    t.eq(#lines, 1) -- the same reading is logged once
    t.truthy(lines[1]:find("load poll: waiting=true progress=0.5", 1, true))
    env.progress = 0.97
    t.eq(l:poll(), "loading")
    t.eq(#lines, 2)
    env.app.getProgressMonitor = function() error("no monitor") end
    t.eq(l:poll(), "loading")
    t.truthy(lines[#lines]:find("error", 1, true))
  end)

  t.test("loader: unknown save, failed info and asynchronous info", function()
    local env = load_env()
    local l = M.loader.new(env)
    t.eq(select(2, l:begin({ name = "Nope" }, {}, {})), "SAVE_NOT_FOUND")
    t.eq(l:poll(), "error")
    local env2 = load_env({ no_info = true })
    local l2 = M.loader.new(env2)
    t.truthy(l2:begin({ name = "Alpha" }, {}, {}))
    local st, err = l2:poll()
    t.eq(st, "error")
    t.eq(err, "gone")
    local env3 = load_env({ async = true })
    local l3 = M.loader.new(env3)
    t.truthy(l3:begin({ name = "Alpha" }, {}, {}))
    t.eq(l3:poll(), "resolving")
    t.eq(#env3.calls, 0)
    env3.pending({ name = "info" })
    t.eq(l3:poll(), "loading")
    t.eq(select(2, l3:begin({ name = "Alpha" }, {}, {})), "busy")
  end)

  t.test("loader: an exception inside the load call becomes an error state", function()
    local env = load_env()
    env.app.loadGame = function() error("assert") end
    local l = M.loader.new(env)
    l:begin({ name = "Alpha" }, {}, {})
    local st, err = l:poll()
    t.eq(st, "error")
    t.truthy(err:find("LOAD_FAILED", 1, true))
  end)

  -- lobby controller ---------------------------------------------------------------------------
  local function fake_bridge()
    local fb = { calls = {}, snap = { phase = "idle", players = {} } }
    local function rec(name, ret)
      return function(_, arg)
        fb.calls[#fb.calls + 1] = { name = name, arg = arg }
        if fb.fail then return nil, "bridge_down" end
        return ret and ret(arg) or fb.snap
      end
    end
    fb.host = rec("host", function() fb.snap = { phase = "hosting", role = "host", players = { { name = "Me", self = true, ready = true } } }; return fb.snap end)
    fb.join = rec("join", function() fb.snap = { phase = "connecting", role = "join", players = {} }; return fb.snap end)
    fb.leave = rec("leave", function() fb.snap = { phase = "idle", players = {} }; return fb.snap end)
    fb.snapshot = rec("snapshot")
    fb.set_ready = function(_, r) fb.calls[#fb.calls + 1] = { name = "ready", arg = r }; return fb.snap end
    fb.start = rec("start")
    fb.report_mod_status = rec("mod_status")
    fb.report_loaded = rec("loaded")
    return fb
  end

  local function make_ctl(over)
    over = over or {}
    local now = 0
    local env = load_env()
    local fb = over.bridge or fake_bridge()
    local installed = over.installed or {}
    local lp_state = { mp = "mphash", installed = installed }
    local lp = local_port(lp_state)
    local hub = fake_hub()
    local app_calls = { start = 0 }
    env.app.startReadyGame = function() app_calls.start = app_calls.start + 1 end
    local saves = {
      list = function() return { { name = "Alpha", id = "id_alpha" }, { name = "autosave_1", id = "id_auto" } } end,
      find = env.saves.find,
      info = function(ref, cb) cb(over.info or save_info({ { "hub_1", "mod.io", "5" } })) end,
    }
    env.saves = saves
    local ctl = M.lobby.new({
      bridge = fb, manifest = M.manifest, modcheck = M.modcheck, loader = M.loader.new(env),
      gate = M.gate.new(env.app), saves = saves, lp = lp, hub = hub, clock = function() return now end,
      mp_ids = { "mf3_menu_1" }, defaults = { name = "Me" },
    })
    return ctl, { fb = fb, now = function(v) if v then now = v end return now end, app = env.app, app_calls = app_calls, env = env, hub = hub, installed = installed, lp_state = lp_state }
  end

  t.test("lobby: home, host page lists saves without autosaves and checks the selected one", function()
    local ctl = make_ctl()
    ctl:open()
    t.eq(ctl.page, "home")
    ctl:act("go_host")
    t.eq(#ctl.saves, 1)
    t.eq(ctl:can_host(), false)
    ctl:act("select_save", 1)
    t.eq(ctl:can_host(), true)
    ctl:act("toggle_show_auto")
    t.eq(#ctl.saves, 2)
    t.eq(ctl.selected, nil) -- list refreshed, selection cleared
    ctl:act("back")
    t.eq(ctl.page, "home")
    ctl:act("back")
    t.eq(ctl.page, "none")
  end)

  t.test("lobby: hosting a save with a local mod is blocked and explained", function()
    local ctl = make_ctl({ info = save_info({ { "mine_1", "UserMods" } }) })
    ctl:act("go_host")
    ctl:act("select_save", 1)
    t.eq(ctl:can_host(), false)
    t.eq(ctl.host_check.code, "HOST_UNSUPPORTED_LOCAL_MOD")
    t.eq(select(2, ctl:host()), "not_ready")
    local vm = M.view.build(ctl)
    t.truthy(vm.lines[1].text:find("mine_1", 1, true))
  end)

  t.test("lobby: the host sends the port as an integer, a bad port is refused before the bridge", function()
    local ctl, h = make_ctl()
    ctl:act("go_host"); ctl:act("select_save", 1)
    ctl:act("set_field", { name = "port", value = "27150" })
    t.truthy(ctl:host())
    t.eq(h.fb.calls[#h.fb.calls].arg.port, 27150)
    local ctl2, h2 = make_ctl()
    ctl2:act("go_host"); ctl2:act("select_save", 1)
    local n = #h2.fb.calls
    for _, bad in ipairs({ "", "abc", "0", "70000", "12.5" }) do
      ctl2:act("set_field", { name = "port", value = bad })
      local r, why = ctl2:host()
      t.eq(r, nil)
      t.eq(why, "bad_port")
    end
    t.eq(#h2.fb.calls, n)
    t.truthy(ctl2.message:find("port", 1, true))
  end)

  t.test("lobby: host flow up to the world start behind the barrier", function()
    local ctl, h = make_ctl()
    ctl:act("go_host"); ctl:act("select_save", 1)
    t.truthy(ctl:host())
    t.eq(ctl.page, "lobby")
    t.eq(h.fb.calls[#h.fb.calls].arg.manifest.mods[1].mod_id, "hub_1")
    t.eq(h.fb.calls[#h.fb.calls].arg.save.name, "Alpha")
    t.eq(ctl:can_start(), false) -- alone
    h.fb.snap = { phase = "lobby", role = "host", players = { { name = "Me", self = true, ready = true }, { name = "B", ready = false } } }
    h.now(1); ctl:step()
    t.eq(ctl:can_start(), false)
    h.fb.snap.players[2].ready = true
    h.now(2); ctl:step()
    t.eq(ctl:can_start(), true)
    t.truthy(ctl:start())
    -- LOBBY_START arrives: the load begins, with the early Start click blocked
    h.fb.snap = { phase = "loading", role = "host", start_requested = true, manifest = { rev = 1, mods = { { mod_id = "hub_1" } }, dlcs = {} },
      save = { name = "Alpha" }, players = { { name = "Me", self = true }, { name = "B" } } }
    h.now(3); ctl:step()
    t.eq(ctl.page, "loading")
    t.eq(ctl.load_state, "begun")
    -- the world finishes loading: LOADED goes to the bridge, the world still waits
    h.env.progress = 1
    h.now(4); ctl:step()
    t.eq(ctl.load_state, "loaded")
    local last = h.fb.calls[#h.fb.calls]
    t.eq(last.name, "loaded")
    h.app.startReadyGame() -- an early click: blocked, the gate waits for the other players and gives up
    t.eq(h.app_calls.start, 0)
    -- SESSION_START
    h.fb.snap.session_start = true
    h.now(5); ctl:step()
    t.eq(h.app_calls.start, 1)
    t.eq(ctl.page, "none")
    t.eq(ctl.in_session, false)
  end)

  t.test("lobby: the Start click reports loaded and waits for SESSION_START when the step timer has stopped", function()
    local ctl, h = make_ctl({ installed = { hub_1 = { source = "mod.io" } } })
    ctl.in_session, ctl.load_state, ctl.page = true, "begun", "loading"
    ctl.snapshot = { phase = "loading", role = "join", start_requested = true, players = {} }
    ctl.deps.gate:install()
    ctl.deps.gate.on_click = function() ctl:_on_start_click() end
    ctl.deps.clock = h.clock_fn or ctl.deps.clock
    -- no SESSION_START: the click reports loaded once, polls, gives up and the world does not start
    h.fb.snap = { phase = "loading", role = "join", players = {} }
    h.app.startReadyGame()
    t.eq(h.app_calls.start, 0)
    t.eq(ctl.load_state, "loaded")
    local reports = 0
    for _, c in ipairs(h.fb.calls) do if c.name == "loaded" then reports = reports + 1 end end
    t.eq(reports, 1)
    h.app.startReadyGame() -- a second click does not report again
    reports = 0
    for _, c in ipairs(h.fb.calls) do if c.name == "loaded" then reports = reports + 1 end end
    t.eq(reports, 1)
    t.eq(h.app_calls.start, 0)
    -- SESSION_START arrived in the meantime: the click opens the gate and the game's function runs once
    h.fb.snap = { phase = "loading", role = "join", session_start = true, players = {} }
    h.app.startReadyGame()
    t.eq(h.app_calls.start, 1)
    t.eq(ctl.load_state, "released")
    t.eq(ctl.in_session, false)
    -- a session that ended while waiting does not start the world
    local ctl2, h2 = make_ctl({ installed = { hub_1 = { source = "mod.io" } } })
    ctl2.in_session, ctl2.load_state = true, "begun"
    ctl2.deps.gate:install()
    ctl2.deps.gate.on_click = function() ctl2:_on_start_click() end
    h2.fb.snap = { phase = "closed", players = {} }
    h2.app.startReadyGame()
    t.eq(h2.app_calls.start, 0)
  end)

  t.test("lobby: a Start click while the pump runs reports loaded and returns at once; the step releases the world (D-151)", function()
    local ctl, h = make_ctl({ installed = { hub_1 = { source = "mod.io" } } })
    ctl.in_session, ctl.load_state, ctl.page = true, "begun", "loading"
    ctl.snapshot = { phase = "loading", role = "join", start_requested = true, players = {} }
    ctl.deps.gate:install()
    ctl.deps.gate.on_click = function() ctl:_on_start_click() end
    h.fb.snap = { phase = "loading", role = "join", players = {} }
    h.now(10)
    ctl:step("frame") -- the pump ran a moment ago
    t.eq(ctl:pump_alive(), true)
    local polls = 0
    local snapshot = h.fb.snapshot
    h.fb.snapshot = function(...) polls = polls + 1; return snapshot(...) end
    h.now(10.5)
    h.app.startReadyGame() -- early click: no SESSION_START yet
    t.eq(h.app_calls.start, 0)
    t.eq(ctl.load_state, "loaded")
    t.truthy(polls <= 2) -- one snapshot, not the blocking loop of a stalled pump
    -- the next step of the pump sees SESSION_START and releases the world, once
    h.fb.snap = { phase = "loading", role = "join", session_start = true, players = {} }
    h.now(11)
    ctl:step("frame")
    t.eq(h.app_calls.start, 1)
    t.eq(ctl.load_state, "released")
    -- a click after a pump that stopped (no step for longer than PUMP_ALIVE_S) is the blocking fallback again
    local ctl2, h2 = make_ctl()
    ctl2.in_session, ctl2.load_state = true, "begun"
    ctl2.deps.gate:install()
    ctl2.deps.gate.on_click = function() ctl2:_on_start_click() end
    h2.fb.snap = { phase = "loading", role = "join", players = {} }
    h2.now(1)
    ctl2:step("timer")
    h2.now(1 + M.lobby.PUMP_ALIVE_S + 1)
    t.eq(ctl2:pump_alive(), false)
    local n2 = 0
    local snapshot2 = h2.fb.snapshot
    h2.fb.snapshot = function(...) n2 = n2 + 1; return snapshot2(...) end
    ctl2.deps.clock = (function() local c = 0; return function() c = c + 5; return c + 100 end end)()
    ctl2.last_step_at = nil
    h2.app.startReadyGame()
    t.truthy(n2 > 2) -- it waited and polled until the limit
    t.eq(h2.app_calls.start, 0)
  end)

  t.test("lobby: the heartbeat names the sources that stepped the controller", function()
    local ctl, h = make_ctl()
    local logs = {}
    ctl.deps.log = function(m) logs[#logs + 1] = m end
    ctl.in_session, ctl.load_state, ctl.page = true, "begun", "loading"
    h.fb.snap = { phase = "loading", role = "join", players = {} }
    h.now(1); ctl:step("frame")
    h.now(2); ctl:step("timer")
    h.now(3); ctl:step("frame")
    t.eq(ctl.step_sources.frame, 2)
    t.eq(ctl.step_sources.timer, 1)
    local seen
    for _, m in ipairs(logs) do if m:find("step alive", 1, true) then seen = m end end
    t.truthy(seen)
    t.truthy(seen:find("src=frame:", 1, true))
  end)

  t.test("lobby: join flow, mod check, download consent, ready", function()
    local ctl, h = make_ctl({ installed = { dlc_a = {}, b_1 = {}, mf3_ui_1 = {} } })
    ctl:act("go_join")
    ctl.form.address = ""
    t.eq(select(2, ctl:join()), "bad_form")
    ctl:act("set_field", { name = "address", value = "10.0.0.2" })
    t.truthy(ctl:join())
    t.eq(h.fb.calls[#h.fb.calls].arg.port, 27150)
    local man = { rev = 1, mp_self = { content_hash = "mphash" }, dlcs = { "dlc_a" },
      mods = { { mod_id = "mf3_ui_1", kind = "mp_self" }, { mod_id = "b_1", kind = "builtin" },
        { mod_id = "h_1", kind = "modhub", modhub_mod_id = "11", content_hash = "H1" } } }
    h.fb.snap = { phase = "lobby", role = "join", manifest = man, save = { name = "Alpha" }, players = { { name = "Host", ready = true }, { name = "Me", self = true } } }
    h.now(1); ctl:step()
    t.eq(ctl.diff.ready, false)
    t.eq(ctl:can_ready(), false)
    local st = h.fb.calls[#h.fb.calls]
    t.eq(st.name, "mod_status")
    t.eq(st.arg.state, "FAILED") -- the missing mod is not an error code, but the state is not READY
    -- no download without consent
    t.eq(#h.hub.subs, 0)
    ctl:act("download")
    t.eq(ctl.downloader.state, "running")
    h.now(2); ctl:step()
    t.eq(#h.hub.subs, 1)
    h.hub.states["11"] = "Installed"
    h.installed.h_1 = { source = "mod.io", hash = "H1" }
    h.now(3); ctl:step()
    h.now(4); ctl:step()
    h.now(5); ctl:step()
    t.eq(ctl.diff.ready, true)
    t.eq(ctl:can_ready(), true)
    t.eq(h.lp_state.forgets, 1) -- the bridge rescans its packages once after the download
    local found
    for _, c in ipairs(h.fb.calls) do if c.name == "mod_status" and c.arg.state == "READY" then found = true end end
    t.truthy(found, "READY reported")
    ctl:act("ready")
    t.eq(h.fb.calls[#h.fb.calls].arg, true)
  end)

  t.test("lobby: status reports are sent only when they change", function()
    local ctl, h = make_ctl({ installed = { dlc_a = {}, b_1 = {} } })
    ctl:act("go_join"); ctl.form.address = "h"
    ctl:join()
    h.fb.snap = { phase = "lobby", role = "join", manifest = { rev = 1, dlcs = {}, mods = {} }, players = {} }
    for i = 1, 5 do h.now(i); ctl:step() end
    local n = 0
    for _, c in ipairs(h.fb.calls) do if c.name == "mod_status" then n = n + 1 end end
    t.eq(n, 1)
  end)

  t.test("lobby: host leaving or an error closes the session with the reason", function()
    local ctl, h = make_ctl()
    ctl:act("go_join"); ctl.form.address = "h"
    ctl:join()
    h.fb.snap = { phase = "closed", role = "join", error = { code = "host_left", detail = "x" }, players = {} }
    h.now(1); ctl:step()
    t.eq(ctl.page, "home")
    t.eq(ctl.in_session, false)
    t.truthy(ctl.message:find("host_left", 1, true))
  end)

  t.test("lobby: leave tells the bridge and clears the session", function()
    local ctl, h = make_ctl()
    ctl:act("go_join"); ctl.form.address = "h"
    ctl:join()
    ctl:act("leave")
    t.eq(h.fb.calls[#h.fb.calls].name, "leave")
    t.eq(ctl.page, "home")
    t.eq(ctl.in_session, false)
  end)

  t.test("lobby: a dead bridge is tolerated and shown after three failures", function()
    local ctl, h = make_ctl()
    ctl:open()
    h.fb.fail = true
    for i = 1, 4 do h.now(i * 2); ctl:step() end
    t.eq(ctl.snapshot, nil)
    t.eq(ctl.bridge_error, "bridge_down")
    t.truthy(M.view.build(ctl).lines[1].text:find("Lost contact", 1, true))
    t.eq(select(2, ctl:join()), "bad_form")
  end)

  t.test("lobby: a load that fails is reported to the host", function()
    local ctl, h = make_ctl()
    ctl:act("go_join"); ctl.form.address = "h"
    ctl:join()
    h.fb.snap = { phase = "loading", role = "join", start_requested = true, manifest = { rev = 1, dlcs = {}, mods = {} },
      save = { name = "Missing" }, players = {} }
    h.now(1); ctl:step()
    t.eq(ctl.load_state, "failed")
    local failed
    for _, c in ipairs(h.fb.calls) do if c.name == "mod_status" and c.arg.errors[1] == "LOAD_FAILED" then failed = true end end
    t.truthy(failed)
  end)

  t.test("lobby: a join waits for the host's save, retries a failed download and loads the copy", function()
    local ctl, h = make_ctl({ installed = {} })
    h.fb.fetch_save = function() h.fb.calls[#h.fb.calls + 1] = { name = "fetch_save" }; return h.fb.snap end
    ctl:act("go_join"); ctl.form.address = "h"
    ctl:join()
    local man = { rev = 1, dlcs = {}, mods = {} }
    h.fb.snap = { phase = "lobby", role = "join", manifest = man, players = { { name = "Host", ready = true }, { name = "Me", self = true } },
      save = { name = "Alpha", match = "mismatch", transfer = { state = "receiving", received = 25, total = 100 } } }
    h.now(1); ctl:step()
    t.eq(ctl.diff.ready, true)
    t.eq(ctl:can_ready(), false) -- a differing save would desync
    local vm = M.view.build(ctl)
    local seen
    for _, l in ipairs(vm.lines) do if l.text:find("Downloading the host's save: 25%", 1, true) then seen = true end end
    t.truthy(seen, "progress line")
    t.eq(M.ui_model.session_summary(h.fb.snap).save_warn, "downloading the host's save")

    h.fb.snap.save.transfer = { state = "failed", received = 0, total = 100, error = "timeout" }
    h.now(2); ctl:step()
    vm = M.view.build(ctl)
    local retry
    for _, b in ipairs(vm.buttons) do if b.id == "fetch_save" then retry = b end end
    t.truthy(retry, "retry button")
    ctl:act("fetch_save")
    t.eq(h.fb.calls[#h.fb.calls].name, "fetch_save")

    -- the copy is stored next to the player's own "Alpha" and loaded by its own name
    h.env.saves.find = function(name) if name == "Alpha (mf3)" then return { ref = "copy" } end end
    h.fb.snap.save = { name = "Alpha", match = "match", stored = "Alpha (mf3)", transfer = { state = "done", received = 100, total = 100 } }
    h.now(3); ctl:step()
    t.eq(ctl:can_ready(), true)
    vm = M.view.build(ctl)
    seen = nil
    for _, l in ipairs(vm.lines) do if l.text == "Downloaded as: Alpha (mf3)" then seen = true end end
    t.truthy(seen, "stored name line")
    h.fb.snap.phase, h.fb.snap.start_requested = "loading", true
    h.now(4); ctl:step()
    t.eq(ctl.load_state, "begun")
  end)

  t.test("lobby: the host removes a player, the removed join is told why", function()
    local ctl, h = make_ctl()
    h.fb.kick = function(_, id) h.fb.calls[#h.fb.calls + 1] = { name = "kick", arg = id }; return h.fb.snap end
    ctl:act("go_host"); ctl:act("select_save", 1)
    t.truthy(ctl:host())
    h.fb.snap = { phase = "lobby", role = "host", players = { { name = "Me", self = true }, { name = "Bob", id = 3 } } }
    h.now(1); ctl:step()
    local vm = M.view.build(ctl)
    local kick
    for _, b in ipairs(vm.buttons) do if b.id == "kick" then kick = b end end
    t.truthy(kick, "remove button")
    t.eq(kick.label, "Remove Bob")
    t.eq(kick.arg, 3)
    ctl:act("kick", kick.arg)
    t.eq(h.fb.calls[#h.fb.calls].name, "kick")
    t.eq(h.fb.calls[#h.fb.calls].arg, 3)
    h.fb.snap.start_requested = true
    t.eq(ctl:can_kick(), false)
    t.eq(select(2, ctl:kick(3)), "not_allowed")

    local jc, jh = make_ctl()
    jc:act("go_join"); jc.form.address = "h"
    jc:join()
    jh.fb.snap = { phase = "closed", role = "join", error = { code = "disconnected", detail = "KICKED kicked by the host" }, players = {} }
    jh.now(1); jc:step()
    t.eq(jc.page, "home")
    t.eq(jc.message, "The host removed you from the lobby.")
  end)

  t.test("lobby: the host changes the save in the open lobby", function()
    local ctl, h = make_ctl()
    h.fb.change_save = function(_, arg) h.fb.calls[#h.fb.calls + 1] = { name = "change_save", arg = arg }; return h.fb.snap end
    ctl:act("go_host"); ctl:act("select_save", 1)
    t.truthy(ctl:host())
    h.fb.snap = { phase = "lobby", role = "host", save = { name = "Alpha" },
      players = { { name = "Me", self = true }, { name = "Bob", id = 3, ready = true } } }
    h.now(1); ctl:step()
    local function button(vm, id) for _, b in ipairs(vm.buttons) do if b.id == id then return b end end end
    t.truthy(button(M.view.build(ctl), "change_save"), "change button")
    ctl:act("change_save")
    t.eq(ctl.page, "host")
    t.eq(ctl.in_session, true)
    local vm = M.view.build(ctl)
    t.eq(vm.title, "Change the save")
    t.eq(button(vm, "host").label, "Use this save")
    -- back keeps the lobby and its save
    ctl:act("back")
    t.eq(ctl.page, "lobby")
    t.eq(ctl.in_session, true)
    ctl:act("change_save"); ctl:act("select_save", 1)
    t.truthy(ctl:host())
    local call = h.fb.calls[#h.fb.calls]
    t.eq(call.name, "change_save")
    t.eq(call.arg.save.name, "Alpha")
    t.eq(call.arg.manifest.mods[1].mod_id, "hub_1")
    t.eq(ctl.page, "lobby")
    -- the bridge checks the save, then reports a refusal
    h.fb.snap.save = { name = "Alpha", changing = true }
    h.now(2); ctl:step()
    vm = M.view.build(ctl)
    t.eq(button(vm, "start").enabled, false)
    t.eq(button(vm, "change_save").enabled, false)
    local seen
    for _, l in ipairs(vm.lines) do if l.text == "Checking the selected save..." then seen = true end end
    t.truthy(seen, "checking line")
    h.fb.snap.save = { name = "Alpha", change_error = { code = "save_unreadable", detail = "Beta" } }
    h.now(3); ctl:step()
    seen = nil
    for _, l in ipairs(M.view.build(ctl).lines) do
      if l.text == "The save could not be changed (save_unreadable: Beta)." then seen = l.tone end
    end
    t.eq(seen, "error")
    -- the load uses the save the bridge kept, not the last one picked
    h.fb.snap = { phase = "loading", role = "host", start_requested = true, save = { name = "Alpha" },
      manifest = { rev = 1, mods = {}, dlcs = {} }, players = { { name = "Me", self = true }, { name = "Bob" } } }
    h.now(4); ctl:step()
    t.eq(ctl.load_state, "begun")
    t.eq(ctl:can_change_save(), false)
  end)

  t.test("lobby: a join reports again when the host selects another save", function()
    local ctl, h = make_ctl({ installed = { dlc_a = {}, b_1 = {} } })
    ctl:act("go_join"); ctl.form.address = "h"
    t.truthy(ctl:join())
    local man = { rev = 1, mp_self = { content_hash = "mphash" }, dlcs = { "dlc_a" }, mods = { { mod_id = "b_1", kind = "builtin" } } }
    h.fb.snap = { phase = "lobby", role = "join", manifest = man, save = { name = "Alpha", match = "match" },
      players = { { name = "Host" }, { name = "Me", self = true } } }
    h.now(1); ctl:step()
    local function count_status()
      local n = 0
      for _, c in ipairs(h.fb.calls) do if c.name == "mod_status" then n = n + 1 end end
      return n
    end
    t.eq(count_status(), 1)
    h.now(2); ctl:step()
    t.eq(count_status(), 1) -- unchanged
    h.fb.snap.manifest = { rev = 2, mp_self = man.mp_self, dlcs = man.dlcs, mods = man.mods }
    h.fb.snap.save = { name = "Beta", match = "match" }
    h.now(3); ctl:step()
    t.eq(count_status(), 2) -- the same result is reported again: the host cleared it
    t.eq(ctl.message, "The host selected another save.")
  end)

  t.test("lobby: a rebuilt menu picks the running session up again", function()
    local ctl, h = make_ctl()
    h.fb.snap = { phase = "lobby", role = "host", players = { { name = "Me", self = true } }, save = { name = "Alpha" } }
    ctl:step()
    t.eq(ctl.in_session, true)
    t.eq(ctl.page, "none")
    t.eq(M.view.build(ctl).card.subtitle, "In lobby (1 players)")
    ctl:act("open")
    t.eq(ctl.page, "lobby")
    t.eq(ctl:can_start(), false)
  end)

  t.test("lobby: unknown actions are refused", function()
    local ctl = make_ctl()
    t.eq(select(2, ctl:act("nonsense")), "unknown_action")
  end)

  -- view ---------------------------------------------------------------------------------------
  t.test("view: every page builds from a fresh controller", function()
    local ctl = make_ctl()
    for _, page in ipairs({ "none", "home", "host", "join", "options", "lobby", "loading" }) do
      ctl.page = page
      local vm = M.view.build(ctl)
      t.eq(vm.page, page)
      t.truthy(vm.card.subtitle)
    end
  end)

  t.test("view: card subtitle follows the bridge phase", function()
    t.eq(M.view.card_subtitle({ phase = "lobby", players = { {}, {} } }), "In lobby (2 players)")
    t.eq(M.view.card_subtitle(nil), "Host or join a session")
    t.eq(M.view.card_subtitle({ phase = "loading" }), "Loading the world")
    t.eq(M.view.card_subtitle(nil, "x"), "Bridge unavailable")
  end)

  -- page / install -----------------------------------------------------------------------------
  local function fake_ui()
    local ui = { made = {} }
    local function mk(kind)
      return function(a)
        local n = { kind = kind, a = a }
        ui.made[#ui.made + 1] = n
        return n
      end
    end
    for _, k in ipairs({ "floating", "card_button", "panel", "text", "button", "text_field", "list_item", "banner" }) do ui[k] = mk(k) end
    return ui
  end

  local function page_env(over)
    over = over or {}
    local env = { ui = fake_ui(), view = M.view }
    env.react = { recipeReplace = {}, originalRecipeFn = {} }
    env.detail = { ids = 0 }
    env.detail.makeRecipeId = function(name)
      env.detail.ids = env.detail.ids + 1
      env.react.originalRecipeFn[env.detail.ids] = function() return { orig = name } end
      return env.detail.ids
    end
    if over.no_detail then env.detail = nil end
    return env
  end

  t.test("page: MainPage and ProgressPage are replaced when the game registers them, others are not", function()
    local ctl = make_ctl()
    local env = page_env()
    local rep = M.page.install(env, ctl)
    t.eq(rep.ok, true)
    local main = env.detail.makeRecipeId("MainPage")
    env.detail.makeRecipeId("OtherPage")
    local prog = env.detail.makeRecipeId("ProgressPage")
    t.truthy(env.react.recipeReplace[main])
    t.eq(env.react.recipeReplace[2], nil)
    t.truthy(env.react.recipeReplace[prog])
    t.deep_eq(rep.installed, { "MainPage", "ProgressPage" })
    rep.uninstall()
  end)

  -- [GAME] probe M4: makeRecipeId is a table in the menu state; game functions may be callable tables
  local function callable_table(fn)
    return setmetatable({}, { __call = function(_, ...) return fn(...) end })
  end

  t.test("page: makeRecipeId and the original recipes may be callable tables", function()
    local ctl = make_ctl()
    local env = page_env()
    local plain = env.detail.makeRecipeId
    env.detail.makeRecipeId = callable_table(function(name)
      local id = plain(name)
      env.react.originalRecipeFn[id] = callable_table(function() return { orig = name } end)
      return id
    end)
    local rep = M.page.install(env, ctl)
    t.eq(rep.ok, true)
    local main = env.detail.makeRecipeId("MainPage")
    t.truthy(env.react.recipeReplace[main])
    local tree = env.react.recipeReplace[main]()
    t.eq(tree.kind, "floating")
    t.deep_eq(tree.a[1].node, { orig = "MainPage" })
    rep.uninstall()
    t.eq(type(env.detail.makeRecipeId), "table")
  end)

  t.test("page: a protected makeRecipeId that fails when called is restored and its error stands", function()
    local ctl = make_ctl()
    local env = page_env()
    local logs = {}
    env.log = function(m) logs[#logs + 1] = m end
    local broken = setmetatable({}, { __metatable = "locked" })
    env.detail.makeRecipeId = broken
    local rep = M.page.install(env, ctl)
    t.eq(rep.ok, true)
    local ok, err = pcall(env.detail.makeRecipeId, "MainPage")
    t.eq(ok, false)
    t.truthy(tostring(err):find("attempt to call", 1, true))
    t.eq(rawequal(env.detail.makeRecipeId, broken), true, "the game's value is back")
    t.truthy(logs[#logs] and logs[#logs]:find("wrapper removed", 1, true))
  end)

  t.test("page: a makeRecipeId that is not a function, table or userdata is reported, nothing is installed", function()
    local ctl = make_ctl()
    local env = page_env()
    env.detail.makeRecipeId = 42
    local rep = M.page.install(env, ctl)
    t.eq(rep.ok, false)
    t.eq(rep.reason, "makeRecipeId_not_callable")
    t.eq(rep.info, "number")
    t.eq(M.page.describe(setmetatable({}, { __metatable = "locked" })), "table mt=protected:string")
    t.eq(M.page.describe(setmetatable({}, { __index = {} })), "table mt={__index}")
    t.eq(M.page.describe({}), "table mt=none")
    t.eq(M.page.describe(7), "number")
    env.detail.makeRecipeId = nil
    t.eq(M.page.install(env, ctl).reason, "no_makeRecipeId")
    t.eq(M.page.callable(print), true)
    t.eq(M.page.callable(42), false)
  end)

  t.test("layout: the right half of the New game card from the game's sizes, and its alignment", function()
    local L = M.layout
    local p = L.right_half_of_new_game()
    -- measured on build 40444 (D-146): the grid is 1197 wide and centred (left edge 361.5), the card 794x314,
    -- one half 391 wide; the box takes the right half and the 12 unit gap strip in front of it
    t.eq(p.w, 403)
    t.eq(p.h, 314)
    t.eq(p.gap, 12)
    t.eq(p.x, 361.5 + 391)
    t.eq(p.y, 378)
    local h, v = L.alignment(p)
    t.truthy(h > 0.4 and h < 0.6, "the right half of the card lies near the middle of the screen")
    t.truthy(v > 0 and v < 0.5)
    -- the logo height only moves the card vertically
    local q = L.right_half_of_new_game({ logo_h = L.LOGO_H + 100 })
    t.eq(q.x, p.x)
    t.eq(q.y - p.y, 50)  -- half of the extra 100
    -- bad numbers fall back to the defaults, an oversized child is clamped
    t.eq(L.right_half_of_new_game({ logo_h = "x", card_w = 0 / 0 }).w, 403)
    t.deep_eq({ L.alignment({ x = 5000, y = -5, w = 100, h = 100 }) }, { 1, 0 })
    t.truthy(L.describe(p):find("x=752 y=378 w=403 h=314", 1, true), L.describe(p))
  end)

  t.test("page: with the layout module the card covers the right half of the New game card", function()
    local ctl = make_ctl()
    local env = page_env()
    env.layout = M.layout
    M.page.install(env, ctl)
    local id = env.detail.makeRecipeId("MainPage")
    local tree = env.react.recipeReplace[id]()
    local part, card = tree.a[2], tree.a[2].node
    t.deep_eq(card.a.size, { 403, 314 })
    t.eq(card.a.gap, 12)
    local h, v = M.layout.alignment(M.layout.right_half_of_new_game())
    t.eq(part.anchor[1], h)
    t.eq(part.anchor[2], v)
    -- a broken layout module leaves the card at the bottom centre
    local env2 = page_env()
    env2.layout = { right_half_of_new_game = function() error("broken") end, alignment = function() end }
    M.page.install(env2, make_ctl())
    local id2 = env2.detail.makeRecipeId("MainPage")
    t.deep_eq(env2.react.recipeReplace[id2]().a[2].anchor, { 0.5, 0.95 })
  end)

  t.test("page: a table makeRecipeId with a hidden metatable is accepted and its shape is logged", function()
    -- the game calls makeRecipeId itself (main_page.tl), so the wrapper accepts it whatever getmetatable shows
    local ctl = make_ctl()
    local env = page_env()
    local orig = env.detail.makeRecipeId
    local logged = {}
    env.log = function(line) logged[#logged + 1] = line end
    env.detail.makeRecipeId = setmetatable({}, { __metatable = "locked", __call = function(_, name) return orig(name) end })
    local rep = M.page.install(env, ctl)
    t.eq(rep.ok, true)
    t.eq(rep.make_shape, "hidden")
    local found = false
    for _, line in ipairs(logged) do if line == "page makeRecipeId shape=hidden" then found = true end end
    t.eq(found, true)
    local id = env.detail.makeRecipeId("MainPage")
    t.eq(type(env.react.recipeReplace[id]), "function")
    rep.uninstall()
    t.eq(M.page.call_shape(print), "function")
    t.eq(M.page.call_shape(setmetatable({}, { __call = function() end })), "__call")
    t.eq(M.page.call_shape(setmetatable({}, {})), "no_call")
    t.eq(M.page.call_shape({}), "no_metatable")
    t.eq(M.page.call_shape(42), "not_callable")
    t.eq(M.page.game_callable({}), true)
    t.eq(M.page.game_callable("x"), false)
  end)

  t.test("page: the card floats over the original page, a click opens the lobby page", function()
    local ctl = make_ctl()
    local env = page_env()
    M.page.install(env, ctl)
    local id = env.detail.makeRecipeId("MainPage")
    local tree = env.react.recipeReplace[id]()
    t.eq(tree.kind, "floating")
    t.deep_eq(tree.a[1].node, { orig = "MainPage" })
    t.eq(tree.a[2].node.kind, "card_button")
    t.eq(tree.a[2].node.a.title, "Multiplayer")
    tree.a[2].node.a.onClick()
    t.eq(ctl.page, "home")
    local tree2 = env.react.recipeReplace[id]()
    t.eq(tree2.a[1].node.kind, "panel")
    t.eq(tree2.a[1].node.a.title, "Multiplayer")
  end)

  t.test("page: text fields and buttons are wired to the controller", function()
    local ctl = make_ctl()
    local env = page_env()
    M.page.install(env, ctl)
    local id = env.detail.makeRecipeId("MainPage")
    ctl.page = "join"
    local tree = env.react.recipeReplace[id]()
    local fields, buttons = {}, {}
    for _, c in ipairs(tree.a[1].node.a.children) do
      if c.kind == "text_field" then fields[c.a.label] = c end
      if c.kind == "button" then buttons[c.a.label] = c end
    end
    fields["Host address"].a.onChange("1.2.3.4")
    t.eq(ctl.form.address, "1.2.3.4")
    buttons["Back"].a.onClick()
    t.eq(ctl.page, "home")
  end)

  t.test("page: any failure returns the original page (fail closed)", function()
    local ctl = make_ctl()
    local env = page_env()
    local logged
    env.log = function(m) logged = m end
    M.page.install(env, ctl)
    local id = env.detail.makeRecipeId("MainPage")
    env.ui.card_button = function() error("ui broke") end
    local tree = env.react.recipeReplace[id]()
    t.deep_eq(tree, { orig = "MainPage" })
    t.truthy(logged:find("ui broke", 1, true))
    env.react.originalRecipeFn[id] = nil
    t.eq(env.react.recipeReplace[id](), nil)
  end)

  t.test("page: ProgressPage is untouched outside a session and gets a banner during one", function()
    local ctl = make_ctl()
    local env = page_env()
    M.page.install(env, ctl)
    env.detail.makeRecipeId("MainPage")
    local prog = env.detail.makeRecipeId("ProgressPage")
    t.deep_eq(env.react.recipeReplace[prog](), { orig = "ProgressPage" })
    local fb = ctl.deps.bridge
    fb.snap = { phase = "loading", role = "join", players = {} }
    ctl.snapshot = fb.snap
    ctl.in_session, ctl.page = true, "loading"
    local tree = env.react.recipeReplace[prog]()
    t.eq(tree.kind, "floating")
    t.eq(tree.a[2].node.kind, "banner")
  end)

  t.test("page: the step callback goes through use_step when the game provides it", function()
    local ctl = make_ctl()
    local env = page_env()
    local registered
    env.use_step = function(fn) registered = fn end
    M.page.install(env, ctl)
    local id = env.detail.makeRecipeId("MainPage")
    env.react.recipeReplace[id]()
    t.eq(type(registered), "function")
  end)

  t.test("page: install reports missing pieces and changes nothing", function()
    local ctl = make_ctl()
    t.eq(M.page.install({ react = { recipeReplace = {} }, ui = {} }, ctl).reason, "no_makeRecipeId")
    t.eq(M.page.install({ detail = { makeRecipeId = print }, react = {}, ui = {} }, ctl).reason, "no_recipeReplace")
    t.eq(M.page.install({ detail = { makeRecipeId = print }, react = { recipeReplace = {} } }, ctl).reason, "no_ui_adapter")
    local ro = setmetatable({}, { __index = { makeRecipeId = print }, __newindex = function() error("ro") end })
    t.eq(M.page.install({ detail = ro, react = { recipeReplace = {} }, ui = {} }, ctl).reason, "makeRecipeId_readonly")
  end)

  -- entry --------------------------------------------------------------------------------------
  local function entry_env(over)
    local env = page_env()
    env.load = load_module
    env.transport = function() return ipc.encode_reply({ phase = "idle" }) end
    env.app = { findAllSavegames = function() return {} end, SaveGameNamespace = { getSavegame = function() return "NS" end } }
    env.api = {}
    env.clock = function() return 0 end
    for k, v in pairs(over or {}) do env[k] = v end
    return env
  end
  local entry = assert(loadfile(DIR .. "mf3_menu.lua"))()

  t.test("entry: a complete environment installs and returns the controller", function()
    local env = entry_env()
    local rep = entry.install(env)
    t.eq(rep.ok, true)
    t.eq(rep.stage, "done")
    t.truthy(rep.controller)
    local id = env.detail.makeRecipeId("MainPage")
    t.truthy(env.react.recipeReplace[id])
  end)

  t.test("entry: the compatibility list is wired; a broken list does not stop the tile", function()
    local rep = entry.install(entry_env({ game_build = 40444, mp_version = "0.2" }))
    t.eq(rep.ok, true)
    t.truthy(rep.controller.deps.compat)
    t.eq(rep.controller.deps.game_build, 40444)
    t.eq(rep.controller.deps.mp_version, "0.2")
    t.eq(rep.compat_reason, nil)
    local bad = entry.install(entry_env({ load = function(n)
      if n == "mf3_menu_compat_data" then return { schema = 99 } end
      return load_module(n)
    end }))
    t.eq(bad.ok, true)
    t.eq(bad.compat_reason, "bad_data")
    t.eq(bad.controller.deps.compat, nil)
    t.eq(bad.controller:compat_report(), nil)
  end)

  t.test("entry: without a bridge or a ui adapter nothing is installed", function()
    local env = entry_env({ transport = false })
    local rep = entry.install(env)
    t.eq(rep.ok, false)
    t.eq(rep.reason, "no_bridge")
    t.eq(env.detail.makeRecipeId, env.detail.makeRecipeId)
    local env2 = entry_env({ ui = false })
    t.eq(entry.install(env2).reason, "no_ui_adapter")
    -- without an adapter the game binding is used; outside the game it finds no module loader
    local env4 = entry_env()
    env4.ui = nil
    local rep4 = entry.install(env4)
    -- the adapter's reason is folded into `reason`, which is the field the menu prefix logs
    t.eq(rep4.reason, "no_ui_adapter:no_ug_require")
    t.eq(rep4.ui_reason, "no_ug_require")
    local env3 = entry_env({ app = false })
    t.eq(entry.install(env3).reason, "no_app_api")
    t.eq(entry.install(nil).reason, "no_loader")
  end)

  t.test("entry: a module that fails to load is reported, not thrown", function()
    local env = entry_env({ load = function(n) if n == "mf3_menu_lobby" then error("syntax") end return load_module(n) end })
    local rep = entry.install(env)
    t.eq(rep.ok, false)
    t.eq(rep.stage, "load_lobby")
    t.truthy(rep.reason:find("syntax", 1, true))
  end)

  -- test runner automation (mf3_menu_auto, D-144) ---------------------------------------------------
  local function with_vars(vars, over)
    local lines = {}
    local env = entry_env(over)
    env.getenv = function(name) return vars[name] end
    env.log = function(m) lines[#lines + 1] = m end
    return env, lines
  end
  local function has(lines, text)
    for _, l in ipairs(lines) do if l:find(text, 1, true) then return true end end
    return false
  end

  t.test("entry: a player's game (no automation variables) loads no automation", function()
    local env, lines = with_vars({})
    local loaded = {}
    local base = env.load
    env.load = function(n) loaded[#loaded + 1] = n return base(n) end
    local rep = entry.install(env)
    t.eq(rep.ok, true)
    t.eq(rep.auto, nil)
    t.eq(rep.autoplay, nil)
    for _, n in ipairs(loaded) do t.truthy(n ~= "mf3_menu_auto", "mf3_menu_auto is not loaded") end
    t.eq(has(lines, "MF3MENUAUTO"), false)
    t.truthy(has(lines, "tile layout: right half of the New game card"), "the layout numbers are logged")
  end)

  t.test("entry: MF3_AUTO_MENU_PROBES=diag logs the probe lines and still installs the tile", function()
    local env, lines = with_vars({ MF3_AUTO_MENU_PROBES = "diag" })
    local rep = entry.install(env)
    t.eq(rep.ok, true)
    t.truthy(has(lines, "MF3MENUAUTO start probes=diag"))
    t.truthy(has(lines, "MF3MENUAUTO ui resolve="))
  end)

  t.test("entry: an M5 run replaces the tile (both replace MainPage) and says why", function()
    local env, lines = with_vars({ MF3_AUTO_MENU_PROBES = "m5" })
    local rep = entry.install(env)
    t.eq(rep.ok, false)
    t.eq(rep.reason, "auto_m5")
    t.truthy(has(lines, "MF3MENUAUTO start probes=m5"))
    t.eq(next(env.react.recipeReplace), nil, "no MainPage replacement installed")
  end)

  t.test("entry: a lobby role attaches the autoplay to the controller's step", function()
    local env, lines = with_vars({ MF3_AUTO_MENU_LOBBY = "host", MF3_AUTO_MENU_SAVE = "Alpha", MF3_AUTO_MENU_TIMEOUT = "5" })
    local rep = entry.install(env)
    t.eq(rep.ok, true)
    t.truthy(rep.autoplay)
    t.truthy(has(lines, "MF3MENUAUTO start probes=- lobby=host"))
    rep.controller:step()
    t.truthy(has(lines, "MF3MENUAUTO lobby stage="), "the first step starts the script")
  end)

  t.test("entry: without an await_info of the environment the controller's step polls the save info", function()
    local env = entry_env()
    local rep = entry.install(env)
    t.eq(rep.ok, true)
    -- a step of the controller still works with the awaiter wrapper around it
    t.truthy(pcall(function() rep.controller:step() end))
  end)
end
