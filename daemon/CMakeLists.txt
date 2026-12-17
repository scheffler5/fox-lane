# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20)
project(foxlane LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(nlohmann_json 3.11 REQUIRED)

add_executable(foxlane src/main.cpp)
target_include_directories(foxlane PRIVATE src)
target_link_libraries(foxlane PRIVATE nlohmann_json::nlohmann_json)
target_compile_options(foxlane PRIVATE -Wall -Wextra -Wpedantic)

option(FOXLANE_ASAN "Build with AddressSanitizer + UBSan" OFF)
if(FOXLANE_ASAN)
  target_compile_options(foxlane PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(foxlane PRIVATE -fsanitize=address,undefined)
endif()
