# mf3_net: TCP / in-memory stream adapters, priority framing and lockstep
# host/client sessions built directly on top of mf3::core primitives.
# Independent of game_bridge/mf3_bridge.
add_library(mf3_net STATIC
  src/framed_connection.cpp
  src/lobby_save_transfer.cpp
  src/memory_transport.cpp
  src/session.cpp
  src/tcp_transport.cpp)
add_library(mf3::net ALIAS mf3_net)

target_include_directories(mf3_net PUBLIC include)
target_compile_features(mf3_net PUBLIC cxx_std_23)
target_link_libraries(mf3_net
  PUBLIC mf3::core
  PRIVATE mf3_warnings)
if(WIN32)
  target_link_libraries(mf3_net PRIVATE ws2_32)
endif()
mf3_enable_tidy(mf3_net)
