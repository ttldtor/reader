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

FetchContent_Declare(portals
  URL https://codeload.github.com/ttldtor/portals/tar.gz/8725111acba89d37e973028e47f3bf760a52caa7
  URL_HASH SHA256=b016b06fc1fc486c06a62d259d63ba3f0f1d87d3a0c604a9a70fa767b890908f)

FetchContent_Declare(pugixml
  URL https://codeload.github.com/zeux/pugixml/tar.gz/ee86beb30e4973f5feffe3ce63bfa4fbadf72f38
  URL_HASH SHA256=51c102d4187fac99daa38af281b0772c5e6c586f65004cdc63f8f2e011a21492)

FetchContent_Declare(lexbor
  URL https://codeload.github.com/lexbor/lexbor/tar.gz/e142a9b495064cd718cf442ffe23b51ea089d9d6
  URL_HASH SHA256=de42d7184c547a466f1b6f0998b5271b2c6b9a406dece64515337a8b5a2984ee)

FetchContent_Declare(libmobi
  URL https://codeload.github.com/bfabiszewski/libmobi/tar.gz/906274205c11944b628da1c553b255acb1af7c55
  URL_HASH SHA256=ec260e472d4db1bcbf8c479ee470bd2a2b2b822f14313604c76e667a684e1dfa
  SOURCE_SUBDIR reader-no-cmake-subdirectory)

FetchContent_Declare(stb
  URL https://codeload.github.com/nothings/stb/tar.gz/6b5799bae8a1fe3792691ef4b72ae26434c3e799
  URL_HASH SHA256=87e9ecd2d2e0cb8fa35bf5a93ea6ca3999595ea4f0a4738ed1aac0a34cbd4da9
  SOURCE_SUBDIR reader-no-cmake-subdirectory)

FetchContent_MakeAvailable(portals pugixml lexbor libmobi stb)
set(READER_LIBMOBI_SOURCE_DIR "${libmobi_SOURCE_DIR}")
set(READER_LIBMOBI_BINARY_DIR "${libmobi_BINARY_DIR}")
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/Mobi.cmake")
  include("${CMAKE_CURRENT_LIST_DIR}/Mobi.cmake")
endif()
