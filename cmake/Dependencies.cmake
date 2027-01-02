# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

include(FetchContent)
include("${CMAKE_CURRENT_LIST_DIR}/EncodingDependencies.cmake")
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
  find_package(Portals 0.16.0 CONFIG REQUIRED COMPONENTS sixel)
  # Package versions alone do not describe the optional document API surface.
  include(CheckCXXSourceCompiles)
  function(reader_check_portals_sdk)
    set(CMAKE_REQUIRED_LIBRARIES portals::core)
    unset(READER_PORTALS_CODE_SYNTAX_API CACHE)
    check_cxx_source_compiles("#include <portals/code_syntax.hpp>
#include <portals/document_view.hpp>
int main() {
 portals::DocumentViewConfig config;
 config.codeSyntax.emplace().language = portals::findCodeLanguage(\"d\");
 portals::DocumentViewStatus status;
 status.sourceHighlighting = false;
 config.decoder.recognizeBom = false;
 portals::ByteDocumentCapabilities capabilities{true, true, true, true};
 portals::CodeSyntaxPreviewOptions preview{.language = config.codeSyntax->language};
 auto root = portals::SourceBudget::create();
 if (!root || !capabilities.independentReadSessions) return 2;
 auto empty = portals::previewCodeSyntax({}, *root, preview, {});
 if (!empty) return 3;
 auto invalid = portals::CodeSyntaxDocument::create({}, {});
 return invalid || config.codeSyntax->language == nullptr || !status.codeLanguage.empty();
}
" READER_PORTALS_CODE_SYNTAX_API)
    if(NOT READER_PORTALS_CODE_SYNTAX_API)
      message(FATAL_ERROR "Shared bounded source and embedded code require a coherent Portals code-syntax SDK. Install matching worker and managed-view headers and libraries before configuring Reader.")
    endif()

    unset(READER_PORTALS_CODE_STYLES_API CACHE)
    check_cxx_source_compiles("#include <portals/code_language.hpp>
int main() {
 auto keywords = portals::codeLanguageKeywords(\"d\");
 auto aliases = portals::codeLanguageAliases();
 return portals::findCodeLanguage(\"d\") == nullptr || keywords.empty() || aliases.empty() ||
        portals::codeStyleRole(\"d\", 6) != \"syntax.keyword\";
}
" READER_PORTALS_CODE_STYLES_API)
    if(NOT READER_PORTALS_CODE_STYLES_API)
      message(FATAL_ERROR "Shared source and embedded code styles require matching Portals code-language headers and libraries. Install the coherent SDK before configuring Reader.")
    endif()

    unset(READER_PORTALS_BOUNDED_TABLE_API CACHE)
    check_cxx_source_compiles("#include <portals/document_encoding.hpp>
#include <portals/document_source.hpp>
int main() {
  portals::DocumentDecoderOptions options;
  options.rejectNul = true;
  options.policy = portals::DocumentDecodePolicy::STRICT_MODE;
  portals::DocumentDecoder decoder(options);
  portals::ByteDocumentCapabilities capabilities;
  capabilities.readSessions = true;
  portals::DocumentReadBatch *batch = nullptr;
  return decoder.bomMismatch() || !capabilities.readSessions || batch != nullptr;
}" READER_PORTALS_BOUNDED_TABLE_API)
    if(NOT READER_PORTALS_BOUNDED_TABLE_API)
      message(FATAL_ERROR "CSV/TSV and bounded text reading require a coherent Portals SDK with sealed document read batches and decoded-NUL rejection. Install matching headers and libraries before configuring Reader.")
    endif()
    unset(READER_PORTALS_TEXT_ANNOTATIONS_API CACHE)
    check_cxx_source_compiles("#include <portals/text_annotations.hpp>
int main() {
  auto budget = portals::SourceBudget::create();
  if (!budget) return 1;
  auto slot = portals::TextAnnotationSlot::create(*budget);
  if (!slot) return 1;
  portals::TextAnnotationKey key;
  auto current = slot->current(key);
  auto capacity = portals::TextAnnotationBuilder::storageBytes(1, 32, 1);
  return current && capacity ? 0 : 1;
}" READER_PORTALS_TEXT_ANNOTATIONS_API)
    if(NOT READER_PORTALS_TEXT_ANNOTATIONS_API)
      message(FATAL_ERROR "The selected Portals SDK lacks the shared text-annotation snapshot, builder and qualified publication APIs. Install a coherent SDK containing those headers and libraries, then configure again.")
    endif()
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
    unset(READER_PORTALS_STRUCTURED_BLOCK_API CACHE)
    check_cxx_source_compiles("#include <portals/mixed_document.hpp>
#include <portals/mixed_document_view.hpp>
int main() {
  portals::MixedParagraphStructure structure;
  structure.table.emplace();
  structure.quoteDepth = 1;
  portals::MixedDocumentViewStatus status;
  auto append = &portals::MixedSliceBuilder::structuredText;
  return structure.table->cellCount + (status.table ? 1 : 0) + (append ? 0 : 1);
}" READER_PORTALS_STRUCTURED_BLOCK_API)
    if(NOT READER_PORTALS_STRUCTURED_BLOCK_API)
      message(FATAL_ERROR "The selected Portals SDK lacks structured mixed-document tables and source-preserving block decorations. Install a matching SDK or select an explicit development source checkout.")
    endif()
    unset(READER_PORTALS_SYNCHRONIZED_OUTPUT_API CACHE)
    check_cxx_source_compiles("#include <portals/scene_writer.hpp>
#include <portals/terminal.hpp>
int main() {
  portals::SceneFrameWriterOptions writer;
  portals::TerminalOptions terminal;
  writer.synchronized_updates = true;
  terminal.own_synchronized_output = true;
  return writer.synchronized_updates && terminal.own_synchronized_output ? 0 : 1;
}" READER_PORTALS_SYNCHRONIZED_OUTPUT_API)
    if(NOT READER_PORTALS_SYNCHRONIZED_OUTPUT_API)
      message(FATAL_ERROR "The selected Portals SDK lacks synchronized scene output and native cleanup ownership. Install a coherent SDK with SIXEL enabled and configure a fresh build directory.")
    endif()
    unset(READER_PORTALS_DEFAULT_COLORS_API CACHE)
    check_cxx_source_compiles("#include <portals/input.hpp>
#include <portals/terminal.hpp>
int main() {
  portals::NativeRasterProbeOptions probe;
  probe.query_default_colors = true;
  probe.default_color_timeout = std::chrono::milliseconds{100};
  portals::TerminalRasterCapabilities capabilities;
  capabilities.default_colors = portals::TerminalDefaultColors{{1, 2, 3}, {4, 5, 6}};
  portals::InputStep step;
  step.protocol_extent = portals::InputProtocolExtent{0, 1};
  return capabilities.default_colors && step.protocol_extent ? 0 : 1;
}" READER_PORTALS_DEFAULT_COLORS_API)
    if(NOT READER_PORTALS_DEFAULT_COLORS_API)
      message(FATAL_ERROR "The selected Portals SDK lacks bounded native default-color observations and protocol extents. Install a coherent SDK with SIXEL enabled and configure a fresh build directory.")
    endif()
    unset(READER_PORTALS_PRESENTATION_RETIRE_API CACHE)
    check_cxx_source_compiles("#include <portals/managed.hpp>
#include <portals/mixed_document_view.hpp>
int main() {
  using Update = std::expected<void, portals::ManagedError> (*)(portals::ManagedScene &,
    portals::Node<portals::MixedDocumentView>, std::shared_ptr<portals::MixedDocumentSource>,
    std::uint64_t, portals::MixedDocumentFrameRetention);
  auto replace = static_cast<Update>(&portals::setMixedDocumentModel);
  return replace ? 0 : 1;
}" READER_PORTALS_PRESENTATION_RETIRE_API)
    if(NOT READER_PORTALS_PRESENTATION_RETIRE_API)
      message(FATAL_ERROR "The selected Portals SDK lacks mixed-document presentation retirement. Install a coherent SDK with SIXEL enabled and configure a fresh build directory.")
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
    unset(READER_PORTALS_FILE_DIALOG_PRESENTATION_API CACHE)
    check_cxx_source_compiles("#include <portals/ui_file_dialog.hpp>
#include <portals/ui_image_viewport.hpp>
#include <portals/mixed_document.hpp>
int main() {
  portals::MixedParagraphFormat format;
  format.rowBackground = portals::RgbColor{1, 2, 3};
  using Replace = std::expected<void, portals::ManagedError> (*)(portals::ManagedScene &,
    portals::Node<portals::ImageViewport>, std::shared_ptr<portals::ImageViewportSource>,
    std::uint64_t, portals::ImageViewportFrameRetention);
  auto replace = static_cast<Replace>(&portals::setImageViewportSource);
  portals::ui::FileDialog chooser;
  portals::FileDialogOptions options;
  const auto locations = &portals::FileDialogBrowser::requestLocations;
  auto volatile paged = &portals::readFileDialogPage;
  portals::FileDialogPageRequest page;
  page.filter.clear();
  auto saved = chooser.checkpoint();
  auto restored = chooser.resume(portals::ui::FileDialogCheckpoint{});
  (void)saved;
  (void)restored;
  (void)locations;
  auto recipe = portals::ui::fileDialog(chooser, options, [](portals::FileDialogResult) {});
  return paged && replace && format.rowBackground && !chooser.opened() ? 0 : 1;
}" READER_PORTALS_FILE_DIALOG_PRESENTATION_API)
    if(NOT READER_PORTALS_FILE_DIALOG_PRESENTATION_API)
      message(FATAL_ERROR "The selected Portals SDK lacks full-row paragraph backgrounds, image frame retention or complete asynchronous file-dialog pagination with resize checkpoints. Install a coherent SDK with SIXEL enabled and configure again.")
    endif()
  endfunction()
  reader_check_portals_sdk()
  function(reader_check_hyphenation_sdk)
    set(CMAKE_REQUIRED_LIBRARIES portals::core)
    unset(READER_PORTALS_HYPHENATION_API CACHE)
    check_cxx_source_compiles("#include <portals/mixed_document.hpp>
#include <portals/text_hyphenation.hpp>
int main() {
  portals::MixedParagraphFormat format;
  format.hyphenation = portals::TextHyphenationLanguage::ENGLISH_US;
  auto word = portals::hyphenateWord(\"hyphenation\", format.hyphenation);
  return sizeof(word) == 0;
}" READER_PORTALS_HYPHENATION_API)
    if(NOT READER_PORTALS_HYPHENATION_API)
      message(FATAL_ERROR "Book typography requires a coherent Portals SDK with bounded word hyphenation and matching mixed-document headers/libraries. For development, select SOURCE with the matching checkout.")
    endif()
  endfunction()
  reader_check_hyphenation_sdk()

elseif(READER_PORTALS_PROVIDER STREQUAL "SOURCE")
  set(PORTALS_ENABLE_SIXEL ON CACHE BOOL "" FORCE)
  if(READER_ENABLE_NATIVE_MATH OR READER_ENABLE_NATIVE_DIAGRAMS OR READER_ENABLE_NATIVE_PLOTS)
    set(PORTALS_ENABLE_DRAWING ON CACHE BOOL "" FORCE)
  else()
    set(PORTALS_ENABLE_DRAWING OFF CACHE BOOL "" FORCE)
  endif()
  if(NOT READER_PORTALS_SOURCE_DIR)
    message(FATAL_ERROR "SOURCE requires READER_PORTALS_SOURCE_DIR containing the mixed-document and image-viewport APIs")
  endif()
  if(NOT EXISTS "${READER_PORTALS_SOURCE_DIR}/include/portals/text_annotations.hpp")
    message(FATAL_ERROR "The selected Portals source checkout lacks the shared text-annotation APIs")
  endif()
  FetchContent_Declare(portals SOURCE_DIR "${READER_PORTALS_SOURCE_DIR}")
else()
  message(FATAL_ERROR "READER_PORTALS_PROVIDER must be PACKAGE or SOURCE")
endif()

FetchContent_Declare(pugixml
  URL https://codeload.github.com/zeux/pugixml/tar.gz/ee86beb30e4973f5feffe3ce63bfa4fbadf72f38
  URL_HASH SHA256=51c102d4187fac99daa38af281b0772c5e6c586f65004cdc63f8f2e011a21492)

FetchContent_Declare(lexbor
  URL https://codeload.github.com/lexbor/lexbor/tar.gz/de30a79397f8db1c22bce2fd5a792d84fd065762
  URL_HASH SHA256=7ff8755afd64f5dc632d833ecf13e50ef80db1d050df8bdaee47e84ff93a302b)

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

# Keep JPEG 2000 decoding at the Reader boundary, outside the PDF parser.
# Do not configure tools, viewers, network services or a codec worker pool.
FetchContent_Declare(reader_openjpeg
  URL https://codeload.github.com/uclouvain/openjpeg/tar.gz/8314119b067c0fc77834731168daaebd379fdb12
  URL_HASH SHA256=e723e8babb2188e8743308842bb1bfc9809f0375cd964cfeac2fb17285094321
  SOURCE_SUBDIR reader-no-cmake-subdirectory)
FetchContent_MakeAvailable(reader_openjpeg)
block()
  set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
  foreach(flag IN ITEMS BUILD_TESTING BUILD_CODEC BUILD_DOC BUILD_JPIP BUILD_JAVA BUILD_VIEWER OPJ_USE_THREAD)
    set(${flag} OFF)
  endforeach()
  # Upstream sets two legacy cache paths for the entire parent build.
  # Preserve explicit parent output paths and CMake's per-target defaults.
  foreach(path IN ITEMS EXECUTABLE_OUTPUT_PATH LIBRARY_OUTPUT_PATH)
    if(NOT DEFINED CACHE{${path}})
      set(${path} "" CACHE PATH "Optional parent build output directory")
    endif()
  endforeach()
  add_subdirectory("${reader_openjpeg_SOURCE_DIR}" "${reader_openjpeg_BINARY_DIR}" EXCLUDE_FROM_ALL)
  target_include_directories(openjp2 SYSTEM INTERFACE
    "$<BUILD_INTERFACE:${reader_openjpeg_SOURCE_DIR}/src/lib/openjp2>"
    "$<BUILD_INTERFACE:${reader_openjpeg_BINARY_DIR}/src/lib/openjp2>")
endblock()

# Only the public-domain C amalgamation is built, without shell/build-system scripts.
FetchContent_Declare(reader_sqlite_source
  URL https://www.sqlite.org/2026/sqlite-amalgamation-3540100.zip
  URL_HASH SHA256=0a9c8e34352dad46006aa82836d5383bff9dc6bc9ce5a60553c05aa30e6ad1f9
  SOURCE_SUBDIR reader-no-cmake-subdirectory)
FetchContent_MakeAvailable(reader_sqlite_source)
add_library(reader_sqlite STATIC "${reader_sqlite_source_SOURCE_DIR}/sqlite3.c")
target_include_directories(reader_sqlite SYSTEM PUBLIC "${reader_sqlite_source_SOURCE_DIR}")
target_compile_definitions(reader_sqlite PRIVATE SQLITE_THREADSAFE=1 SQLITE_OMIT_LOAD_EXTENSION SQLITE_DQS=0
  SQLITE_DEFAULT_MEMSTATUS=0 SQLITE_TEMP_STORE=3)
set_target_properties(reader_sqlite PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)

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
