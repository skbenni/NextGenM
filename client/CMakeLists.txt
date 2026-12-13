# Host build of the NextGenM client core: library, tests and the desktop
# simulator (a fake "game" used for development and CI).
# The PS5 payload is built with its own Makefile (platforms/ps5).
cmake_minimum_required(VERSION 3.16)
project(nextgenm_client C)

enable_testing()

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  add_compile_options(-Wall -Wextra -Wno-unused-parameter)
endif()

add_library(ngm_core STATIC
  core/src/ngm_protocol.c
  core/src/ngm_net.c
  core/src/ngm_client.c
  core/src/ngm_serverlist.c
  core/src/ngm_menu.c)
target_include_directories(ngm_core PUBLIC core/include)
if(WIN32)
  target_link_libraries(ngm_core PUBLIC ws2_32)
else()
  target_link_libraries(ngm_core PUBLIC m)
endif()

add_executable(ngm_core_tests core/tests/test_core.c)
target_link_libraries(ngm_core_tests ngm_core)

add_executable(ngm-sim platforms/desktop-sim/main.c)
target_link_libraries(ngm-sim ngm_core)

# The PS5 command queue uses GCC/Clang atomics and can be host-tested on CI.
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  add_executable(ngm_ps5_queue_tests
    platforms/ps5/test_game_queue.c
    platforms/ps5/game_queue.c
    platforms/ps5/game_bridge.c)
  target_include_directories(ngm_ps5_queue_tests PRIVATE core/include platforms/ps5)
  add_test(NAME ps5_game_queue COMMAND ngm_ps5_queue_tests)
endif()

add_test(NAME core COMMAND ngm_core_tests)
