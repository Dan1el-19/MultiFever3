-- Tests for mod/mf3_resync/content/mf3_resync_core.lua (Lua 5.2).

local resync_core = require("mf3_resync.content.mf3_resync_core")

local function unwrap(raw)
  local len_s, body = raw:match("^__MF3_IPC_v1__:(%d+):(.*)$")
  if not len_s or tonumber(len_s) ~= #body then return nil end
  return body
end

local function make_world_api(world_entity, update_count, tick_count)
  return {
    type = { ComponentType = { GAME_TIME = 11 } },
    engine = {
      util = {
        getWorld = function() return world_entity end,
      },
      getComponent = function(ent, ctype)
        if ent == world_entity and ctype == 11 then
          return { updateCount = update_count, tickCount = tick_count }
        end
        return nil
      end,
    },
  }
end

return function(t)
  t.test("mf3_resync_core stays dormant when bridge IPC is absent", function()
    local drv = resync_core.new({
      transport = function() return nil end,
    })
    t.eq(drv.gui_update({}), false)
    t.eq(drv.gen, nil)
  end)

  t.test("mf3_resync_core executes app.saveGame and attaches world state proof", function()
    local sent = {}
    local queue = { "OK:1", "SAVE:5:mf3_resync_10_5", "OK" }
    local qi = 0
    local saved_cb = nil
    local saved_name = nil
    local fake_app = {
      saveGame = function(name, cb)
        saved_name = name
        saved_cb = cb
      end,
    }
    local fake_api = make_world_api(0, 4200, 4205)
    local drv = resync_core.new({
      transport = function(raw)
        local body = unwrap(raw)
        t.truthy(body ~= nil, "framed IPC required")
        sent[#sent + 1] = body
        qi = qi + 1
        return queue[qi]
      end,
    })

    t.eq(drv.gui_update(fake_app, fake_api), true)
    t.eq(saved_name, "mf3_resync_10_5")
    t.truthy(type(saved_cb) == "function", "callback passed to app.saveGame")
    saved_cb(nil)
    t.eq(sent[1], "resync.hello")
    t.eq(sent[2], "resync.poll:1")
    t.eq(sent[3], "resync.done:5:save:ok:0:4200:4205")

    -- Callback with error string reports save failure.
    queue = { "SAVE:6:mf3_resync_10_6", "OK" }
    qi = 0
    sent = {}
    fake_app.saveGame = function(_, cb) cb("disk:full") end
    t.eq(drv.gui_update(fake_app, fake_api), true)
    t.eq(sent[2], "resync.done:6:save:err:disk_full")
  end)

  t.test("mf3_resync_core reports the pre-save world state as save proof", function()
    local sent, logs = {}, {}
    local queue = { "OK:1", "SAVE:5:mf3_resync_10_5", "OK" }
    local qi = 0
    local clock = 100
    local api = {
      type = { ComponentType = { GAME_TIME = 11 } },
      engine = {
        util = { getWorld = function() return 7 end },
        getComponent = function()
          return { updateCount = clock, tickCount = clock + 1 }
        end,
      },
    }
    -- The simulation keeps running while the save is written: at callback time the counter
    -- is already ahead of the saved file.
    local fake_app = {
      saveGame = function(_, cb)
        clock = 150
        cb({ gamesave = true }, true, {})
      end,
    }
    local drv = resync_core.new({
      transport = function(raw)
        sent[#sent + 1] = unwrap(raw)
        qi = qi + 1
        return queue[qi]
      end,
      log = function(msg) logs[#logs + 1] = msg end,
    })
    drv.gui_update(fake_app, api)
    t.eq(sent[3], "resync.done:5:save:ok:7:100:101")
    local found = false
    for _, l in ipairs(logs) do
      if l:find("MF3RESYNC save cb tid=5", 1, true) and l:find(" u_before=100 u_after=150", 1, true) then
        found = true
      end
    end
    t.truthy(found, "save cb line carries u_before/u_after")
  end)

  t.test("mf3_resync_core falls back to the callback-time state without a pre-save read", function()
    local sent = {}
    local queue = { "OK:1", "SAVE:5:mf3_resync_10_5", "OK" }
    local qi = 0
    local world_live = false
    local api = {
      type = { ComponentType = { GAME_TIME = 11 } },
      engine = {
        util = { getWorld = function() return world_live and 3 or nil end },
        getComponent = function() return { updateCount = 42, tickCount = 43 } end,
      },
    }
    local fake_app = {
      saveGame = function(_, cb)
        world_live = true
        cb(nil, true, {})
      end,
    }
    local drv = resync_core.new({
      transport = function(raw)
        sent[#sent + 1] = unwrap(raw)
        qi = qi + 1
        return queue[qi]
      end,
    })
    drv.gui_update(fake_app, api)
    t.eq(sent[3], "resync.done:5:save:ok:3:42:43")
  end)

  t.test("mf3_resync_core logs what the save callback receives and the report result", function()
    local logs = {}
    local function run(cb_call, done_reply)
      logs = {}
      local queue = { "OK:1", "SAVE:5:mf3_resync_10_5", done_reply }
      local qi = 0
      local fake_app = { saveGame = function(_, cb) cb_call(cb) end }
      local drv = resync_core.new({
        transport = function()
          qi = qi + 1
          return queue[qi]
        end,
        log = function(msg) logs[#logs + 1] = msg end,
      })
      drv.gui_update(fake_app, make_world_api(0, 10, 11))
    end
    local function has(text)
      for _, l in ipairs(logs) do
        if l:find(text, 1, true) then return true end
      end
      return false
    end

    run(function(cb) cb() end, "OK")
    t.truthy(has("MF3RESYNC save cb tid=5 args=0"), "no-argument callback logged")
    t.truthy(has("MF3RESYNC save reported tid=5 ok=1 reply=OK"), "report result logged")

    run(function(cb) cb({ 1 }, true, "x") end, "OK")
    t.truthy(has("MF3RESYNC save cb tid=5 args=3 types=table,boolean,string flag=true"),
      "types and flag logged")
    t.truthy(has("MF3RESYNC save reported tid=5 ok=1 reply=OK"), "boolean flag true is success")

    -- In-game shape [GRA]: (GameSave userdata, boolean, table). Table keys are listed sorted,
    -- max 8, with value types; short strings shown, long strings not.
    run(function(cb)
      cb({ gamesave = true }, true,
        { zeta = 1, alpha = "ok", longtxt = string.rep("x", 41), flagged = false })
    end, "OK")
    t.truthy(has("flag=true keys=alpha=string(ok),flagged=boolean,longtxt=string,zeta=number"),
      "table keys with types logged: " .. tostring(logs[1]))

    local many = {}
    for i = 1, 12 do many[string.format("k%02d", i)] = i end
    run(function(cb) cb(nil, true, many) end, "OK")
    t.truthy(has("keys=k01=number,k02=number,k03=number,k04=number,k05=number,k06=number,"
      .. "k07=number,k08=number"), "at most 8 keys")
    t.truthy(not has("k09"), "ninth key not logged")

    run(function(cb) cb("disk:full") end, "ERR:stale_save")
    t.truthy(has("MF3RESYNC save cb tid=5 args=1 types=string"), "string arg logged")
    t.truthy(has("MF3RESYNC save reported tid=5 ok=0 reply=ERR:stale_save detail=disk_full"),
      "ipc reply logged")

    run(function() error("boom") end, "OK")
    t.truthy(has("MF3RESYNC save pcall failed tid=5"), "pcall failure logged")
    t.truthy(has("MF3RESYNC save reported tid=5 ok=0"), "pcall failure reported")
  end)

  t.test("mf3_resync_core interprets the app.saveGame callback like the game calls it", function()
    local function done_of(cb_call)
      local sent = {}
      -- Fresh driver request sequence: hello -> poll -> done.
      local queue = { "OK:1", "SAVE:5:mf3_resync_10_5", "OK" }
      local qi = 0
      local fake_app = { saveGame = function(_, cb) cb_call(cb) end }
      local drv = resync_core.new({
        transport = function(raw)
          sent[#sent + 1] = unwrap(raw)
          qi = qi + 1
          return queue[qi]
        end,
      })
      drv.gui_update(fake_app, make_world_api(0, 10, 11))
      for _, b in ipairs(sent) do
        if b:find("^resync%.done:") then return b end
      end
      return nil
    end
    -- (GameSave, true, {}) -> ok
    t.eq(done_of(function(cb) cb({ gs = 1 }, true, {}) end), "resync.done:5:save:ok:0:10:11")
    -- GameSave as non-table userdata stand-in (any non-string) -> ok
    t.eq(done_of(function(cb) cb(function() end, true, {}) end), "resync.done:5:save:ok:0:10:11")
    -- (GameSave, false, {...}) -> err with flag and a table message field
    local d = done_of(function(cb) cb({ gs = 1 }, false, { error = "disk full" }) end)
    t.truthy(d ~= nil and d:find("^resync%.done:5:save:err:save_flag_false") ~= nil,
      "flag=false is an error: " .. tostring(d))
    t.truthy(d:find("disk full", 1, true) ~= nil, "table message in detail: " .. tostring(d))
    -- (GameSave, false) with no third argument -> err without extra detail
    d = done_of(function(cb) cb({ gs = 1 }, false) end)
    t.eq(d, "resync.done:5:save:err:save_flag_false")
    -- tealdef shape: no arguments -> ok
    t.eq(done_of(function(cb) cb() end), "resync.done:5:save:ok:0:10:11")
    -- old error shape: non-empty string first, no boolean second -> err
    t.eq(done_of(function(cb) cb("disk:full") end), "resync.done:5:save:err:disk_full")
    -- nil hole before the flag still reads the flag
    t.eq(done_of(function(cb) cb(nil, true, {}) end), "resync.done:5:save:ok:0:10:11")
    -- string first plus true flag: flag decides (success)
    t.eq(done_of(function(cb) cb("name", true) end), "resync.done:5:save:ok:0:10:11")
  end)

  t.test("mf3_resync_core trigger_resync, resync_status, and force_desync send framed IPC", function()
    local dormant = resync_core.new({ transport = function() return nil end })
    local ok0, err0 = dormant.trigger_resync("x")
    t.eq(ok0, false)
    t.eq(err0, "bridge_absent")
    local st0, serr0 = dormant.resync_status()
    t.eq(st0, nil)
    t.eq(serr0, "bridge_absent")
    local fd0, ferr0 = dormant.force_desync()
    t.eq(fd0, false)
    t.eq(ferr0, "bridge_absent")

    local sent = {}
    local queue = { "OK:queued", "OK:queued", "OK:state=running role=host", "ERR:not_host" }
    local qi = 0
    local drv = resync_core.new({
      transport = function(raw)
        local body = unwrap(raw)
        sent[#sent + 1] = body
        qi = qi + 1
        return queue[qi]
      end,
    })
    local ok1, r1 = drv.trigger_resync()
    t.eq(ok1, true)
    t.eq(r1, "queued")
    t.eq(sent[1], "resync.trigger")
    local ok2, r2 = drv.trigger_resync("desync")
    t.eq(ok2, true)
    t.eq(r2, "queued")
    t.eq(sent[2], "resync.trigger:desync")
    local st1, serr1 = drv.resync_status()
    t.eq(st1, "state=running role=host")
    t.eq(serr1, nil)
    t.eq(sent[3], "resync.status")
    local fd1, ferr1 = drv.force_desync()
    t.eq(fd1, false)
    t.eq(ferr1, "ERR:not_host")
    t.eq(sent[4], "resync.force_desync")
  end)

  t.test("mf3_resync_core requires load_begin with C++ nonce and confirms load only with live world", function()
    local sent = {}
    local replies = { "OK:1", "LOAD:7:mf3_resync_10_7:host:987654321", "OK" }
    local ri = 0
    local loaded_id = nil
    -- SaveGameInfo as app.findAllSavegames returns it ([STAT] api/tealdef).
    local target_entry = { saveName = "mf3_resync_10_7", path = "save/mf3_resync_10_7.sav",
      size = 1, timestamp = 2, modId = "" }
    local fake_app = {
      SaveGameNamespace = { getSavegame = function() return "SAVEGAME" end },
      findAllSavegames = function(ns)
        t.eq(ns, "SAVEGAME")
        return { { saveName = "other", path = "save/other.sav" }, target_entry }
      end,
      loadGame = function(id, flag)
        loaded_id = id
        t.eq(flag, false)
      end,
    }
    local drv = resync_core.new({
      transport = function(raw)
        sent[#sent + 1] = unwrap(raw)
        ri = ri + 1
        return replies[ri]
      end,
    })

    -- Old Lua state: hello -> poll -> load_begin -> app.loadGame.
    t.eq(drv.gui_update(fake_app, make_world_api(0, 4200, 4200)), true)
    t.eq(sent[1], "resync.hello")
    t.eq(sent[2], "resync.poll:1")
    t.eq(sent[3], "resync.load_begin:7:987654321:1")
    -- app.loadGame takes a SaveGameId, not the SaveGameInfo.
    t.eq(loaded_id.path, "save/mf3_resync_10_7.sav")
    t.eq(loaded_id.saveGameName, "mf3_resync_10_7")
    t.eq(loaded_id.saveGameNamespace, "SAVEGAME")
    t.eq(drv.loading_tid, "7")

    -- Fresh Lua state after reload: hello returns CONFIRM challenge with C++ nonce.
    local sent2 = {}
    local replies2 = { "OK:2:CONFIRM:7:987654321:mf3_resync_10_7", "OK", "NONE" }
    local ri2 = 0
    local drv2 = resync_core.new({
      transport = function(raw)
        sent2[#sent2 + 1] = unwrap(raw)
        ri2 = ri2 + 1
        return replies2[ri2]
      end,
    })

    -- Main menu / loading screen (no live world: getWorld() == -1) must NOT send resync.loaded!
    t.eq(drv2.gui_update(fake_app, make_world_api(-1, 0, 0)), true)
    t.eq(#sent2, 1)
    t.eq(sent2[1], "resync.hello")
    t.truthy(drv2.pending_confirm ~= nil)

    -- Still in main menu with nil api -> still waiting!
    t.eq(drv2.gui_update(fake_app, nil), true)
    t.eq(#sent2, 1)
    t.truthy(drv2.pending_confirm ~= nil)

    -- Live world appears -> sends resync.loaded with C++ nonce, gen, and GameTime proof!
    t.eq(drv2.gui_update(fake_app, make_world_api(0, 4200, 4210)), true)
    t.eq(sent2[2], "resync.loaded:7:987654321:2:0:4200:4210")
    t.eq(sent2[3], "resync.poll:2")
    t.eq(drv2.pending_confirm, nil)
  end)

  t.test("mf3_resync_core builds a typed SavegameId through api.type when it exists", function()
    local replies = { "OK:1", "LOAD:7:mf3_resync_10_7:host:987654321", "OK" }
    local ri = 0
    local loaded_id, loaded_args = nil, nil
    local made = 0
    local fake_app = {
      SaveGameNamespace = { getSavegame = function() return "SAVEGAME" end },
      findAllSavegames = function()
        return { { saveName = "mf3_resync_10_7", path = "save/mf3_resync_10_7.sav" } }
      end,
      loadGame = function(id, ...)
        loaded_id = id
        loaded_args = select("#", ...)
      end,
    }
    local api = make_world_api(0, 4200, 4200)
    api.type.SavegameId = { new = function() made = made + 1; return { typed = true } end }
    local drv = resync_core.new({
      transport = function()
        ri = ri + 1
        return replies[ri]
      end,
    })
    t.eq(drv.gui_update(fake_app, api), true)
    t.eq(made, 1)
    t.eq(loaded_id.typed, true)
    t.eq(loaded_id.path, "save/mf3_resync_10_7.sav")
    t.eq(loaded_id.saveGameName, "mf3_resync_10_7")
    t.eq(loaded_id.saveGameNamespace, "SAVEGAME")
    t.eq(loaded_args, 1) -- app.loadGame(id, false): two arguments in total, as MPFever calls it
  end)

  t.test("mf3_resync_core aborts loadGame if load_begin is rejected or save missing", function()
    local sent = {}
    local load_called = false
    local target_entry = { saveName = "mf3_resync_10_8", path = "save/mf3_resync_10_8.sav" }
    local fake_app = {
      SaveGameNamespace = { getSavegame = function() return "SAVEGAME" end },
      findAllSavegames = function() return { target_entry } end,
      loadGame = function() load_called = true end,
    }
    local replies = { "OK:1", "LOAD:8:mf3_resync_10_8:client:555", "ERR:bad_nonce", "OK" }
    local ri = 0
    local drv = resync_core.new({
      transport = function(raw)
        sent[#sent + 1] = unwrap(raw)
        ri = ri + 1
        return replies[ri]
      end,
    })

    t.eq(drv.gui_update(fake_app), true)
    t.eq(load_called, false)
    t.eq(sent[3], "resync.load_begin:8:555:1")
    t.eq(sent[4], "resync.done:8:load:err:ERR_bad_nonce")

    -- Missing save reports save_not_found cleanly without calling load_begin.
    sent = {}
    replies = { "LOAD:9:mf3_resync_10_9:client:777", "OK" }
    ri = 0
    t.eq(drv.gui_update(fake_app), true)
    t.eq(sent[2], "resync.done:9:load:err:save_not_found")
  end)

  t.test("mf3_resync_core handles CANCEL and missing app methods without throwing", function()
    local sent = {}
    local replies = { "OK:1", "SAVE:9:mf3_resync_10_9", "OK", "CANCEL:9" }
    local ri = 0
    local drv = resync_core.new({
      transport = function(raw)
        sent[#sent + 1] = unwrap(raw)
        ri = ri + 1
        return replies[ri]
      end,
    })
    t.eq(drv.gui_update({}), true)
    t.eq(sent[3], "resync.done:9:save:err:missing_saveGame")
    t.eq(drv.gui_update({}), true)
  end)
end
