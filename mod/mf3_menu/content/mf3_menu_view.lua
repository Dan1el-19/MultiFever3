-- mf3_menu_view: pure view model of the Multiplayer tile. Takes the lobby controller and returns a plain
-- table the page renders; no game calls, so every screen is testable (menu_tile.md §4.2).
-- Texts are English at first (font coverage of the game's UI font is unknown, D-81).

local M = {}

local MOD_STATE_TEXT = {
  MATCH = "OK", DLC_OK = "OK", PENDING = "checking", MISSING_MODHUB = "missing (Mod Hub)",
  MISSING_DLC = "DLC missing", MISSING_BUILTIN = "missing", HASH_MISMATCH = "differs from host",
  HOST_OUTDATED_MOD = "host's version is older", STAGING_OVERRIDE = "overridden by a local copy",
  MP_MOD_MISMATCH = "different MultiFever3 version", LOCAL_UNSUPPORTED = "local mod (unsupported)",
}

function M.card_subtitle(snap, bridge_error)
  if bridge_error then return "Bridge unavailable" end
  if not snap then return "Host or join a session" end
  local n = #(snap.players or {})
  if snap.phase == "hosting" then return "Hosting, waiting for players" end
  if snap.phase == "connecting" then return "Connecting..." end
  if snap.phase == "lobby" then return "In lobby (" .. n .. " players)" end
  if snap.phase == "loading" then return "Loading the world" end
  if snap.phase == "started" then return "Session running" end
  return "Host or join a session"
end

local function btn(id, label, enabled, arg)
  return { id = id, label = label, enabled = enabled ~= false, arg = arg }
end

-- kit = { model = mf3_menu_ui_model, theme = mf3_menu_ui_theme } (optional): adds the data of the UI
-- kit components (vm.session, vm.player_rows, vm.mod_summary); without it the view is as before.
local function kit_data(c, vm, kit, with_mods)
  if not kit then return end
  vm.session = kit.model.session_summary(c.snapshot, c.bridge_error)
  vm.player_rows = kit.model.player_rows(kit.theme, c.snapshot and c.snapshot.players, c.snapshot and c.snapshot.phase)
  if with_mods and c.snapshot and c.snapshot.role == "join" then
    vm.mod_summary = kit.model.mod_summary(c.diff, c.download_summary)
  end
end

-- Detected mods (D-110). `c` may lack the controller methods (older stubs): everything degrades to nothing.
local function compat_report(c)
  if type(c.compat_report) ~= "function" then return nil end
  local ok, rep = pcall(c.compat_report, c)
  return ok and rep or nil
end

-- Error line when another multiplayer mod is installed or in the save (unsupported combination).
local function multiplayer_line(c, vm)
  if type(c.multiplayer_names) ~= "function" then return end
  local ok, names = pcall(c.multiplayer_names, c)
  if ok and type(names) == "string" and names ~= "" then
    local text = c.deps.compat and c.deps.compat.message("MULTIPLAYER_MODS", names) or ("Other multiplayer mods detected: " .. names)
    vm.lines[#vm.lines + 1] = { text = text, tone = "error" }
  end
end

local STATUS_LABEL = { compatible = "compatible", untested = "untested", broken = "broken" }

local function compat_page(c, vm, kit)
  vm.title = "Detected mods"
  local rep = compat_report(c)
  if not rep then
    vm.lines[#vm.lines + 1] = { text = "The compatibility list is unavailable.", tone = "error" }
    vm.buttons[#vm.buttons + 1] = btn("back", "Back")
    return
  end
  multiplayer_line(c, vm)
  if kit then vm.compat_view = kit.model.compat_view(kit.theme, rep) end
  -- plain rendering (also the fallback without the kit)
  for _, r in ipairs(rep.rows) do
    local detail = r.issue ~= nil and r.issue ~= "" and (" - " .. r.issue) or ((r.status ~= "compatible" and r.text) and (" - " .. r.text) or "")
    vm.mods[#vm.mods + 1] = {
      id = r.mod_id, name = r.name, state = "COMPAT_" .. r.status, tone = r.status == "compatible" and "ok" or (r.status == "broken" and "error" or "warn"),
      text = STATUS_LABEL[r.status] .. detail,
    }
  end
  if #rep.rows == 0 then
    vm.lines[#vm.lines + 1] = {
      text = rep.has_manifest and "The save has no mods that need a status." or "Select a save (host) or join a game to see its mods.",
      tone = "normal",
    }
  elseif not vm.compat_view then
    vm.lines[#vm.lines + 1] = { text = rep.text, tone = rep.tone } -- the kit list carries its own summary
  end
  local h = rep.hidden
  if h.builtin + h.mf3 + h.dlc > 0 then
    vm.lines[#vm.lines + 1] = { text = ("Not listed: %d built-in, %d MultiFever3, %d DLC"):format(h.builtin, h.mf3, h.dlc), tone = "normal" }
  end
  vm.lines[#vm.lines + 1] = { text = "Statuses come from the compatibility list; untested does not mean broken.", tone = "normal" }
  vm.buttons[#vm.buttons + 1] = btn("back", "Back")
end

local function lobby_page(c, vm, kit)
  local snap = c.snapshot or {}
  vm.title = snap.role == "host" and "Lobby (host)" or "Lobby"
  for _, p in ipairs(snap.players or {}) do
    vm.players[#vm.players + 1] = {
      name = p.name or "?", ready = p.ready == true, loaded = p.loaded == true, self = p.self == true,
      ping_ms = p.ping_ms,
    }
  end
  kit_data(c, vm, kit, true)
  if snap.save then
    vm.lines[#vm.lines + 1] = { text = "Save: " .. tostring(snap.save.name or "?"), tone = "normal" }
    local t = type(snap.save.transfer) == "table" and snap.save.transfer or nil
    if t and (t.state == "requested" or t.state == "receiving") then
      local pct = (t.total or 0) > 0 and math.floor((t.received or 0) * 100 / t.total) or 0
      vm.lines[#vm.lines + 1] = { text = "Downloading the host's save: " .. pct .. "%", tone = "normal" }
    elseif t and t.state == "failed" then
      vm.lines[#vm.lines + 1] = { text = "The host's save could not be downloaded (" .. tostring(t.error or "?") .. ").", tone = "error" }
      vm.buttons[#vm.buttons + 1] = btn("fetch_save", "Download the save again")
    elseif snap.save.match == "mismatch" then
      vm.lines[#vm.lines + 1] = { text = "Your copy of the save differs from the host's.", tone = "error" }
    end
    if snap.save.stored and snap.save.match == "match" then
      vm.lines[#vm.lines + 1] = { text = "Downloaded as: " .. tostring(snap.save.stored), tone = "normal" }
    end
    if snap.save.changing then
      vm.lines[#vm.lines + 1] = { text = "Checking the selected save...", tone = "normal" }
    elseif type(snap.save.change_error) == "table" then
      local e = snap.save.change_error
      vm.lines[#vm.lines + 1] = {
        text = "The save could not be changed (" .. tostring(e.code) .. (e.detail and (": " .. tostring(e.detail)) or "") .. ").",
        tone = "error",
      }
    end
  end
  if c.diff then
    for _, e in ipairs(c.diff.entries) do
      local st = c.download_summary and c.download_summary.items[e.mod_id]
      local text = MOD_STATE_TEXT[e.state] or e.state
      if st and st.state ~= "visible" then text = "download: " .. st.state end
      vm.mods[#vm.mods + 1] = { id = e.mod_id, name = e.name ~= "" and e.name or e.mod_id, state = e.state, text = text }
    end
    local codes = {}
    for _, e in ipairs(c.diff.errors) do codes[e.code] = e.mod_id or true end
    for code, arg in pairs(codes) do
      vm.lines[#vm.lines + 1] = { text = c.deps.modcheck.message(code, type(arg) == "string" and arg or nil), tone = "error" }
    end
    if c.download_summary and c.download_summary.state == "restart_required" then
      vm.lines[#vm.lines + 1] = { text = c.deps.modcheck.message("RESTART_REQUIRED"), tone = "error" }
    end
  elseif snap.role == "join" then
    vm.lines[#vm.lines + 1] = { text = "Waiting for the host's mod list...", tone = "normal" }
  end
  multiplayer_line(c, vm)
  local crep = compat_report(c)
  if crep and crep.total > 0 then vm.lines[#vm.lines + 1] = { text = crep.text, tone = crep.tone } end
  if c.deps.compat then vm.buttons[#vm.buttons + 1] = btn("go_mods", "Detected mods") end
  if snap.role == "join" then
    local missing = c.diff and #c.diff.downloadable or 0
    if missing > 0 and not c.allow_downloads then
      vm.buttons[#vm.buttons + 1] = btn("download", "Download " .. missing .. " missing mods")
    end
    local running = c.download_summary and c.download_summary.state == "running"
    if c.diff and not c.diff.ready and not c.diff.pending and not running then
      vm.buttons[#vm.buttons + 1] = btn("recheck", "Check mods again")
    end
    if c:self_ready() then
      vm.buttons[#vm.buttons + 1] = btn("unready", "Not ready")
    else
      vm.buttons[#vm.buttons + 1] = btn("ready", "Ready", c:can_ready())
    end
  else
    vm.buttons[#vm.buttons + 1] = btn("start", "Start", c:can_start() and not (snap.save and snap.save.changing))
    if c.can_change_save and c:can_change_save() then
      vm.buttons[#vm.buttons + 1] = btn("change_save", "Change the save", not (snap.save and snap.save.changing))
    end
    if c.can_kick and c:can_kick() then
      for _, p in ipairs(snap.players or {}) do
        if not p.self and type(p.id) == "number" then
          vm.buttons[#vm.buttons + 1] = btn("kick", "Remove " .. tostring(p.name or "?"), true, p.id)
        end
      end
    end
  end
  vm.buttons[#vm.buttons + 1] = btn("leave", "Leave")
end

-- Returns { page, card, title, lines, buttons, fields, saves, mods, players, message, gate }, plus
-- { session, player_rows, mod_summary } on the lobby and loading pages when `kit` is given.
function M.build(c, kit)
  local vm = {
    page = c.page, card = { title = "Multiplayer", subtitle = M.card_subtitle(c.snapshot, c.bridge_error) },
    title = "", lines = {}, buttons = {}, fields = {}, saves = {}, mods = {}, players = {},
    message = c.message,
  }
  if c.page == "home" then
    vm.title = "Multiplayer"
    multiplayer_line(c, vm)
    vm.buttons = { btn("go_host", "Host a game"), btn("go_join", "Join a game"), btn("go_options", "Options"), btn("close", "Back") }
  elseif c.page == "host" then
    vm.title = "Host a game"
    vm.fields = {
      { name = "name", label = "Player name", value = c.form.name },
      { name = "port", label = "Port", value = tostring(c.form.port) },
    }
    for i, s in ipairs(c.saves) do vm.saves[i] = { index = i, name = s.name, selected = (c.selected == i) } end
    if #c.saves == 0 then vm.lines[#vm.lines + 1] = { text = "No savegames found.", tone = "normal" } end
    local chk = c.host_check
    if chk and chk.pending then
      vm.lines[#vm.lines + 1] = { text = "Reading the save...", tone = "normal" }
    elseif chk and not chk.ok then
      if chk.code == "HOST_UNSUPPORTED_LOCAL_MOD" then
        local ids = {}
        for i, b in ipairs(chk.blocked or {}) do ids[i] = b.mod_id end
        vm.lines[#vm.lines + 1] = { text = c.deps.modcheck.message(chk.code, table.concat(ids, ", ")), tone = "error" }
      else
        vm.lines[#vm.lines + 1] = { text = "Cannot host this save: " .. tostring(chk.code), tone = "error" }
      end
    elseif chk and chk.ok then
      vm.lines[#vm.lines + 1] = { text = #chk.manifest.mods .. " mods, " .. #chk.manifest.dlcs .. " DLCs", tone = "normal" }
    end
    multiplayer_line(c, vm)
    if c.changing_save then
      vm.title = "Change the save"
      vm.buttons = { btn("host", "Use this save", c:can_host()), btn("back", "Back to the lobby") }
    else
      vm.buttons = { btn("host", "Open lobby", c:can_host()), btn("back", "Back") }
    end
    if c.deps.compat and chk and chk.ok then table.insert(vm.buttons, 2, btn("go_mods", "Detected mods")) end
  elseif c.page == "join" then
    vm.title = "Join a game"
    vm.fields = {
      { name = "name", label = "Player name", value = c.form.name },
      { name = "address", label = "Host address", value = c.form.address },
      { name = "port", label = "Port", value = tostring(c.form.port) },
    }
    multiplayer_line(c, vm)
    vm.buttons = { btn("join", "Connect"), btn("back", "Back") }
  elseif c.page == "options" then
    vm.title = "Options"
    vm.lines = {
      { text = "Show autosaves: " .. (c.options.show_auto and "yes" or "no"), tone = "normal" },
      { text = "Autosave in session: " .. (c.options.autosave and "on" or "off"), tone = "normal" },
      { text = "Automatic resync: " .. (c.options.auto_resync and "on" or "off"), tone = "normal" },
    }
    vm.buttons = {
      btn("toggle_show_auto", "Toggle autosaves in the list"), btn("toggle_autosave", "Toggle session autosave"),
      btn("toggle_auto_resync", "Toggle automatic resync"), btn("back", "Back"),
    }
  elseif c.page == "lobby" then
    lobby_page(c, vm, kit)
  elseif c.page == "mods" then
    compat_page(c, vm, kit)
  elseif c.page == "loading" then
    vm.title = "Loading"
    kit_data(c, vm, kit, false)
    vm.gate = (c.snapshot and c.snapshot.session_start) and "open" or "closed"
    vm.lines[#vm.lines + 1] = {
      text = vm.gate == "open" and "Starting..." or "Waiting for all players to finish loading",
      tone = "normal",
    }
  end
  if c.bridge_error then
    vm.lines[#vm.lines + 1] = { text = "Lost contact with the multiplayer bridge (" .. tostring(c.bridge_error) .. ").", tone = "error" }
  end
  return vm
end

return M
