# Reuse libmobi's single bundled miniz object for both MOBI and ZIP reading.
set(USE_ZLIB OFF CACHE BOOL "Use bundled miniz" FORCE)
set(USE_MINIZ ON CACHE BOOL "Build bundled miniz" FORCE)
set(USE_LIBXML2 OFF CACHE BOOL "Use internal XML writer" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build static libraries" FORCE)
set(TOOLS_STATIC ON CACHE BOOL "Build static libmobi tools" FORCE)

# The upstream wrapper disables ZIP declarations as well as its target flags.
set(_reader_miniz_header "${READER_LIBMOBI_SOURCE_DIR}/src/miniz.h")
file(READ "${_reader_miniz_header}" _reader_miniz_content)
string(REPLACE "/* ZIP reader enabled by Reader. */" "#define MINIZ_NO_ARCHIVE_APIS"
       _reader_miniz_original "${_reader_miniz_content}")
string(REPLACE "\r\n" "\n" _reader_miniz_original "${_reader_miniz_original}")
string(SHA256 _reader_miniz_hash "${_reader_miniz_original}")
# Exact wrapper shipped by libmobi commit 906274205c11944b628da1c553b255acb1af7c55.
if(NOT _reader_miniz_hash STREQUAL "06dba2ab8b4692efcd03a96fb026f8ea376328a83ff901f68ebf1413dd6d008a")
  message(FATAL_ERROR "Reader miniz patch does not match the pinned libmobi header")
endif()
if(_reader_miniz_content MATCHES "#define MINIZ_NO_ARCHIVE_APIS")
  string(REPLACE "#define MINIZ_NO_ARCHIVE_APIS" "/* ZIP reader enabled by Reader. */"
         _reader_miniz_content "${_reader_miniz_content}")
  file(WRITE "${_reader_miniz_header}" "${_reader_miniz_content}")
endif()

add_subdirectory("${READER_LIBMOBI_SOURCE_DIR}" "${READER_LIBMOBI_BINARY_DIR}" EXCLUDE_FROM_ALL)
get_target_property(_reader_miniz_definitions miniz COMPILE_DEFINITIONS)
list(REMOVE_ITEM _reader_miniz_definitions MINIZ_NO_ARCHIVE_APIS)
set_property(TARGET miniz PROPERTY COMPILE_DEFINITIONS "${_reader_miniz_definitions}")
set_property(DIRECTORY "${READER_LIBMOBI_SOURCE_DIR}/tools" PROPERTY EXCLUDE_FROM_ALL TRUE)

add_library(reader_mobi INTERFACE)
target_link_libraries(reader_mobi INTERFACE mobi)
target_include_directories(reader_mobi INTERFACE "${READER_LIBMOBI_SOURCE_DIR}/src")
