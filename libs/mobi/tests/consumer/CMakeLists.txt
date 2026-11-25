# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

cmake_minimum_required(VERSION 3.25)
project(MobiConsumer LANGUAGES CXX)
find_package(mobi CONFIG REQUIRED)
add_executable(mobi_consumer main.cpp)
target_link_libraries(mobi_consumer PRIVATE mobi::core)
if(MSVC)
  target_compile_options(mobi_consumer PRIVATE /utf-8)
endif()
enable_testing()
add_test(NAME consumer.typed_error COMMAND mobi_consumer)
