# mf3_net: transport-agnostic networking and lockstep session skeleton.
# Portable C++23, independent of game_bridge/mf3_bridge and OS socket APIs.
add_library(mf3_net STATIC
  src/codec.cpp
  src/memory_transport.cpp
  src/session.cpp)
add_library(mf3::net ALIAS mf3_net)

target_include_directories(mf3_net PUBLIC include)
target_compile_features(mf3_net PUBLIC cxx_std_23)
target_link_libraries(mf3_net
  PUBLIC mf3::core
  PRIVATE mf3_warnings)
mf3_enable_tidy(mf3_net)
