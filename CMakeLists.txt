cmake_minimum_required(VERSION 3.24)
project(Reader VERSION 0.1.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
option(READER_BUILD_TESTS "Build Reader focused tests" ON)
option(READER_BUILD_DOCS "Build API documentation with Doxygen" OFF)
include(cmake/Dependencies.cmake)
# Reader targets are added after their owned implementation units land.
