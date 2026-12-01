# mf3_modscan: static scan of mod Lua files (warning at session start) and its CLI.
# Portable, no dependency on the game.
add_library(mf3_modscan STATIC src/lua_scan.cpp src/scan_directory.cpp)
add_library(mf3::modscan ALIAS mf3_modscan)
target_include_directories(mf3_modscan PUBLIC include)
target_compile_features(mf3_modscan PUBLIC cxx_std_23)
target_link_libraries(mf3_modscan PRIVATE mf3_warnings)
mf3_enable_tidy(mf3_modscan)

add_executable(mf3_mod_scan src/main.cpp)
target_link_libraries(mf3_mod_scan PRIVATE mf3::modscan mf3_warnings)
if(MINGW)
  target_link_options(mf3_mod_scan PRIVATE -static)
endif()
