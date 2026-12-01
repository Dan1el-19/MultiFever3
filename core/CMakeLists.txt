# mf3_core: portable C++23, no Windows or game-specific headers (see AGENTS.md).
add_library(mf3_core STATIC
  src/barrier.cpp
  src/frame.cpp
  src/handshake.cpp
  src/mod_manifest.cpp
  src/protocol.cpp
  src/sequencer.cpp
  src/state_sum.cpp
  src/version.cpp)
add_library(mf3::core ALIAS mf3_core)

target_include_directories(mf3_core PUBLIC include)
target_compile_features(mf3_core PUBLIC cxx_std_23)
target_link_libraries(mf3_core PRIVATE mf3_warnings)
mf3_enable_tidy(mf3_core)
