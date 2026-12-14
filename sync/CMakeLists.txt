# mf3_sync: portable glue between the game bridge and the lockstep session
# (command gate, tick driver, flight recorder). No Windows or game headers.
add_library(mf3_sync STATIC
  src/autosave.cpp
  src/command_gate.cpp
  src/flight_recorder.cpp
  src/lua_replay.cpp
  src/peer_ports.cpp
  src/sync_driver.cpp
  src/tick_pacing.cpp
  src/tick_stepper.cpp
  src/world_sums.cpp)
add_library(mf3::sync ALIAS mf3_sync)

target_include_directories(mf3_sync PUBLIC include)
target_compile_features(mf3_sync PUBLIC cxx_std_23)
target_link_libraries(mf3_sync
  PUBLIC mf3::core mf3::net mf3::resolver
  PRIVATE mf3_warnings)
mf3_enable_tidy(mf3_sync)
