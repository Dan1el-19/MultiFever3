-- mf3_codec.build_wire: reflective transport of WorldBuildProposal (type 52), "tree mode"
-- (Lua 5.2, zero globals, AGENTS.md §2.6). Decision D-113.
--
-- Sender:   native data -> reflect.dump (complete, cached member lists) -> plain tree
--           -> validation with the existing extraction rules on the plain tree (no native reads)
--           -> tree.lua binary body with a session string dictionary.
-- Receiver: bytes -> tree.lua -> plain tree -> existing normalization and replay rebuild.
--
-- Payload layout: u8 CODEC_VERSION, u16 type id (52), TREE_MAGIC ("MF3T"), tree body (tree.lua).
-- The header is the one core/ validates for every api.cmd payload; the schema path stays available
-- and is told apart by the magic (it can never open a schema payload, see schema.lua).
--
-- State is per Lua VM: the sender dictionary lives in the VM that captures builds, the receiver
-- registry in the VM that replays them. They are independent objects, so one VM can play both
-- roles. `shared()` returns the VM-wide instance.
--
-- Every build is measured (reflect, validate, encode time; nodes; bytes; dictionary definitions)
-- and the numbers are returned in `info` and accumulated in `stats` for the bridge log.

local function require_sibling(name)
  local ok, mod = pcall(require, "mf3_codec." .. name)
  if ok and type(mod) == "table" then return mod end
  local ok_game, mod_game = pcall(require, "mf3_bridge_1::/mf3_codec/" .. name .. ".lua")
  if ok_game and type(mod_game) == "table" then return mod_game end
  error("mf3_codec." .. name .. " not found: " .. tostring(mod) .. " | " .. tostring(mod_game), 0)
end

local wire = require_sibling("wire")
local schema = require_sibling("schema")
local proposal = require_sibling("proposal")
local tree = require_sibling("tree")
local reflect = require_sibling("reflect")
local roles = require_sibling("roles")
local refs = require_sibling("refs")
local money = require_sibling("money")

local M = {}

M.MAGIC = schema.TREE_MAGIC
M.MAX_CMD_DATA = 512 * 1024

local os_clock = os.clock

--- New session. opts: clock, on_event(text), reflector (inject for tests), skip (member names).
function M.new(opts)
  opts = opts or {}
  local clock = opts.clock or os_clock
  local self = {
    reflector = opts.reflector or reflect.new({ clock = clock, on_event = opts.on_event, skip = opts.skip,
      role_candidates = roles.candidates_for }),
    dict = tree.new_dict(),
    registry = tree.new_registry(),
    stats = {
      encoded = 0, encode_failed = 0, decoded = 0, decode_failed = 0,
      bytes = 0, max_bytes = 0, nodes = 0,
      reflect_s = 0, validate_s = 0, encode_s = 0, decode_s = 0,
      committed = 0,
    },
  }

  --- Encodes a WorldBuildProposal command payload. `data` = { proposal=, context=, ignoreErrors=,
  --- playerInitiated= } (native objects allowed). Returns bytes, info or nil, error.
  function self:encode(data, ctx)
    local t0 = clock()
    local plain, derr, nodes = self.reflector.dump(data)
    local t1 = clock()
    if not plain then
      self.stats.encode_failed = self.stats.encode_failed + 1
      return nil, "reflect: " .. tostring(derr)
    end
    local norm, nerr = proposal.normalize_command(plain, {})
    local t2 = clock()
    if not norm then
      self.stats.encode_failed = self.stats.encode_failed + 1
      return nil, "WorldBuildProposal: " .. tostring(nerr)
    end
    -- references to existing entities travel as descriptions (positions, file names), because entity
    -- ids differ between the instances (D-119); the ids of the normalized proposal are the host's
    local refs_line, ids_line
    if type(ctx) == "table" and ctx.api ~= nil then
      local okr, descs, rstats = pcall(refs.collect, norm, ctx.api)
      if okr then
        if #descs > 0 then plain.mf3refs = descs end
        refs_line = rstats.line
      else
        refs_line = "refs describe failed: " .. tostring(descs)
      end
      local oki, ids = pcall(refs.id_summary, norm)
      ids_line = oki and ids or nil
    end
    -- the builder's cost travels with the build, so that a replaying game can book the difference (D-123)
    local money_line = "-"
    if type(ctx) == "table" and ctx.money ~= nil then
      local vm, merr = money.validate(ctx.money)
      if vm then
        plain[money.KEY] = vm
        money_line = tostring(vm.costs)
      else
        money_line = "invalid:" .. tostring(merr)
      end
    end
    local body, info = self.dict:encode(plain)
    local t3 = clock()
    if not body then
      self.stats.encode_failed = self.stats.encode_failed + 1
      return nil, "tree: " .. tostring(info)
    end
    local w = wire.writer()
    w:u8(schema.CODEC_VERSION)
    w:u16(52)
    w:raw(M.MAGIC)
    w:raw(body)
    local bytes = w:bytes()
    local max_len = (ctx and ctx.max_len) or M.MAX_CMD_DATA
    if #bytes > max_len then
      self.stats.encode_failed = self.stats.encode_failed + 1
      return nil, "WorldBuildProposal: payload " .. #bytes .. " B exceeds the limit " .. max_len
    end
    info.size = #bytes
    info.money = money_line
    info.refs_line = refs_line
    info.ids_line = ids_line
    local oke, ex = pcall(refs.extras, plain)
    info.extras_line = oke and ex or nil
    info.nodes = nodes or info.nodes
    info.reflect_s, info.validate_s, info.encode_s = t1 - t0, t2 - t1, t3 - t2
    info.opaque = self.reflector.stats.opaque
    local st = self.stats
    st.encoded = st.encoded + 1
    st.bytes = st.bytes + #bytes
    if #bytes > st.max_bytes then st.max_bytes = #bytes end
    st.nodes = st.nodes + info.nodes
    st.reflect_s = st.reflect_s + info.reflect_s
    st.validate_s = st.validate_s + info.validate_s
    st.encode_s = st.encode_s + info.encode_s
    return bytes, info
  end

  --- Reports that the message described by `info` was really consumed by the lockstep.
  function self:commit(info)
    if type(info) ~= "table" then return 0 end
    local n = self.dict:commit(info.pending)
    self.stats.committed = self.stats.committed + n
    return n
  end

  --- Decodes a payload made by encode. Returns { id, name, kind, values } or nil, error.
  function self:decode(bytes, ctx)
    local t0 = clock()
    local max_len = (ctx and ctx.max_len) or M.MAX_CMD_DATA
    if type(bytes) ~= "string" then return nil, "payload is not a string" end
    if #bytes > max_len then return nil, "payload exceeds the limit" end
    local r = wire.reader(bytes)
    local ver = r:u8()
    if ver == nil then return nil, r.err end
    if ver ~= schema.CODEC_VERSION then
      return nil, "wersja kodeka " .. ver .. " zamiast " .. schema.CODEC_VERSION
    end
    local id = r:u16()
    if id == nil then return nil, r.err end
    local c = schema.by_id[id]
    if c == nil or not c.custom_proposal then return nil, "tree mode does not carry command type " .. tostring(id) end
    if bytes:sub(r.pos, r.pos + #M.MAGIC - 1) ~= M.MAGIC then return nil, c.name .. ": tree magic missing" end
    local plain, err = self.registry:decode(bytes, r.pos + #M.MAGIC)
    if not plain then
      self.stats.decode_failed = self.stats.decode_failed + 1
      return nil, c.name .. ": " .. tostring(err)
    end
    local norm, nerr = proposal.normalize_command(plain, {})
    if not norm then
      self.stats.decode_failed = self.stats.decode_failed + 1
      return nil, c.name .. ": " .. tostring(nerr)
    end
    local rdescs = nil
    if plain.mf3refs ~= nil then
      local vd, rerr = refs.validate(plain.mf3refs)
      if not vd then
        self.stats.decode_failed = self.stats.decode_failed + 1
        return nil, c.name .. ": " .. tostring(rerr)
      end
      rdescs = vd
    end
    local rmoney = nil
    if plain[money.KEY] ~= nil then
      local vm, merr = money.validate(plain[money.KEY])
      if not vm then
        self.stats.decode_failed = self.stats.decode_failed + 1
        return nil, c.name .. ": " .. tostring(merr)
      end
      rmoney = vm
    end
    local okv, verr = proposal.validate_decoded(norm)
    if not okv then
      self.stats.decode_failed = self.stats.decode_failed + 1
      return nil, c.name .. ": " .. tostring(verr)
    end
    self.stats.decoded = self.stats.decoded + 1
    self.stats.decode_s = self.stats.decode_s + (clock() - t0)
    return { id = id, name = c.name, kind = c.kind, values = norm, tree = plain, refs = rdescs, money = rmoney }
  end

  --- One-line summary of the accumulated numbers for the bridge log.
  function self:summary()
    local s = self.stats
    local rs = self.reflector.stats
    local function ms(x) return string.format("%.1f", x * 1000) end
    return string.format(
      "enc=%d fail=%d dec=%d dfail=%d bytes=%d max=%d nodes=%d reflect_ms=%s validate_ms=%s " ..
      "encode_ms=%s decode_ms=%s classes=%d hits=%d probes=%d badreads=%d opaque=%d dict=%d committed=%d",
      s.encoded, s.encode_failed, s.decoded, s.decode_failed, s.bytes, s.max_bytes, s.nodes,
      ms(s.reflect_s), ms(s.validate_s), ms(s.encode_s), ms(s.decode_s),
      rs.classes_learned, rs.cache_hits, rs.probe_reads, rs.failed_reads, rs.opaque,
      self.dict.count, s.committed)
  end

  return self
end

local shared_session = nil

--- VM-wide session (created on first use; `opts` only matter for that first call).
function M.shared(opts)
  if shared_session == nil then shared_session = M.new(opts) end
  return shared_session
end

--- Drops the VM-wide session (tests).
function M.reset_shared()
  shared_session = nil
end

return M
