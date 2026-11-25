# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

cmake_minimum_required(VERSION 3.25)
project(mobi VERSION 0.1.0 LANGUAGES CXX)
include(GNUInstallDirs)

option(MOBI_BUILD_DOCS "Build standalone MOBI API documentation" OFF)
option(MOBI_BUILD_TESTS "Build focused native MOBI parser tests" ${PROJECT_IS_TOP_LEVEL})
add_library(mobi_core STATIC src/book.cpp src/compression.cpp src/markup.cpp src/index.cpp src/kf8.cpp)
add_library(mobi::core ALIAS mobi_core)
set_target_properties(mobi_core PROPERTIES EXPORT_NAME core CXX_EXTENSIONS OFF)
target_compile_features(mobi_core PUBLIC cxx_std_23)
target_include_directories(mobi_core PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
if(MSVC)
  target_compile_options(mobi_core PRIVATE /W4 /permissive- /utf-8)
else()
  target_compile_options(mobi_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(MOBI_BUILD_TESTS)
  enable_testing()
  foreach(suite IN ITEMS core compression markup kf8 mutation)
    add_executable(mobi_${suite}_tests tests/${suite}_tests.cpp)
    target_link_libraries(mobi_${suite}_tests PRIVATE mobi::core)
    target_include_directories(mobi_${suite}_tests PRIVATE src)
    set_target_properties(mobi_${suite}_tests PROPERTIES CXX_EXTENSIONS OFF)
    if(MSVC)
      target_compile_options(mobi_${suite}_tests PRIVATE /utf-8)
    endif()
    add_test(NAME mobi.${suite} COMMAND mobi_${suite}_tests "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    set_tests_properties(mobi.${suite} PROPERTIES TIMEOUT 30)
  endforeach()
endif()

include(CMakePackageConfigHelpers)
install(TARGETS mobi_core EXPORT mobiTargets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(FILES LICENSE.txt NOTICE.md DESTINATION ${CMAKE_INSTALL_DATADIR}/mobi)
install(FILES licenses/foliate-js-LICENSE.txt DESTINATION ${CMAKE_INSTALL_DATADIR}/mobi/licenses)
install(EXPORT mobiTargets FILE mobiTargets.cmake NAMESPACE mobi::
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mobi)
configure_package_config_file(cmake/mobiConfig.cmake.in "${CMAKE_CURRENT_BINARY_DIR}/mobiConfig.cmake"
  INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mobi)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/mobiConfigVersion.cmake"
  VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/mobiConfig.cmake"
  "${CMAKE_CURRENT_BINARY_DIR}/mobiConfigVersion.cmake" DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mobi)

if(MOBI_BUILD_DOCS)
  find_package(Doxygen REQUIRED)
  configure_file(cmake/Doxyfile.in "${CMAKE_CURRENT_BINARY_DIR}/Doxyfile" @ONLY)
  add_custom_target(mobi_docs COMMAND "${DOXYGEN_EXECUTABLE}" "${CMAKE_CURRENT_BINARY_DIR}/Doxyfile"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/docs/html/licenses"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
      "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE.txt"
      "${CMAKE_CURRENT_BINARY_DIR}/docs/html/LICENSE.txt"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
      "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE.txt"
      "${CMAKE_CURRENT_BINARY_DIR}/docs/html/licenses/mobi-LICENSE.txt"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
      "${CMAKE_CURRENT_SOURCE_DIR}/licenses/foliate-js-LICENSE.txt"
      "${CMAKE_CURRENT_BINARY_DIR}/docs/html/licenses/foliate-js-LICENSE.txt"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" VERBATIM)
endif()
