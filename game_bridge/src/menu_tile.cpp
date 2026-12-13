#include "mf3/bridge/menu_tile.hpp"

#include <cstring>

namespace mf3::bridge {

bool is_main_menu_chunk(const char* chunkname) noexcept {
  if (chunkname == nullptr) return false;
  const std::size_t len = std::strlen(chunkname);
  if (len < kMainMenuChunkSuffix.size()) return false;
  return std::memcmp(chunkname + (len - kMainMenuChunkSuffix.size()), kMainMenuChunkSuffix.data(),
                     kMainMenuChunkSuffix.size()) == 0;
}

bool lua_load_mode_allows_text(const char* mode) noexcept {
  return mode == nullptr || std::strchr(mode, 't') != nullptr;
}

bool is_menu_probe_chunk(const char* chunkname) noexcept {
  return chunkname != nullptr && std::strstr(chunkname, "gui/menu/") != nullptr;
}

const char* menu_prefix_reader(void* lua_state, void* user_data, std::size_t* size) {
  if (size == nullptr) return nullptr;
  if (user_data == nullptr) {
    *size = 0;
    return nullptr;
  }
  auto* st = static_cast<PrefixReaderState*>(user_data);
  if (st->stage == 0) {
    std::size_t orig_sz = 0;
    const char* orig_buf =
        st->orig_reader != nullptr ? st->orig_reader(lua_state, st->orig_data, &orig_sz) : nullptr;
    if (orig_buf == nullptr || orig_sz == 0) {
      st->stage = 2;
      *size = orig_sz;
      return orig_buf;
    }
    st->first_byte = static_cast<std::uint8_t>(orig_buf[0]);
    st->first_sz = orig_sz;
    st->has_first_byte = true;
    if (st->first_byte == kLuaBytecodeSignature) {
      st->skipped_bytecode = true;
      st->stage = 2;
      *size = orig_sz;
      return orig_buf;
    }
    if (orig_sz >= kLoaderStubStart.size() &&
        std::memcmp(orig_buf, kLoaderStubStart.data(), kLoaderStubStart.size()) == 0) {
      st->skipped_stub = true;
      st->stage = 2;
      *size = orig_sz;
      return orig_buf;
    }
    if (st->prefix == nullptr || st->prefix_len == 0) {
      st->stage = 2;
      *size = orig_sz;
      return orig_buf;
    }
    st->first_buf = orig_buf;
    st->first_sz = orig_sz;
    st->stage = 1;
    st->injected = true;
    *size = st->prefix_len;
    return st->prefix;
  }
  if (st->stage == 1) {
    st->stage = 2;
    *size = st->first_sz;
    return st->first_buf;
  }
  if (st->orig_reader == nullptr) {
    *size = 0;
    return nullptr;
  }
  return st->orig_reader(lua_state, st->orig_data, size);
}

std::string_view menu_tile_prefix() noexcept {
  // Single line (no CR/LF) so line numbers in gui/menu/main_menu.tl stay unchanged.
  // Wrapped in `do ... end;` with local-only bindings so zero globals are created.
  static constexpr std::string_view kPrefix =
      "do local _p=pcall;if type(_p)==\"function\" then _p(function() "
      "local _rq=require;"
      "local function _tx(body) "
      "if type(os)==\"table\" and type(os.getenv)==\"function\" then "
      "return os.getenv(\"__MF3_IPC_v1__:\"..tostring(#body)..\":\"..body) end "
      "return nil end;"
      "local function _log(msg) "
      "local _r=_tx(\"auto.log:\"..msg);if _r==nil and type(print)==\"function\" then "
      "_p(print,\"MF3MENU \"..msg) end end;"
      "local function _sr(path) "
      "local _st=_ug_filePathRequireStack;"
      "local _sn=type(_st)==\"table\" and #_st or 0;"
      "local _om=_currentModIdTr;"
      "local _ok,_res=_p(_rq,path);"
      "if not _ok then "
      "if type(_ug_filePathRequireStack)==\"table\" then "
      "while #_ug_filePathRequireStack>_sn do "
      "_ug_filePathRequireStack[#_ug_filePathRequireStack]=nil end end;"
      "_currentModIdTr=_om;error(_res,0) end;"
      "return _res end;"
      "local _ok,_m=_p(_sr,\"mf3_menu_1::/mf3_menu.lua\");"
      "if not _ok then _log(\"menu_tile require failed: \"..tostring(_m));return end;"
      "if type(_m)==\"table\" and type(_m.install)==\"function\" then "
      "local _dok,_det=_p(function() return api.gui.react.detail end);"
      "local _cok,_clk=_p(function() return os.clock end);"
      "local _io,_rp=_p(_m.install,{"
      "load=function(name) return _sr(\"mf3_menu_1::/\"..name..\".lua\") end,"
      "app=app,api=api,detail=_dok and _det or nil,react=_react,"
      "transport=_tx,clock=_cok and _clk or nil,log=_log});"
      "local _okf=_io and type(_rp)==\"table\" and _rp.ok;"
      "local _stg=type(_rp)==\"table\" and tostring(_rp.stage) or \"-\";"
      "local _rsn=not _io and tostring(_rp) or (type(_rp)==\"table\" and tostring(_rp.reason or "
      "_rp.ui_reason or \"ok\") or \"-\");"
      "if _io and type(_rp)==\"table\" then "
      "if _rp.ui_reason~=nil then _rsn=_rsn..\" ui_reason=\"..tostring(_rp.ui_reason) end;"
      "if _rp.kit_reason~=nil then _rsn=_rsn..\" kit_reason=\"..tostring(_rp.kit_reason) end end;"
      "_log(\"menu_tile install ok=\"..tostring(_okf)..\" stage=\".._stg..\" reason=\".._rsn) "
      "end end) end end; ";
  return kPrefix;
}

std::string_view menu_probe_m4_prefix() noexcept {
  // Single line (no CR/LF), zero globals, log-only probe M4 (docs/research/menu_tile.md §7).
  static constexpr std::string_view kProbe =
      "do local _p=pcall;if type(_p)==\"function\" then _p(function() "
      "local function _tx(body) "
      "if type(os)==\"table\" and type(os.getenv)==\"function\" then "
      "return os.getenv(\"__MF3_IPC_v1__:\"..tostring(#body)..\":\"..body) end "
      "return nil end;"
      "local function _out(msg) "
      "local _r=_tx(\"auto.log:\"..msg);"
      "if type(print)==\"function\" then _p(print,\"MF3_M4 \"..msg) end "
      "return _r end;"
      "local _ok1,_det=_p(function() return api.gui.react.detail end);"
      "local _ok2,_mrid=_p(function() return api.gui.react.detail.makeRecipeId end);"
      "local _ok3,_rr=_p(function() return _react.recipeReplace end);"
      "local _ok4,_or=_p(function() return _react.originalRecipeFn end);"
      "local _ok5,_ra=_p(function() return _react.recipeReplacementAllowed end);"
      "local _ok6,_io=_p(function() return package.loaded.io end);"
      "local _ok7,_mh=_p(function() return api.modhub end);"
      "local _w=false;"
      "if _ok3 and type(_rr)==\"table\" then "
      "local _wok=_p(function() local _k=\"__mf3_m4_probe\";_rr[_k]=1;_w=(_rr[_k]==1);_rr[_k]=nil "
      "end);"
      "if not _wok then _w=false end end;"
      "local _ping=_tx(\"ping\");"
      "local _st=_ug_filePathRequireStack;"
      "local _sn=type(_st)==\"table\" and #_st or -1;"
      "local _mt=type(getmetatable)==\"function\" and (getmetatable(_G)~=nil) or false;"
      "_out(\"M4 env: pcall=\"..type(pcall)..\" req=\"..type(require)..\" "
      "ug_req=\"..type(ug_require).."
      "\" print=\"..type(print)..\" app=\"..type(app)..\" api=\"..type(api)..\" "
      "_react=\"..type(_react).."
      "\" os=\"..type(os)..\" pkg=\"..type(package)..\" env_eq_g=\"..tostring(_ENV==_G)..\" "
      "strict_mt=\"..tostring(_mt));"
      "_out(\"M4 react: detail=\"..(_ok1 and type(_det) or \"err\")..\" makeRecipeId=\"..(_ok2 and "
      "type(_mrid) or \"err\").."
      "\" recipeReplace=\"..(_ok3 and type(_rr) or \"err\")..\" origFn=\"..(_ok4 and type(_or) or "
      "\"err\").."
      "\" allowed=\"..(_ok5 and tostring(_ra) or \"err\")..\" writable=\"..tostring(_w)..\" "
      "modhub=\"..(_ok7 and type(_mh) or \"err\"));"
      "_out(\"M4 os_ipc: io=\"..(_ok6 and type(_io) or \"err\").."
      "\" getenv=\"..(type(os)==\"table\" and type(os.getenv) or \"nil\").."
      "\" time=\"..(type(os)==\"table\" and type(os.time) or \"nil\").."
      "\" clock=\"..(type(os)==\"table\" and type(os.clock) or \"nil\").."
      "\" ping=\"..tostring(_ping)..\" stack_n=\"..tostring(_sn)..\" "
      "modIdTr=\"..tostring(_currentModIdTr));"
      "local function _try(label,fn) "
      "if type(fn)~=\"function\" then _out(\"M4 \"..label..\": no_fn\");return false end;"
      "local _s=_ug_filePathRequireStack;local _n=type(_s)==\"table\" and #_s or 0;local "
      "_m=_currentModIdTr;"
      "local _ok,_res=_p(fn,\"mf3_menu_1::/mf3_menu.lua\");"
      "if not _ok then "
      "if type(_ug_filePathRequireStack)==\"table\" then "
      "while #_ug_filePathRequireStack>_n do "
      "_ug_filePathRequireStack[#_ug_filePathRequireStack]=nil end end;"
      "_currentModIdTr=_m;"
      "_out(\"M4 \"..label..\": FAIL err=\"..tostring(_res)..\" "
      "stack_after=\"..tostring(type(_ug_filePathRequireStack)==\"table\" and "
      "#_ug_filePathRequireStack or -1));"
      "return false end;"
      "_out(\"M4 \"..label..\": OK type=\"..type(_res)..\" "
      "has_install=\"..tostring(type(_res)==\"table\" and type(_res.install)==\"function\"));"
      "return true end;"
      "if not _try(\"require\",require) then _try(\"ug_require\",ug_require) end "
      "end) end end; ";
  return kProbe;
}

}  // namespace mf3::bridge
