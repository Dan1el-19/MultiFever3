-- mf3_menu_async: default env.await_info adapter of the menu tile (D-145). app.getSavegameInfo returns an
-- asynchronous object (`Async<SaveGameData>` in api/tealdef/app.d.tl [STAT]); the save list, the host's
-- manifest and the loader wait for it through env.await_info(async, cb(info|nil, err)).
--
-- How the object is completed and read on build 40444 is probe M7. This adapter accepts the shapes the
-- sources show and records which one it met (`shape`, read by the automation agent's probe):
--   * `async:isCompleted()` polled once per step, then `async:get()` (MPFever's save tile [THEIR CODE]);
--   * no `isCompleted`: `async:get()` at once ([GRA] 2026-12-03 in the `--script` state:
--     `app.getSavegameInfo(id):get().info`, docs/testing/wyniki_2026-12-03.md section 6);
--   * a plain table (already the data).
-- The data's `info` field is the SaveGameInfo the manifest reads; data without `info` is passed as it is.
-- Every call to the game is under pcall; nothing here throws. The adapter needs a step: pump() is called
-- from the lobby controller's step (mf3_menu.install wraps it).

local M = {}
M.__index = M

local pcall, type, tostring = pcall, type, tostring

M.TIMEOUT_S = 60

local function field(obj, key)
  if obj == nil then return nil end
  local ok, v = pcall(function() return obj[key] end)
  if ok then return v end
  return nil
end

local function method(obj, name)
  local fn = field(obj, name)
  if fn == nil then return nil end
  return function() return fn(obj) end
end

-- opts: clock() -> seconds, log(msg) optional
function M.new(opts)
  opts = opts or {}
  return setmetatable({ clock = opts.clock or function() return 0 end, log = opts.log or function() end,
    queue = {}, shape = nil, waited = 0, delivered = 0, failed = 0 }, M)
end

function M:_note(shape)
  if self.shape ~= shape then
    self.shape = shape
    self.log("menu async shape=" .. shape)
  end
end

function M:_deliver(item, data, err)
  if data == nil then
    self.failed = self.failed + 1
  else
    self.delivered = self.delivered + 1
  end
  local info = data
  if data ~= nil then
    local inner = field(data, "info")
    if inner ~= nil then info = inner end
  end
  local ok, cerr = pcall(item.cb, info, err)
  if not ok then self.log("menu async callback failed: " .. tostring(cerr)) end
end

-- Returns true when the item is finished (delivered or failed).
function M:_try(item)
  local async = item.async
  if type(async) == "table" and field(async, "isCompleted") == nil and field(async, "get") == nil then
    self:_note("table")
    self:_deliver(item, async)
    return true
  end
  local is_completed = method(async, "isCompleted")
  local get = method(async, "get")
  if get == nil then
    self:_note("no_get")
    self:_deliver(item, nil, "async_without_get")
    return true
  end
  if is_completed ~= nil then
    local ok, done = pcall(is_completed)
    if not ok then
      self:_note("isCompleted_error")
      self:_deliver(item, nil, "isCompleted_failed")
      return true
    end
    self:_note("isCompleted_get")
    if not done then
      if self.clock() - item.t0 > M.TIMEOUT_S then
        self:_deliver(item, nil, "timeout")
        return true
      end
      return false
    end
  else
    self:_note("get")
  end
  local ok, data = pcall(get)
  if not ok then
    self:_deliver(item, nil, "get_failed:" .. tostring(data))
  elseif data == nil then
    self:_deliver(item, nil, "get_nil")
  else
    self:_deliver(item, data)
  end
  return true
end

-- env.await_info: never throws. The callback may run at once (a completed or synchronous result) or on a
-- later pump().
function M:await(async, cb)
  if type(cb) ~= "function" then return end
  if async == nil then
    self:_deliver({ cb = cb }, nil, "no_async")
    return
  end
  local item = { async = async, cb = cb, t0 = self.clock() }
  self.waited = self.waited + 1
  if not self:_try(item) then self.queue[#self.queue + 1] = item end
end

-- A function with the env.await_info signature, bound to this adapter.
function M:bind()
  return function(async, cb) return self:await(async, cb) end
end

function M:pump()
  if #self.queue == 0 then return end
  local keep = {}
  for _, item in ipairs(self.queue) do
    if not self:_try(item) then keep[#keep + 1] = item end
  end
  self.queue = keep
end

function M:pending()
  return #self.queue
end

return M
