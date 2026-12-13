#include "mf3/bridge/menu_routes.hpp"

#include <algorithm>
#include <limits>

namespace mf3::bridge {

namespace {

using ipc::Value;
using mf3::core::SyncState;

constexpr std::size_t kMaxIds = 1024;         // ids in one lobby.hashes request
constexpr std::size_t kMaxIdLength = 256;     // bytes of a mod id, a name or an address
constexpr std::size_t kMaxListLength = 4096;  // entries of the manifest lists

// ---- reading channel tables -------------------------------------------------------------------

std::string join_path(std::string_view prefix, std::string_view key) {
  return prefix.empty() ? std::string(key) : std::string(prefix) + "." + std::string(key);
}

std::string key_text(const ipc::Key& key) {
  if (const auto* n = std::get_if<std::int64_t>(&key)) {
    return std::to_string(*n);
  }
  return std::get<std::string>(key);
}

// First error wins; every reader returns false once an error is set.
class Reader {
 public:
  [[nodiscard]] bool failed() const noexcept { return !error_.empty(); }
  [[nodiscard]] const std::string& error() const noexcept { return error_; }
  bool fail(std::string path) {
    if (error_.empty()) {
      error_ = std::move(path);
    }
    return false;
  }

  // Optional unless `required`. A present field of another kind is an error.
  bool string(const Value& t, std::string_view key, std::string_view prefix, std::string& out,
              bool required = false, bool allow_empty = true) {
    const Value* v = t.find(key);
    if (v == nullptr) {
      return !required || fail(join_path(prefix, key));
    }
    const auto text = v->as_string();
    if (!text || text->size() > kMaxIdLength || (!allow_empty && text->empty())) {
      return fail(join_path(prefix, key));
    }
    out = std::string(*text);
    return true;
  }

  bool integer(const Value& t, std::string_view key, std::string_view prefix, std::int64_t lo,
               std::int64_t hi, std::int64_t& out, bool required = false) {
    const Value* v = t.find(key);
    if (v == nullptr) {
      return !required || fail(join_path(prefix, key));
    }
    const auto n = v->as_integer();
    if (!n || *n < lo || *n > hi) {
      return fail(join_path(prefix, key));
    }
    out = *n;
    return true;
  }

  bool boolean(const Value& t, std::string_view key, std::string_view prefix, bool& out) {
    const Value* v = t.find(key);
    if (v == nullptr) {
      return true;
    }
    const auto b = v->as_boolean();
    if (!b) {
      return fail(join_path(prefix, key));
    }
    out = *b;
    return true;
  }

  // A 1-based array of tables or strings: the keys must be 1..n.
  const std::vector<ipc::Entry>* array(const Value& t, std::string_view key,
                                       std::string_view prefix) {
    const Value* v = t.find(key);
    if (v == nullptr) {
      return nullptr;
    }
    const std::string path = join_path(prefix, key);
    if (!v->is_table() || v->entries().size() > kMaxListLength) {
      fail(path);
      return nullptr;
    }
    std::int64_t expected = 1;
    for (const ipc::Entry& e : v->entries()) {
      const auto* n = std::get_if<std::int64_t>(&e.key);
      if (n == nullptr || *n != expected) {
        fail(path + "." + key_text(e.key));
        return nullptr;
      }
      ++expected;
    }
    return &v->entries();
  }

  bool strings(const Value& t, std::string_view key, std::string_view prefix,
               std::vector<std::string>& out, std::size_t max, bool allow_empty) {
    const auto* list = array(t, key, prefix);
    if (failed()) {
      return false;
    }
    if (list == nullptr) {
      return true;
    }
    const std::string path = join_path(prefix, key);
    if (list->size() > max) {
      return fail(path);
    }
    for (const ipc::Entry& e : *list) {
      const auto text = e.value.as_string();
      if (!text || text->size() > kMaxIdLength || (!allow_empty && text->empty())) {
        return fail(path + "." + key_text(e.key));
      }
      out.emplace_back(*text);
    }
    return true;
  }

 private:
  std::string error_;
};

bool read_hex(Reader& r, const Value& t, std::string_view prefix, std::string& out) {
  std::string text;
  if (!r.string(t, "content_hash", prefix, text)) {
    return false;
  }
  if (!text.empty() && !from_hex(text)) {
    return r.fail(join_path(prefix, "content_hash"));
  }
  out = std::move(text);
  return true;
}

// ---- building channel tables ------------------------------------------------------------------

Value string_list(const std::vector<std::string>& items) {
  Value list;
  std::int64_t i = 0;
  for (const std::string& s : items) {
    list.set(++i, Value::string(s));
  }
  return list;
}

Value error_details(std::string_view detail) {
  Value v;
  if (!detail.empty()) {
    v.set("detail", Value::string(std::string(detail)));
  }
  return v;
}

ipc::Reply failure(std::string code, std::string_view detail = {}) {
  return ipc::Reply{false, std::move(code), error_details(detail)};
}

std::string_view state_name(SyncState state) noexcept {
  switch (state) {
    case SyncState::Checking:
      return "CHECKING";
    case SyncState::Downloading:
      return "DOWNLOADING";
    case SyncState::Verifying:
      return "VERIFYING";
    case SyncState::Ready:
      return "READY";
    case SyncState::Failed:
      return "FAILED";
  }
  return "CHECKING";
}

Value status_table(std::string_view state, std::uint32_t completed, std::uint32_t total,
                   const std::string& active, const std::vector<std::string>& errors) {
  Value v;
  v.set("state", Value::string(std::string(state)));
  v.set("completed", Value::integer(completed));
  v.set("total", Value::integer(total));
  v.set("active", Value::string(active));
  v.set("errors", string_list(errors));
  return v;
}

Value status_table(const mf3::core::ModSyncStatus& s) {
  std::vector<std::string> errors;
  errors.reserve(s.issues.size());
  for (const mf3::core::SyncIssue& issue : s.issues) {
    errors.emplace_back(mf3::core::to_string(issue.code));
  }
  return status_table(state_name(s.state), s.completed, s.total, s.active_mod, errors);
}

bool is_idle(const std::string& phase) {
  return phase == "idle" || phase == "closed" || phase.empty();
}

}  // namespace

// ---- manifest tables --------------------------------------------------------------------------

Value to_value(const MenuManifest& manifest) {
  Value root;
  root.set("rev", Value::integer(manifest.rev));
  Value self;
  self.set("version", Value::string(manifest.mp_version));
  if (!manifest.mp_content_hash.empty()) {
    self.set("content_hash", Value::string(manifest.mp_content_hash));
  }
  root.set("mp_self", std::move(self));

  Value mods;
  std::int64_t i = 0;
  for (const MenuMod& m : manifest.mods) {
    Value e;
    e.set("mod_id", Value::string(m.mod_id));
    e.set("kind", Value::string(m.kind));
    e.set("source", Value::string(m.source));
    e.set("name", Value::string(m.name));
    e.set("modhub_mod_id", Value::string(m.modhub_mod_id));
    e.set("order", Value::integer(m.order));
    e.set("revision", Value::integer(m.revision));
    e.set("size", Value::integer(static_cast<std::int64_t>(m.size)));
    e.set("file_count", Value::integer(m.file_count));
    if (!m.content_hash.empty()) {
      e.set("content_hash", Value::string(m.content_hash));
    }
    mods.set(++i, std::move(e));
  }
  root.set("mods", std::move(mods));
  root.set("dlcs", string_list(manifest.dlcs));

  Value params;
  for (const auto& [mod_id, values] : manifest.mod_params) {
    Value kv;
    for (const auto& [key, value] : values) {
      kv.set(key, Value::integer(value));
    }
    params.set(mod_id, std::move(kv));
  }
  root.set("mod_params", std::move(params));
  return root;
}

ManifestParse manifest_from_value(const Value& table) {
  Reader r;
  MenuManifest out;
  constexpr std::int64_t kU32 = std::numeric_limits<std::uint32_t>::max();
  std::int64_t n = 0;

  n = out.rev;
  r.integer(table, "rev", "", 1, kU32, n);
  out.rev = static_cast<std::uint32_t>(n);

  if (const Value* self = table.find("mp_self")) {
    if (!self->is_table()) {
      r.fail("mp_self");
    } else {
      r.string(*self, "version", "mp_self", out.mp_version);
      read_hex(r, *self, "mp_self", out.mp_content_hash);
    }
  }

  if (const auto* mods = r.array(table, "mods", "")) {
    std::uint32_t index = 0;
    for (const ipc::Entry& e : *mods) {
      ++index;
      const std::string prefix = "mods." + key_text(e.key);
      if (!e.value.is_table()) {
        r.fail(prefix);
        break;
      }
      MenuMod m;
      r.string(e.value, "mod_id", prefix, m.mod_id, true, false);
      r.string(e.value, "kind", prefix, m.kind);
      r.string(e.value, "source", prefix, m.source);
      r.string(e.value, "name", prefix, m.name);
      r.string(e.value, "modhub_mod_id", prefix, m.modhub_mod_id);
      n = index;
      r.integer(e.value, "order", prefix, 0, kU32, n);
      m.order = static_cast<std::uint32_t>(n);
      n = 0;
      r.integer(e.value, "revision", prefix, 0, kU32, n);
      m.revision = static_cast<std::uint32_t>(n);
      n = 0;
      r.integer(e.value, "size", prefix, 0, ipc::kMaxInteger, n);
      m.size = static_cast<std::uint64_t>(n);
      n = 0;
      r.integer(e.value, "file_count", prefix, 0, kU32, n);
      m.file_count = static_cast<std::uint32_t>(n);
      read_hex(r, e.value, prefix, m.content_hash);
      if (r.failed()) {
        break;
      }
      out.mods.push_back(std::move(m));
    }
  }

  r.strings(table, "dlcs", "", out.dlcs, kMaxListLength, true);

  if (const Value* params = table.find("mod_params"); params != nullptr && !r.failed()) {
    if (!params->is_table()) {
      r.fail("mod_params");
    } else {
      for (const ipc::Entry& e : params->entries()) {
        const std::string prefix = "mod_params." + key_text(e.key);
        const auto* id = std::get_if<std::string>(&e.key);
        if (id == nullptr || !e.value.is_table()) {
          r.fail(prefix);
          break;
        }
        std::vector<std::pair<std::string, std::int64_t>> values;
        for (const ipc::Entry& kv : e.value.entries()) {
          const auto* key = std::get_if<std::string>(&kv.key);
          const auto value = kv.value.as_integer();
          if (key == nullptr || !value) {
            r.fail(prefix + "." + key_text(kv.key));
            break;
          }
          values.emplace_back(*key, *value);
        }
        if (r.failed()) {
          break;
        }
        out.mod_params.emplace_back(*id, std::move(values));
      }
    }
  }

  ManifestParse result;
  if (r.failed()) {
    result.error = r.error();
  } else {
    result.manifest = std::move(out);
  }
  return result;
}

// ---- router -----------------------------------------------------------------------------------

MenuRoutes::MenuRoutes(const mf3::core::ISha256& sha, HashingPackageIndex& index,
                       IMenuLobbyNet* net)
    : sha_(sha), index_(index), net_(net) {}

std::string MenuRoutes::handle(std::string_view body) {
  try {
    const std::scoped_lock lock(mutex_);
    const auto request = ipc::decode_request(body);
    const ipc::Reply reply =
        request.ok() ? dispatch(request.value()) : failure("bad_request", request.error());
    auto text =
        reply.ok ? ipc::encode_reply(reply.fields) : ipc::encode_error(reply.code, reply.fields);
    if (!text.ok()) {
      return "err:encode_failed";
    }
    return std::move(text.value());
  } catch (...) {
    return "err:internal";
  }
}

ipc::Reply MenuRoutes::dispatch(const ipc::Request& request) {
  const std::string& route = request.route;
  const Value& fields = request.fields;
  if (route == "lobby.hashes") {
    return route_hashes(fields);
  }
  if (route == "lobby.refresh_index") {
    // After a download the index still holds the scan from before it: the new package would be
    // reported unavailable. The rescan runs on the index worker; lookups answer Pending until then.
    index_.refresh();
    Value out;
    out.set("pending", Value::boolean(true));
    return ipc::Reply{true, {}, std::move(out)};
  }
  if (route == "lobby.host") {
    return route_host(fields);
  }
  if (route == "lobby.join") {
    return route_join(fields);
  }
  if (route == "lobby.mod_status") {
    return route_mod_status(fields);
  }
  if (route == "lobby.ready") {
    return route_ready(fields);
  }
  if (route == "lobby.snapshot") {
    advance_host();
    advance_change();
    return ipc::Reply{true, {}, snapshot()};
  }
  if (route == "lobby.leave") {
    if (net_ != nullptr) {
      net_->leave();
    }
    clear_session();
    return ipc::Reply{true, {}, snapshot()};
  }
  if (route == "lobby.kick") {
    const Value* field = fields.find("id");
    const auto id = field != nullptr ? field->as_integer() : std::nullopt;
    if (!id || *id <= 0 || *id > std::numeric_limits<std::uint32_t>::max()) {
      return failure("bad_request", "id");
    }
    if (net_ == nullptr) {
      return failure("NET_UNAVAILABLE");
    }
    if (const auto err = net_->kick(static_cast<std::uint32_t>(*id))) {
      return failure(err->code, err->detail);
    }
    return ipc::Reply{true, {}, snapshot()};
  }
  if (route == "lobby.change_save") {
    return route_change_save(fields);
  }
  if (route == "lobby.fetch_save") {
    if (net_ == nullptr) {
      return failure("NET_UNAVAILABLE");
    }
    if (const auto err = net_->fetch_save()) {
      return failure(err->code, err->detail);
    }
    return ipc::Reply{true, {}, snapshot()};
  }
  if (route == "lobby.start" || route == "lobby.loaded") {
    if (net_ == nullptr) {
      return failure("NET_UNAVAILABLE");
    }
    if (route == "lobby.loaded") {
      net_->loaded();
    } else if (const auto err = net_->start()) {
      return failure(err->code, err->detail);
    }
    return ipc::Reply{true, {}, snapshot()};
  }
  return failure("unknown_route", route);
}

ipc::Reply MenuRoutes::route_hashes(const Value& fields) const {
  Reader r;
  LobbyHashesRequest request;
  r.strings(fields, "mods", "", request.mods, kMaxIds, false);
  r.strings(fields, "mp_mods", "", request.mp_mods, kMaxIds, false);
  if (r.failed()) {
    return failure("bad_request", r.error());
  }
  const LobbyHashesReply answer = handle_lobby_hashes(sha_, index_, request);
  Value out;
  out.set("pending", Value::boolean(answer.pending));
  if (!answer.hashes.empty()) {
    Value hashes;
    for (const auto& [id, hex] : answer.hashes) {
      hashes.set(id, Value::string(hex));
    }
    out.set("hashes", std::move(hashes));
  }
  if (!answer.unavailable.empty()) {
    out.set("unavailable", string_list(answer.unavailable));
  }
  if (!answer.mp_self.empty()) {
    out.set("mp_self", Value::string(answer.mp_self));
  }
  return ipc::Reply{true, {}, std::move(out)};
}

ipc::Reply MenuRoutes::route_host(const Value& fields) {
  Reader r;
  HostState host;
  std::int64_t port = 0;
  std::string save_name;
  r.string(fields, "name", "", host.params.name, true, false);
  r.integer(fields, "port", "", 1, 65535, port, true);
  host.params.port = static_cast<std::uint16_t>(port);
  if (const Value* save = fields.find("save"); save != nullptr && save->is_table()) {
    r.string(*save, "name", "save", save_name, true, false);
  } else {
    r.fail("save");
  }
  host.params.save_name = save_name;
  if (const Value* options = fields.find("options")) {
    if (options->is_table()) {
      r.boolean(*options, "autosave", "options", host.params.autosave);
      r.boolean(*options, "auto_resync", "options", host.params.auto_resync);
    } else {
      r.fail("options");
    }
  }
  const Value* manifest = fields.find("manifest");
  if (manifest == nullptr || !manifest->is_table()) {
    r.fail("manifest");
  }
  if (r.failed()) {
    return failure("bad_request", r.error());
  }
  ManifestParse parsed = manifest_from_value(*manifest);
  if (!parsed.manifest) {
    return failure("bad_request", "manifest." + parsed.error);
  }
  host.menu = std::move(*parsed.manifest);
  if (!to_host_request(host.menu).has_value()) {
    return failure("MANIFEST_INVALID", "mods");
  }
  if (net_ != nullptr && !is_idle(net_->state().phase)) {
    return failure("ALREADY_ACTIVE");
  }

  clear_session();
  host_ = std::move(host);
  advance_host();
  if (!host_.has_value() && last_error_.has_value()) {
    // The failure belongs to this call: it is the reply, not the next snapshot's error.
    ipc::Reply reply = failure(last_error_->code, last_error_->detail);
    Value blockers;
    std::int64_t i = 0;
    for (const mf3::core::SyncIssue& issue : last_blockers_) {
      Value b;
      b.set("code", Value::string(std::string(mf3::core::to_string(issue.code))));
      b.set("mod_id", Value::string(issue.mod_id));
      blockers.set(++i, std::move(b));
    }
    if (i > 0) {
      reply.fields.set("blockers", std::move(blockers));
    }
    last_error_.reset();
    last_blockers_.clear();
    return reply;
  }
  return ipc::Reply{true, {}, snapshot()};
}

ipc::Reply MenuRoutes::route_join(const Value& fields) {
  Reader r;
  std::string name;
  std::string address;
  std::int64_t port = 0;
  r.string(fields, "name", "", name, true, false);
  r.string(fields, "address", "", address, true, false);
  r.integer(fields, "port", "", 1, 65535, port, true);
  if (r.failed()) {
    return failure("bad_request", r.error());
  }
  if (net_ == nullptr) {
    return failure("NET_UNAVAILABLE");
  }
  if (!is_idle(net_->state().phase)) {
    return failure("ALREADY_ACTIVE");
  }
  clear_session();
  if (const auto err = net_->join(name, address, static_cast<std::uint16_t>(port))) {
    return failure(err->code, err->detail);
  }
  return ipc::Reply{true, {}, snapshot()};
}

ipc::Reply MenuRoutes::route_ready(const Value& fields) {
  const Value* field = fields.find("ready");
  const auto ready = field != nullptr ? field->as_boolean() : std::nullopt;
  if (!ready) {
    return failure("bad_request", "ready");
  }
  if (net_ == nullptr) {
    return failure("NET_UNAVAILABLE");
  }
  net_->set_ready(*ready);
  return ipc::Reply{true, {}, snapshot()};
}

ipc::Reply MenuRoutes::route_mod_status(const Value& fields) {
  Reader r;
  MenuModStatus status;
  std::int64_t completed = 0;
  std::int64_t total = 0;
  constexpr std::int64_t kU32 = std::numeric_limits<std::uint32_t>::max();
  r.string(fields, "state", "", status.state, true, false);
  r.integer(fields, "completed", "", 0, kU32, completed);
  r.integer(fields, "total", "", 0, kU32, total);
  r.string(fields, "active", "", status.active);
  r.strings(fields, "errors", "", status.errors, kMaxListLength, false);
  if (r.failed()) {
    return failure("bad_request", r.error());
  }
  status.completed = static_cast<std::uint32_t>(completed);
  status.total = static_cast<std::uint32_t>(total);
  const auto converted = to_sync_status(status);
  if (!converted.has_value()) {
    return failure("bad_request", "state");
  }
  self_status_ = status;
  if (net_ != nullptr) {
    net_->report_mod_status(converted->status);
  }
  return ipc::Reply{true, {}, snapshot()};
}

void MenuRoutes::clear_session() {
  host_.reset();
  last_error_.reset();
  last_blockers_.clear();
  self_status_.reset();
  change_.reset();
  change_error_.reset();
}

ipc::Reply MenuRoutes::route_change_save(const Value& fields) {
  Reader r;
  ChangeState change;
  if (const Value* save = fields.find("save"); save != nullptr && save->is_table()) {
    r.string(*save, "name", "save", change.save_name, true, false);
  } else {
    r.fail("save");
  }
  const Value* manifest = fields.find("manifest");
  if (manifest == nullptr || !manifest->is_table()) {
    r.fail("manifest");
  }
  if (r.failed() || manifest == nullptr) {
    return failure("bad_request", r.error());
  }
  ManifestParse parsed = manifest_from_value(*manifest);
  if (!parsed.manifest) {
    return failure("bad_request", "manifest." + parsed.error);
  }
  change.menu = std::move(*parsed.manifest);
  if (!to_host_request(change.menu).has_value()) {
    return failure("MANIFEST_INVALID", "mods");
  }
  if (net_ == nullptr) {
    return failure("NET_UNAVAILABLE");
  }
  const IMenuLobbyNet::State st = net_->state();
  if (!host_.has_value() || !host_->started || st.role != "host" || st.phase != "lobby" ||
      st.start_requested) {
    return failure("bad_request", "not in a lobby");
  }
  change_ = std::move(change);
  change_error_.reset();
  advance_change();
  if (!change_.has_value() && change_error_.has_value()) {
    ipc::Reply reply = failure(change_error_->code, change_error_->detail);
    change_error_.reset();
    return reply;
  }
  return ipc::Reply{true, {}, snapshot()};
}

void MenuRoutes::advance_change() {
  if (!change_.has_value()) {
    return;
  }
  const auto request = to_host_request(change_->menu);
  if (!request.has_value() || net_ == nullptr) {
    change_error_ = LobbyError{request.has_value() ? "NET_UNAVAILABLE" : "MANIFEST_INVALID",
                               request.has_value() ? "" : "mods"};
    change_.reset();
    return;
  }
  mf3::core::BuildOutcome outcome = mf3::core::build_host_manifest(sha_, index_, *request);
  if (!outcome.blockers.empty()) {
    const mf3::core::SyncIssue& first = outcome.blockers.front();
    change_error_ = LobbyError{std::string(mf3::core::to_string(first.code)), first.mod_id};
    change_.reset();
    return;
  }
  if (outcome.pending) {
    return;  // asked again on the next call, while the index worker hashes
  }
  if (const auto err = net_->change_save(change_->save_name, outcome.manifest)) {
    change_error_ = *err;
    change_.reset();
    return;
  }
  if (host_.has_value()) {
    host_->menu = std::move(change_->menu);
    host_->params.save_name = change_->save_name;
    host_->built = std::move(outcome.manifest);
  }
  change_.reset();
}

void MenuRoutes::advance_host() {
  if (!host_.has_value()) {
    return;
  }
  if (host_->started) {
    // the session ended on the network side: forget the host state with it
    if (net_ == nullptr || is_idle(net_->state().phase)) {
      host_.reset();
    }
    return;
  }
  const auto request = to_host_request(host_->menu);
  if (!request.has_value()) {
    last_error_ = LobbyError{"MANIFEST_INVALID", "mods"};
    host_.reset();
    return;
  }
  mf3::core::BuildOutcome outcome = mf3::core::build_host_manifest(sha_, index_, *request);
  if (!outcome.blockers.empty()) {
    const mf3::core::SyncIssue& first = outcome.blockers.front();
    last_error_ = LobbyError{std::string(mf3::core::to_string(first.code)), first.mod_id};
    last_blockers_ = std::move(outcome.blockers);
    host_.reset();
    return;
  }
  if (outcome.pending) {
    return;  // asked again on the next call, while the index worker hashes
  }
  host_->built = std::move(outcome.manifest);
  if (net_ == nullptr) {
    last_error_ = LobbyError{"NET_UNAVAILABLE", ""};
    host_.reset();
    return;
  }
  if (const auto err = net_->host(host_->params, *host_->built)) {
    last_error_ = *err;
    host_.reset();
    return;
  }
  host_->started = true;
}

Value MenuRoutes::snapshot() const {
  IMenuLobbyNet::State st;
  if (net_ != nullptr) {
    st = net_->state();
  }
  const bool pending_host = host_.has_value() && !host_->started;
  Value out;
  out.set("phase", Value::string(pending_host ? "hosting" : st.phase));
  const std::string role = pending_host ? "host" : st.role;
  if (!role.empty()) {
    out.set("role", Value::string(role));
  }
  if (pending_host) {
    out.set("manifest_pending", Value::boolean(true));
  }

  const std::optional<LobbyError>& error = st.error ? st.error : last_error_;
  if (error) {
    Value e;
    e.set("code", Value::string(error->code));
    if (!error->detail.empty()) {
      e.set("detail", Value::string(error->detail));
    }
    out.set("error", std::move(e));
  }

  Value players;
  std::int64_t i = 0;
  for (const IMenuLobbyNet::Player& p : st.players) {
    Value row;
    row.set("name", Value::string(p.name));
    row.set("ready", Value::boolean(p.ready));
    row.set("loaded", Value::boolean(p.loaded));
    row.set("self", Value::boolean(p.self));
    if (p.ping_ms >= 0) {
      row.set("ping_ms", Value::integer(p.ping_ms));
    }
    if (p.id != 0) {
      row.set("id", Value::integer(p.id));
    }
    if (p.mod_status) {
      row.set("mod_status", status_table(*p.mod_status));
    } else if (p.self && self_status_) {
      row.set("mod_status",
              status_table(self_status_->state, self_status_->completed, self_status_->total,
                           self_status_->active, self_status_->errors));
    }
    players.set(++i, std::move(row));
  }
  if (i > 0) {
    out.set("players", std::move(players));
  }

  const std::string& save_name = pending_host ? host_->params.save_name : st.save_name;
  if (!save_name.empty()) {
    Value save;
    save.set("name", Value::string(save_name));
    if (!st.save_match.empty()) {
      save.set("match", Value::string(st.save_match));
    }
    if (!st.save_stored_name.empty()) {
      save.set("stored", Value::string(st.save_stored_name));
    }
    if (!st.save_transfer.state.empty()) {
      Value transfer;
      transfer.set("state", Value::string(st.save_transfer.state));
      transfer.set("received",
                   Value::integer(static_cast<std::int64_t>(st.save_transfer.received)));
      transfer.set("total", Value::integer(static_cast<std::int64_t>(st.save_transfer.total)));
      if (!st.save_transfer.error.empty()) {
        transfer.set("error", Value::string(st.save_transfer.error));
      }
      save.set("transfer", std::move(transfer));
    }
    const bool changing = change_.has_value() || st.save_changing;
    if (changing) {
      save.set("changing", Value::boolean(true));
    }
    const std::optional<LobbyError>& change_error =
        change_error_ ? change_error_ : st.save_change_error;
    if (change_error && !changing) {
      Value e;
      e.set("code", Value::string(change_error->code));
      if (!change_error->detail.empty()) {
        e.set("detail", Value::string(change_error->detail));
      }
      save.set("change_error", std::move(e));
    }
    out.set("save", std::move(save));
  }

  if (st.manifest) {  // join: received; host: its own, replaced by a save change (D-131)
    out.set("manifest", to_value(to_menu_manifest(*st.manifest, st.manifest_rev)));
  } else if (host_.has_value() && host_->started && host_->built) {
    out.set("manifest", to_value(to_menu_manifest(*host_->built, 1)));
  }
  out.set("start_requested", Value::boolean(st.start_requested));
  out.set("session_start", Value::boolean(st.session_start));
  return out;
}

}  // namespace mf3::bridge
