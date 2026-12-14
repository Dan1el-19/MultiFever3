cmake_minimum_required(VERSION 3.25)

project(MultiFever3
  VERSION 0.1.0
  DESCRIPTION "Multiplayer mod for Transport Fever 3"
  LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(MF3_BUILD_TESTS "Build unit tests" ON)
option(MF3_CLANG_TIDY "Run clang-tidy during the build (Clang/GCC builds only)" OFF)
option(MF3_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer (Clang/GCC on Linux)" OFF)

# Common warning policy, applied to every mf3 target via mf3_warnings.
add_library(mf3_warnings INTERFACE)
if(WIN32)
  target_compile_definitions(mf3_warnings INTERFACE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
if(MSVC)
  target_compile_options(mf3_warnings INTERFACE /W4 /WX /permissive-)
else()
  target_compile_options(mf3_warnings INTERFACE -Wall -Wextra -Wpedantic -Werror)
endif()

# Sanitizers apply to every target (production code and tests), so the unit tests exercise the
# decoders and the lockstep queues under ASan and UBSan. Undefined behaviour aborts the test.
if(MF3_SANITIZE)
  if(MSVC OR WIN32)
    message(FATAL_ERROR "MF3_SANITIZE is supported on Linux with Clang or GCC only")
  endif()
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

# clang-tidy runs on production targets only (see mf3_enable_tidy), not on tests.
if(MF3_CLANG_TIDY)
  find_program(MF3_CLANG_TIDY_EXE NAMES clang-tidy REQUIRED)
endif()

function(mf3_enable_tidy target)
  if(MF3_CLANG_TIDY)
    set_target_properties(${target} PROPERTIES CXX_CLANG_TIDY "${MF3_CLANG_TIDY_EXE}")
  endif()
endfunction()

add_subdirectory(core)
add_subdirectory(net)
add_subdirectory(game_bridge)
add_subdirectory(sync)
add_subdirectory(tools/mod_scan)
if(WIN32)
  add_subdirectory(proxy)
  add_subdirectory(tools/resolve_check)
endif()

if(MF3_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
