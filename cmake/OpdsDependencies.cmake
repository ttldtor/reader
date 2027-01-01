# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

include(FetchContent)

set(READER_HTTP_CA_BUNDLE "" CACHE FILEPATH "Optional non-Windows CA bundle; empty uses platform detection")

# Use only the requested Boost modules and their transitive prerequisites.
# Mbed TLS is selected under its Apache-2.0 alternative.
function(reader_configure_http_dependencies)
  set(BUILD_SHARED_LIBS OFF)
  set(BUILD_TESTING OFF)
  set(BOOST_INCLUDE_LIBRARIES asio beast url)
  set(BOOST_SKIP_INSTALL_RULES ON)
  FetchContent_Declare(reader_boost
    URL https://github.com/boostorg/boost/releases/download/boost-1.93.0/boost-1.93.0-cmake.tar.xz
    URL_HASH SHA256=86e28244650fe9204838a7e74fd08e3a31ba4913cafe9cd9e4da30fa192646e5
    SYSTEM)
  FetchContent_MakeAvailable(reader_boost)

  add_library(reader_http_dependencies INTERFACE)
  target_link_libraries(reader_http_dependencies INTERFACE Boost::asio Boost::beast Boost::url Threads::Threads)
  if(WIN32)
    if(READER_HTTP_CA_BUNDLE)
      message(FATAL_ERROR "READER_HTTP_CA_BUNDLE is non-Windows only; Schannel uses the Windows trust store")
    endif()
    target_compile_definitions(reader_http_dependencies INTERFACE _WIN32_WINNT=0x0A00 NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(reader_http_dependencies INTERFACE secur32 crypt32 ws2_32)
  else()
    # Mbed TLS declares an older CMake minimum. Keep the parent choices
    # for its example programs and upstream test targets on a clean build.
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    set(ENABLE_PROGRAMS OFF)
    set(ENABLE_TESTING OFF)
    set(USE_SHARED_MBEDTLS_LIBRARY OFF)
    set(USE_STATIC_MBEDTLS_LIBRARY ON)
    set(MBEDTLS_FATAL_WARNINGS OFF)
    FetchContent_Declare(reader_mbedtls
      URL https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.6/mbedtls-3.6.6.tar.bz2
      URL_HASH SHA256=8fb65fae8dcae5840f793c0a334860a411f884cc537ea290ce1c52bb64ca007a)
    FetchContent_MakeAvailable(reader_mbedtls)
    if(TARGET test_suite_ctr_drbg OR TARGET ssl_client2)
      message(FATAL_ERROR "The OPDS dependency must build only Mbed TLS libraries")
    endif()
    # All Mbed TLS libraries and consumers must agree on the threading ABI.
    target_compile_definitions(mbedcrypto PUBLIC MBEDTLS_THREADING_C MBEDTLS_THREADING_PTHREAD)
    target_link_libraries(mbedcrypto PUBLIC Threads::Threads)
    target_link_libraries(reader_http_dependencies INTERFACE mbedtls mbedx509 mbedcrypto)
    if(READER_HTTP_CA_BUNDLE)
      if(NOT EXISTS "${READER_HTTP_CA_BUNDLE}" OR IS_DIRECTORY "${READER_HTTP_CA_BUNDLE}")
        message(FATAL_ERROR "READER_HTTP_CA_BUNDLE must name an existing CA bundle file")
      endif()
      target_compile_definitions(reader_http_dependencies INTERFACE READER_HTTP_CA_BUNDLE="${READER_HTTP_CA_BUNDLE}")
    endif()
  endif()
endfunction()

reader_configure_http_dependencies()
