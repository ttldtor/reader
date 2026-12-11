# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

include(FetchContent)
set(PORTALS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(PORTALS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(PORTALS_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(PORTALS_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(PORTALS_BUILD_WASM_GALLERY OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(PUGIXML_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LEXBOR_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(LEXBOR_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(LEXBOR_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LEXBOR_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)

set(READER_PORTALS_PROVIDER "PACKAGE" CACHE STRING "Portals provider: PACKAGE (installed SDK) or SOURCE (development checkout)")
set_property(CACHE READER_PORTALS_PROVIDER PROPERTY STRINGS PACKAGE SOURCE)
set(READER_PORTALS_SOURCE_DIR "" CACHE PATH "Portals development checkout for the SOURCE provider")

if(READER_PORTALS_PROVIDER STREQUAL "PACKAGE")
  # The shipping host is qualified against exported SDK targets, not private source headers.
  find_package(Portals 0.2 CONFIG REQUIRED COMPONENTS sixel)
  # Package versions alone do not describe the optional document API surface.
  include(CheckCXXSourceCompiles)
  function(reader_check_portals_sdk)
    set(CMAKE_REQUIRED_LIBRARIES portals::core)
    check_cxx_source_compiles("#include <portals/ui_mixed_document.hpp>
#include <portals/ui_image_viewport.hpp>
#include <portals/managed.hpp>
int main() {
  portals::MixedParagraphFormat paragraph;
  portals::ImageViewportSettings image;
  portals::MixedDocumentViewConfig view;
  view.imageMaxWidth = 1280; view.imageUpscale = false; view.imageCentered = true;
  auto select = &portals::selectMixedDocumentLink;
  auto remaps = &portals::MixedDocumentSource::remapsAnchors;
  static_assert(requires(portals::ManagedScene &owner, portals::ApplicationScene &delegate,
                        portals::ApplicationTerminal &terminal) { owner.run(delegate, terminal); });
  (void)image; (void)select; (void)remaps;
  return paragraph.tabColumns == 0;
}" READER_PORTALS_SDK_API)
    if(NOT READER_PORTALS_SDK_API)
      message(FATAL_ERROR "The selected Portals SDK lacks mixed-document paragraph/image policy, link-selection, managed delegate-run or image-viewport APIs. Install a coherent SDK with SIXEL enabled and configure a fresh build directory.")
    endif()
    unset(READER_PORTALS_LOCAL_CONTEXT_API CACHE)
    check_cxx_source_compiles("#include <portals/mixed_document.hpp>
#include <type_traits>
int main() {
  portals::MixedAnchorResolution resolution;
  portals::MixedBlockContext context;
  context.previousBlockStart.reset();
  resolution.context = context;
  static_assert(std::is_same_v<decltype(portals::MixedDocumentSlice{}.blockContext()),
                               std::optional<portals::MixedBlockContext>>);
  auto checked = portals::MixedDocumentSlice{}.blockContext();
  return checked.has_value() ? 1 : 0;
}" READER_PORTALS_LOCAL_CONTEXT_API)
    if(NOT READER_PORTALS_LOCAL_CONTEXT_API)
      message(FATAL_ERROR "The selected Portals SDK lacks mixed-document block context for local navigation. Install a coherent SDK with SIXEL enabled and configure a fresh build directory.")
    endif()
  endfunction()
  reader_check_portals_sdk()

elseif(READER_PORTALS_PROVIDER STREQUAL "SOURCE")
  set(PORTALS_ENABLE_SIXEL ON CACHE BOOL "" FORCE)
  if(NOT READER_PORTALS_SOURCE_DIR)
    message(FATAL_ERROR "SOURCE requires READER_PORTALS_SOURCE_DIR containing the mixed-document and image-viewport APIs")
  endif()
  FetchContent_Declare(portals SOURCE_DIR "${READER_PORTALS_SOURCE_DIR}")
else()
  message(FATAL_ERROR "READER_PORTALS_PROVIDER must be PACKAGE or SOURCE")
endif()

FetchContent_Declare(pugixml
  URL https://codeload.github.com/zeux/pugixml/tar.gz/ee86beb30e4973f5feffe3ce63bfa4fbadf72f38
  URL_HASH SHA256=51c102d4187fac99daa38af281b0772c5e6c586f65004cdc63f8f2e011a21492)

FetchContent_Declare(lexbor
  URL https://codeload.github.com/lexbor/lexbor/tar.gz/e142a9b495064cd718cf442ffe23b51ea089d9d6
  URL_HASH SHA256=de42d7184c547a466f1b6f0998b5271b2c6b9a406dece64515337a8b5a2984ee)

# Standalone upstream miniz is MIT licensed; no libmobi wrapper is used.
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILD_FUZZERS OFF CACHE BOOL "" FORCE)
set(INSTALL_PROJECT OFF CACHE BOOL "" FORCE)
set(AMALGAMATE_SOURCES OFF CACHE BOOL "" FORCE)
set(BUILD_HEADER_ONLY OFF CACHE BOOL "" FORCE)
FetchContent_Declare(miniz
  URL https://codeload.github.com/richgel999/miniz/tar.gz/refs/tags/3.1.2
  URL_HASH SHA256=98468f8924934b723276680f85238b6c78bf1f8b49b4459cc9b7214a20e2e9fb)

FetchContent_Declare(stb
  URL https://codeload.github.com/nothings/stb/tar.gz/6b5799bae8a1fe3792691ef4b72ae26434c3e799
  URL_HASH SHA256=87e9ecd2d2e0cb8fa35bf5a93ea6ca3999595ea4f0a4738ed1aac0a34cbd4da9
  SOURCE_SUBDIR reader-no-cmake-subdirectory)

if(READER_PORTALS_PROVIDER STREQUAL "SOURCE")
  FetchContent_MakeAvailable(portals)
endif()
FetchContent_MakeAvailable(pugixml lexbor miniz stb)

FetchContent_Declare(lexilla
  URL https://codeload.github.com/ScintillaOrg/lexilla/tar.gz/4f0cf899f01497e7f45ab4c5ffee1cdbf27f86b8
  URL_HASH SHA256=00f322c3240b709e8c123866acc9d9c421fb56744f8eba821b290116cd686a4c
  SOURCE_SUBDIR reader-no-cmake-subdirectory)

FetchContent_Declare(scintilla
  URL https://codeload.github.com/mirror/scintilla/tar.gz/c4f161912f4afff81b0697f52f78ad7f0620ac25
  URL_HASH SHA256=a2c29f976062f3431efeed8c5b9ee49a0ee5a0fca328a9da272f3ec48e539b84
  SOURCE_SUBDIR reader-no-cmake-subdirectory)

FetchContent_MakeAvailable(lexilla scintilla)

# Native parser only; no md2html executable or browser dependency.
FetchContent_Declare(md4c
  URL https://codeload.github.com/mity/md4c/tar.gz/7fc1815a5eeba2af7d6120a76202bf59f3b6e6e4
  URL_HASH SHA256=924d9a5443b7fa44a341feb027ae7bfd5db7696278920b17474799dce06ed959
  SOURCE_SUBDIR reader-no-cmake-subdirectory)
FetchContent_MakeAvailable(md4c)
add_library(reader_md4c STATIC "${md4c_SOURCE_DIR}/src/md4c.c")
target_include_directories(reader_md4c PUBLIC "${md4c_SOURCE_DIR}/src")

# Only the 0BSD liblzma library is built; no XZ tools, scripts, getopt or tests.
foreach(option_name IN ITEMS TOOL_XZ TOOL_XZDEC TOOL_LZMADEC TOOL_LZMAINFO TOOL_SCRIPTS TOOL_SYMLINKS NLS DOC DOXYGEN)
  set(XZ_${option_name} OFF CACHE BOOL "" FORCE)
endforeach()
set(XZ_THREADS "no" CACHE STRING "" FORCE)
set(XZ_SANDBOX "no" CACHE STRING "" FORCE)
set(XZ_ENCODERS "" CACHE STRING "" FORCE)
set(XZ_MICROLZMA_ENCODER OFF CACHE BOOL "" FORCE)
set(XZ_MICROLZMA_DECODER OFF CACHE BOOL "" FORCE)
set(XZ_LZIP_DECODER OFF CACHE BOOL "" FORCE)
FetchContent_Declare(xz
  URL https://codeload.github.com/tukaani-project/xz/tar.gz/refs/tags/v5.8.4
  URL_HASH SHA256=b6b34c52e672e810d339db14e0c10b5b6f5f67a30d8d05cdac5d8cb4d82f78d5)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(xz)
# Upstream defines its getopt replacement target even with all tools disabled.
# Keep it out of the default build; nothing in Reader links this target.
set_property(TARGET libgnu PROPERTY EXCLUDE_FROM_ALL TRUE)
target_include_directories(liblzma INTERFACE "$<BUILD_INTERFACE:${xz_SOURCE_DIR}/src/liblzma/api>")

# BSD-licensed native RAR/RAR5 readers. Do not autodetect external codecs or crypto:
# in particular LZO, Nettle, libxml2 and iconv must not enter Reader's link graph.
foreach(option_name IN ITEMS WERROR MBEDTLS NETTLE OPENSSL MD LIBB2 LZ4 LZO LZMA ZSTD ZLIB BZip2
    LIBXML2 BSDXML EXPAT WIN32_XMLLITE PCREPOSIX PCRE2POSIX LIBGCC CNG TAR CPIO CAT UNZIP
    XATTR ACL ICONV TEST COVERAGE INSTALL CLANG_TIDY)
  set(ENABLE_${option_name} OFF CACHE BOOL "" FORCE)
endforeach()
set(POSIX_REGEX_LIB "NONE" CACHE STRING "" FORCE)
FetchContent_Declare(libarchive
  URL https://codeload.github.com/libarchive/libarchive/tar.gz/refs/tags/v3.8.11
  URL_HASH SHA256=6e9560b2e0659ff688c5efb7717a68bb06b28ef65a69addcd6c424eaf9c319b1)
FetchContent_MakeAvailable(libarchive)
target_compile_definitions(archive_static INTERFACE LIBARCHIVE_STATIC)

# Bind the pinned in-tree decoder directly instead of probing a system library.
# These macros enable libarchive's raw LZMA path; its tools/MT encoder remain disabled.
target_compile_definitions(archive_static PRIVATE HAVE_LIBLZMA=1 HAVE_LZMA_H=1)
target_link_libraries(archive_static liblzma)
include("${CMAKE_CURRENT_LIST_DIR}/LibarchiveSevenZip.cmake")
