find_package(Catch2 3 CONFIG REQUIRED)
include(Catch)

add_executable(mf3_core_tests
  core/test_api_cmd.cpp
  core/test_barrier.cpp
  core/test_byte_io.cpp
  core/test_frame.cpp
  core/test_handshake.cpp
  core/test_interfaces.cpp
  core/test_lockstep.cpp
  core/test_mod_sync_messages.cpp
  core/test_protocol.cpp
  core/test_resync_codec.cpp
  core/test_save_now.cpp
  core/test_save_provider.cpp
  core/test_sequencer.cpp
  core/test_state_sum.cpp
  core/test_types.cpp
  core/test_version.cpp)
target_link_libraries(mf3_core_tests PRIVATE mf3::core mf3_warnings Catch2::Catch2WithMain)
catch_discover_tests(mf3_core_tests)

add_executable(mf3_net_tests
  net/test_framed_connection.cpp
  net/test_lobby_save.cpp
  net/test_memory_transport.cpp
  net/test_mod_sync_lobby.cpp
  net/test_peer_loop.cpp
  net/test_resync.cpp
  net/test_tcp_transport.cpp)
target_include_directories(mf3_net_tests PRIVATE support)
target_link_libraries(mf3_net_tests PRIVATE mf3::net mf3_warnings Catch2::Catch2WithMain)
catch_discover_tests(mf3_net_tests)

add_executable(mf3_bridge_tests
  bridge/test_auto_mailbox.cpp
  bridge/test_build_gate.cpp
  bridge/test_command_capture.cpp
  bridge/test_command_resolver.cpp
  bridge/test_config.cpp
  bridge/test_determinism_resolver.cpp
  bridge/test_event_queue.cpp
  bridge/test_game_autosave_resolver.cpp
  bridge/test_handshake_hashes.cpp
  bridge/test_menu_ipc.cpp
  bridge/test_menu_mod_sync.cpp
  bridge/test_menu_routes.cpp
  bridge/test_menu_tile.cpp
  bridge/test_menu_tile_resolver.cpp
  bridge/test_mod_collect.cpp
  bridge/test_mod_json.cpp
  bridge/test_os_time.cpp
  bridge/test_package_index.cpp
  bridge/test_probe_report.cpp
  bridge/test_reseed.cpp
  bridge/test_save_provider.cpp
  bridge/test_symbol_resolver.cpp)
target_include_directories(mf3_bridge_tests PRIVATE support)
target_link_libraries(mf3_bridge_tests PRIVATE mf3::resolver mf3_warnings Catch2::Catch2WithMain)
catch_discover_tests(mf3_bridge_tests)

add_executable(mf3_sync_tests
  sync/test_autosave.cpp
  sync/test_command_gate.cpp
  sync/test_flight_recorder.cpp
  sync/test_lua_replay.cpp
  sync/test_pacing.cpp
  sync/test_resync_driver.cpp
  sync/test_sync_driver.cpp
  sync/test_world_sums.cpp)
target_include_directories(mf3_sync_tests PRIVATE support)
target_link_libraries(mf3_sync_tests PRIVATE mf3::sync mf3::resolver mf3_warnings Catch2::Catch2WithMain)
target_compile_definitions(mf3_sync_tests PRIVATE MF3_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tools/data")
catch_discover_tests(mf3_sync_tests)

add_executable(mf3_modset_tests
  modset/test_mod_manifest.cpp
  modset/test_mod_sync_build.cpp
  modset/test_mod_sync_codec.cpp
  modset/test_mod_sync_diff.cpp)
target_link_libraries(mf3_modset_tests PRIVATE mf3::core mf3_warnings Catch2::Catch2WithMain)
catch_discover_tests(mf3_modset_tests)

add_executable(mf3_modscan_tests modscan/test_lua_scan.cpp modscan/test_scan_directory.cpp)
target_link_libraries(mf3_modscan_tests PRIVATE mf3::modscan mf3_warnings Catch2::Catch2WithMain)
catch_discover_tests(mf3_modscan_tests)

if(WIN32)
  add_library(mf3_fake_chain SHARED proxy/fake_chain.cpp proxy/fake_chain.def)
  add_library(mf3_fake_bridge SHARED proxy/fake_bridge.cpp)
  foreach(double mf3_fake_chain mf3_fake_bridge)
    target_link_libraries(${double} PRIVATE mf3_warnings)
    if(MINGW)
      target_link_options(${double} PRIVATE -static)
    endif()
  endforeach()

  add_executable(mf3_proxy_tests proxy/test_version_proxy.cpp)
  target_link_libraries(mf3_proxy_tests PRIVATE mf3_warnings Catch2::Catch2WithMain)
  target_compile_definitions(mf3_proxy_tests PRIVATE
    MF3_PROXY_DLL="$<TARGET_FILE:mf3_version_proxy>"
    MF3_FAKE_CHAIN_DLL="$<TARGET_FILE:mf3_fake_chain>"
    MF3_FAKE_BRIDGE_DLL="$<TARGET_FILE:mf3_fake_bridge>")
  add_dependencies(mf3_proxy_tests mf3_version_proxy mf3_fake_chain mf3_fake_bridge)
  if(MINGW)
    target_link_options(mf3_proxy_tests PRIVATE -static)
    target_link_options(mf3_core_tests PRIVATE -static)
    target_link_options(mf3_net_tests PRIVATE -static)
    target_link_options(mf3_bridge_tests PRIVATE -static)
    target_link_options(mf3_sync_tests PRIVATE -static)
    target_link_options(mf3_modset_tests PRIVATE -static)
    target_link_options(mf3_modscan_tests PRIVATE -static)
  endif()
  catch_discover_tests(mf3_proxy_tests)

  add_executable(mf3_activate_tests bridge/test_activate.cpp bridge/test_command_log.cpp
    bridge/test_determinism_hooks.cpp bridge/test_menu_tile_hook.cpp bridge/test_os_hooks.cpp
    bridge/test_resync_bridge.cpp bridge/test_rotating_log.cpp)
  target_include_directories(mf3_activate_tests PRIVATE support)
  target_link_libraries(mf3_activate_tests PRIVATE mf3::activate mf3_warnings Catch2::Catch2WithMain)
  if(MINGW)
    target_link_options(mf3_activate_tests PRIVATE -static)
  endif()
  catch_discover_tests(mf3_activate_tests)

  add_executable(mf3_bcrypt_tests bridge/test_bcrypt_sha256.cpp)
  target_include_directories(mf3_bcrypt_tests PRIVATE support)
  target_link_libraries(mf3_bcrypt_tests PRIVATE mf3::bcrypt mf3_warnings Catch2::Catch2WithMain)
  if(MINGW)
    target_link_options(mf3_bcrypt_tests PRIVATE -static)
  endif()
  catch_discover_tests(mf3_bcrypt_tests)
endif()

add_executable(mf3_syncbridge_tests
  bridge/test_autosave_writer.cpp
  bridge/test_deferred_add.cpp
  bridge/test_flight_dump.cpp
  bridge/test_lua_bridge.cpp
  bridge/test_lobby_save_files.cpp
  bridge/test_menu_lobby_net.cpp
  bridge/test_menu_lobby_service.cpp
  bridge/test_sync_ports.cpp
  bridge/test_sync_runtime.cpp)
target_link_libraries(mf3_syncbridge_tests PRIVATE mf3::syncbridge mf3_warnings
  Catch2::Catch2WithMain)
if(MINGW)
  target_link_options(mf3_syncbridge_tests PRIVATE -static)
endif()
catch_discover_tests(mf3_syncbridge_tests)
