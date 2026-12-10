cmake_minimum_required(VERSION 3.16)
project(backscroll LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(BACKSCROLL_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

if(BACKSCROLL_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -g)
  add_link_options(-fsanitize=address,undefined)
endif()

find_package(Threads REQUIRED)

add_library(backscroll_core
  src/crc32.cpp
  src/bloom.cpp
  src/wal.cpp
  src/sstable.cpp
  src/db.cpp
  src/channel_log.cpp
  src/scenario.cpp
)
target_include_directories(backscroll_core PUBLIC include PRIVATE src)
target_compile_options(backscroll_core PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_link_libraries(backscroll_core PUBLIC Threads::Threads)

add_executable(backscroll src/cli.cpp src/bench.cpp)
target_include_directories(backscroll PRIVATE src)
target_compile_options(backscroll PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_link_libraries(backscroll PRIVATE backscroll_core)

add_executable(backscroll_tests
  tests/main.cpp
  tests/test_structures.cpp
  tests/test_storage.cpp
  tests/test_channel.cpp
)
target_compile_options(backscroll_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
target_link_libraries(backscroll_tests PRIVATE backscroll_core)

enable_testing()
add_test(NAME backscroll_tests COMMAND backscroll_tests)
add_test(NAME demo COMMAND backscroll demo --dir ${CMAKE_CURRENT_BINARY_DIR}/demo-data)
