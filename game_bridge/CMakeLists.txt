# Portable part of the bridge: tested on every platform.
find_package(Threads REQUIRED)
add_library(mf3_resolver STATIC
  src/build_gate.cpp
  src/command_capture.cpp
  src/config.cpp
  src/determinism.cpp
  src/handshake_hashes.cpp
  src/lua_ipc.cpp
  src/menu_tile.cpp
  src/mod_collect.cpp
  src/mod_json.cpp
  src/menu_ipc.cpp
  src/menu_mod_sync.cpp
  src/os_time.cpp
  src/menu_routes.cpp
  src/package_index.cpp
  src/probe_report.cpp
  src/reseed.cpp
  src/save_provider.cpp
  src/symbol_resolver.cpp)
add_library(mf3::resolver ALIAS mf3_resolver)
target_include_directories(mf3_resolver PUBLIC include)
target_link_libraries(mf3_resolver PUBLIC mf3::core Threads::Threads PRIVATE mf3_warnings)
mf3_enable_tidy(mf3_resolver)

# Game side of the lockstep stitch (deferral of Add, ports, runtime): portable, tested
# without the game. Linked into mf3_activate on Windows.
find_package(Threads REQUIRED)
add_library(mf3_syncbridge STATIC
  src/autosave_writer.cpp
  src/deferred_add.cpp
  src/flight_dump.cpp
  src/lua_bridge.cpp
  src/lobby_save_files.cpp
  src/menu_lobby_net.cpp
  src/menu_lobby_service.cpp
  src/sync_ports.cpp
  src/sync_runtime.cpp)
add_library(mf3::syncbridge ALIAS mf3_syncbridge)
target_include_directories(mf3_syncbridge PUBLIC include)
target_link_libraries(mf3_syncbridge
  PUBLIC mf3::resolver mf3::sync mf3::net Threads::Threads
  PRIVATE mf3_warnings)
mf3_enable_tidy(mf3_syncbridge)

if(WIN32)
  find_package(safetyhook CONFIG REQUIRED)

  # SHA-256 and streaming file hashing through BCrypt (Windows only).
  add_library(mf3_bcrypt STATIC src/bcrypt_sha256.cpp)
  add_library(mf3::bcrypt ALIAS mf3_bcrypt)
  target_link_libraries(mf3_bcrypt PUBLIC mf3::resolver bcrypt PRIVATE mf3_warnings)

  add_library(mf3_activate STATIC src/activate.cpp src/alloc_probe.cpp src/command_log.cpp
    src/determinism_hooks.cpp src/menu_tile_hook.cpp src/os_hooks.cpp src/resync_bridge.cpp
    src/rotating_log.cpp src/sync_hook.cpp)
  add_library(mf3::activate ALIAS mf3_activate)
  target_link_libraries(mf3_activate
    PUBLIC mf3::resolver mf3::syncbridge mf3::bcrypt
    PRIVATE safetyhook::safetyhook mf3_warnings)
  if(MINGW AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    # __try/__except around the GameTime getter (command_log.cpp) and HeapSize (alloc_probe.cpp).
    set_source_files_properties(src/command_log.cpp src/alloc_probe.cpp
      PROPERTIES COMPILE_OPTIONS "-fms-extensions;-Wno-language-extension-token")
  endif()

  add_library(mf3_bridge SHARED src/dllmain.cpp)
  set_target_properties(mf3_bridge PROPERTIES PREFIX "")
  target_link_libraries(mf3_bridge PRIVATE mf3::activate mf3_warnings)
  if(MINGW)
    target_link_options(mf3_bridge PRIVATE -static)
  endif()
endif()
