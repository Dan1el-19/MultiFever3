# version.dll proxy: loads mf3_bridge.dll and forwards every export.
add_library(mf3_version_proxy SHARED version_proxy.cpp version.def)
set_target_properties(mf3_version_proxy PROPERTIES OUTPUT_NAME version PREFIX "")
target_compile_features(mf3_version_proxy PRIVATE cxx_std_23)
target_link_libraries(mf3_version_proxy PRIVATE mf3_warnings)
if(MINGW)
  target_link_options(mf3_version_proxy PRIVATE -static)
endif()
