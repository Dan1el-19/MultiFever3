-- mf3_codec.money: the builder's cost of a type-52 build travels with the command, and a replaying
-- game books the difference between that cost and what its own engine charged (D-123).
-- Lua 5.2, zero globals (AGENTS.md section 2.6).
--
-- Why: the engine prices a build on each game separately. A demolition of something the builder has
-- just built is refunded on the builder's game only (the engine keeps the refundable entities of the
-- local player), while a replay pays the full removal; a road through town buildings can be priced
-- differently too. Round 7 of the tree-mode work (D-121) measured the divergence. Prior art (MPFever)
-- ships the builder's cost with the build and books the difference on every replaying game; this is
-- an own implementation of that idea, no MPFever code is copied.
--
-- Sender:   the cost of the builder's proposal data (`ProposalData.costs`, the number the builder's
--           engine charges) is put next to the proposal as `mf3money = { costs = <number>, src = <s> }`
--           (tree mode only; the schema payload has no room for it).
-- Receiver: after the engine confirmed the replayed build (command callback, success), the local
--           cost (`resultProposalData.costs`, else the balance difference) is set against the
--           builder's; when they differ by at least MIN_CORRECTION the difference is booked on the
--           local player's account. Booking is off unless the bridge reports `build_costs=1`.
--
-- Sign convention [HYPOTHESIS, to be confirmed by the in-game log]: `costs` > 0 is an expense; the
-- balance drops by `costs` when the build is executed. A journal booking takes a signed amount that is
-- added to the balance, so the booked amount is `local_costs - host_costs`.
--
-- Booking API [unverified on build 40444]: `api.cmd.makeJournalBookAssetCmd(player, journalEntry,
-- position)` (command type 21, fields known from the command registry, docs/re_notes/
-- command_layer_40444.md) with `api.type.JournalEntry.new()` and its `amount`. Every step is under
-- pcall; a missing piece books nothing and is reported (`why=`), never raised. The command must be
-- sent inside a replay scope so that the session does not take it for the player's own command.

local M = {}

M.KEY = "mf3money"
M.MAX_ABS = 1e13          -- larger costs are not a build (and a NaN/inf never passes)
M.MIN_CORRECTION = 1      -- currency units; smaller differences are rounding, not a divergence
M.MAX_SRC = 16

local function finite(x)
  return type(x) == "number" and x == x and x ~= math.huge and x ~= -math.huge
end

local function safe_get(obj, key)
  if obj == nil then return nil end
  local ok, v = pcall(function() return obj[key] end)
  if ok then return v end
  return nil
end

local function short(v)
  local s = tostring(v):gsub("%s+", "_")
  if #s > 120 then s = s:sub(1, 117) .. "..." end
  return s
end

--- The cost the builder's engine charges for the proposal data `data` (native or plain), or nil.
function M.costs_of(data)
  local c = tonumber(safe_get(data, "costs"))
  if c ~= nil and finite(c) and math.abs(c) <= M.MAX_ABS then return c end
  return nil
end

--- The table that travels with the build, or nil when there is no usable cost.
function M.describe(costs, src)
  if not finite(costs) or math.abs(costs) > M.MAX_ABS then return nil end
  local s = type(src) == "string" and src:sub(1, M.MAX_SRC) or nil
  return { costs = costs, src = s }
end

--- Validates a received `mf3money` value. Returns a clean copy or nil, error.
function M.validate(m)
  if type(m) ~= "table" then return nil, "mf3money is not a table" end
  if not finite(m.costs) then return nil, "mf3money.costs is not a finite number" end
  if math.abs(m.costs) > M.MAX_ABS then return nil, "mf3money.costs out of range" end
  if m.src ~= nil and (type(m.src) ~= "string" or #m.src > M.MAX_SRC) then
    return nil, "mf3money.src is not a short string"
  end
  return { costs = m.costs, src = m.src }
end

--- What the build cost on this game: the engine's own figure of the executed command when it has
--- one, else the balance difference around it. Returns costs, source ("engine" | "balance") or nil.
function M.local_costs(result_costs, before, after)
  if finite(result_costs) then return result_costs, "engine" end
  if finite(before) and finite(after) then return before - after, "balance" end
  return nil, nil
end

--- The difference to book (signed amount added to the local balance), or nil when there is nothing
--- to book: no builder's cost, no local cost, or a difference below MIN_CORRECTION.
function M.correction(host_costs, local_costs)
  if not finite(host_costs) or not finite(local_costs) then return nil end
  local amount = local_costs - host_costs
  if math.abs(amount) < M.MIN_CORRECTION then return nil end
  return amount
end

local function resolve(root, path)
  local node = root
  for key in tostring(path):gmatch("[^.]+") do
    if node == nil then return nil end
    node = safe_get(node, key)
  end
  return node
end

local function local_player(api)
  local fn = resolve(api, "engine.util.getPlayer")
  if fn == nil then return nil end
  local ok, p = pcall(fn)
  if ok and tonumber(p) ~= nil then return tonumber(p) end
  return nil
end

-- The journal entry of the booking. Category: construction, when the enum is offered (optional; the
-- copy semantics of engine properties need read, change, write back).
local function journal_entry(api, amount)
  local ctor = resolve(api, "type.JournalEntry")
  local new = ctor and safe_get(ctor, "new")
  if new == nil then return nil, "no_JournalEntry" end
  local ok, e = pcall(new)
  if not ok or e == nil then return nil, "JournalEntry_new_" .. short(e) end
  local oka, aerr = pcall(function() e.amount = amount end)
  if not oka then return nil, "JournalEntry_amount_" .. short(aerr) end
  local cat_kind = resolve(api, "type.enum.JournalEntryType.CONSTRUCTION")
  if cat_kind ~= nil then
    pcall(function()
      local cat = e.category
      cat.type = cat_kind
      e.category = cat
    end)
  end
  return e
end

--- Ways to book, in order. Each returns a command object or nil, reason.
M.METHODS = {
  {
    name = "journal_book_asset",
    make = function(api, amount, player, pos)
      local maker = resolve(api, "cmd.makeJournalBookAssetCmd")
      if maker == nil then return nil, "no_makeJournalBookAssetCmd" end
      local entry, eerr = journal_entry(api, amount)
      if entry == nil then return nil, eerr end
      local vec = resolve(api, "type.Vec3f.new")
      local okv, v = false, nil
      if vec ~= nil then okv, v = pcall(vec, pos.x or 0, pos.y or 0, pos.z or 0) end
      if not okv then return nil, "no_Vec3f" end
      local okm, cmd = pcall(maker, player, entry, v)
      if not okm or cmd == nil then return nil, "factory_" .. short(cmd) end
      return cmd
    end,
  },
}

--- Books `amount` (signed, added to the balance) on the local player's account.
--- opts: position {x,y,z} (where the game shows the booking), on_done(ok, line) called from the
--- command's callback with the balance before and after. Returns true, method name or nil, reason.
--- The caller is responsible for the replay scope.
function M.book(api, amount, opts)
  opts = opts or {}
  if not finite(amount) or math.abs(amount) > M.MAX_ABS then return nil, "bad_amount" end
  local player = local_player(api)
  if player == nil then return nil, "no_player" end
  local send = resolve(api, "cmd.sendCommand")
  if send == nil then return nil, "no_sendCommand" end
  local pos = type(opts.position) == "table" and opts.position or { x = 0, y = 0, z = 0 }
  local reasons = {}
  for _, m in ipairs(M.METHODS) do
    local cmd, why = m.make(api, amount, player, pos)
    if cmd == nil then
      reasons[#reasons + 1] = m.name .. ":" .. tostring(why)
    else
      local before = opts.balance and opts.balance() or nil
      local function cb(_, success)
        if type(opts.on_done) == "function" then
          local after = opts.balance and opts.balance() or nil
          pcall(opts.on_done, success == true, "via=" .. m.name .. " success=" .. tostring(success) ..
            " balance=" .. tostring(before) .. ">" .. tostring(after))
        end
      end
      local oks, serr = pcall(send, cmd, cb)
      if not oks and tostring(serr):lower():find("callback", 1, true) then
        oks, serr = pcall(send, cmd)
      end
      if oks then return true, m.name end
      reasons[#reasons + 1] = m.name .. ":send_" .. short(serr)
    end
  end
  return nil, table.concat(reasons, "|")
end

--- One line naming what the game offers for booking (keys of api.cmd and api.type that mention a
--- journal, a booking, money or an account), for the log of the first replayed build.
function M.inventory(api)
  local parts = {}
  local function scan(label, tbl)
    local names = {}
    local ok = pcall(function()
      for k in pairs(tbl) do
        local s = tostring(k)
        local l = s:lower()
        if l:find("journal", 1, true) or l:find("book", 1, true) or l:find("money", 1, true) or
          l:find("account", 1, true) or l:find("cost", 1, true) then
          names[#names + 1] = s
        end
      end
    end)
    table.sort(names)
    parts[#parts + 1] = label .. "=" .. (ok and (#names > 0 and table.concat(names, ",") or "-") or "unreadable")
  end
  scan("cmd", resolve(api, "cmd") or {})
  scan("type", resolve(api, "type") or {})
  scan("enum", resolve(api, "type.enum") or {})
  local line = table.concat(parts, " ")
  if #line > 190 then line = line:sub(1, 187) .. "..." end
  return line
end

return M
