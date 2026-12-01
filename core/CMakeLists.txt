# mf3_core: portable C++23, no Windows or game-specific headers (see AGENTS.md).
find_package(zstd CONFIG REQUIRED)

add_library(mf3_core STATIC
  src/barrier.cpp
  src/frame.cpp
  src/handshake.cpp
  src/hash.cpp
  src/mod_manifest.cpp
  src/protocol.cpp
  src/resync_codec.cpp
  src/sequencer.cpp
  src/state_sum.cpp
  src/version.cpp)
add_library(mf3::core ALIAS mf3_core)

target_include_directories(mf3_core PUBLIC include)
target_compile_features(mf3_core PUBLIC cxx_std_23)
target_link_libraries(mf3_core PRIVATE mf3_warnings)
if(TARGET zstd::libzstd)
  target_link_libraries(mf3_core PRIVATE zstd::libzstd)
elseif(TARGET zstd::libzstd_static)
  target_link_libraries(mf3_core PRIVATE zstd::libzstd_static)
else()
  target_link_libraries(mf3_core PRIVATE zstd::libzstd_shared)
endif()
mf3_enable_tidy(mf3_core)
