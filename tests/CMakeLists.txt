find_package(Catch2 3 CONFIG REQUIRED)
include(Catch)

add_executable(mf3_core_tests
  core/test_barrier.cpp
  core/test_byte_io.cpp
  core/test_frame.cpp
  core/test_handshake.cpp
  core/test_interfaces.cpp
  core/test_lockstep.cpp
  core/test_protocol.cpp
  core/test_sequencer.cpp
  core/test_state_sum.cpp
  core/test_version.cpp)
target_link_libraries(mf3_core_tests PRIVATE mf3::core mf3_warnings Catch2::Catch2WithMain)
catch_discover_tests(mf3_core_tests)
