# Host build of the NextGenM client core: library, tests and the desktop
# simulator (a fake "game" used for development and CI).
# The PS5 payload is built with its own Makefile (platforms/ps5).
cmake_minimum_required(VERSION 3.16)
project(nextgenm_client C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  add_compile_options(-Wall -Wextra -Wno-unused-parameter)
endif()

# Lua 5.4.7, unchanged (client/vendor/lua, MIT): core and safe libraries
# only, for client scripts.
file(GLOB NGM_LUA_SOURCES vendor/lua/*.c)
add_library(ngm_lua STATIC ${NGM_LUA_SOURCES})
target_include_directories(ngm_lua PUBLIC vendor/lua)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(ngm_lua PRIVATE -w -include ${CMAKE_CURRENT_SOURCE_DIR}/vendor/lua_ngm.h)
elseif(MSVC)
  target_compile_options(ngm_lua PRIVATE /FI${CMAKE_CURRENT_SOURCE_DIR}/vendor/lua_ngm.h)
endif()
if(NOT WIN32)
  target_link_libraries(ngm_lua PUBLIC m)
endif()

add_library(ngm_core STATIC
  core/src/ngm_protocol.c
  core/src/ngm_net.c
  core/src/ngm_client.c
  core/src/ngm_serverlist.c
  core/src/ngm_menu.c
  core/src/ngm_loco.c
  core/src/ngm_drive.c
  core/src/ngm_sha256.c
  core/src/ngm_value.c
  core/src/ngm_script.c
  core/src/ngm_crypto.c
  core/src/ngm_ipc.c)
target_include_directories(ngm_core PUBLIC core/include)
target_link_libraries(ngm_core PUBLIC ngm_lua)
if(WIN32)
  target_link_libraries(ngm_core PUBLIC ws2_32 bcrypt)
else()
  target_link_libraries(ngm_core PUBLIC m)
endif()

add_executable(ngm_core_tests core/tests/test_core.c)
target_link_libraries(ngm_core_tests ngm_core)

add_executable(ngm-sim platforms/desktop-sim/main.c)
target_link_libraries(ngm-sim ngm_core)

enable_testing()
add_test(NAME core COMMAND ngm_core_tests)
