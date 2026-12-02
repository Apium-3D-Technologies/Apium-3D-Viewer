include(FetchContent)

set(cadmpeg_arch "${CMAKE_SYSTEM_PROCESSOR}")
if(APPLE AND CMAKE_OSX_ARCHITECTURES)
    set(cadmpeg_arch "${CMAKE_OSX_ARCHITECTURES}")
elseif(WIN32 AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID)
    set(cadmpeg_arch "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}")
endif()
string(TOLOWER "${cadmpeg_arch}" cadmpeg_arch)

set(cadmpeg_version 0.6.12)
# SHA-256 digests from the upstream release assets.
if(APPLE AND cadmpeg_arch MATCHES "^(arm64|aarch64)$")
    set(cadmpeg_asset aarch64-apple-darwin.tar.xz)
    set(cadmpeg_sha256 235051dd5a8a519abcf380b022837dd42ab043f819193fab92750783089aaa98)
elseif(APPLE AND cadmpeg_arch MATCHES "^(amd64|x86_64|x64)$")
    set(cadmpeg_asset x86_64-apple-darwin.tar.xz)
    set(cadmpeg_sha256 a8bb431275dbb511260a725874104d3858b8f5c3f232c61af3c731baed15fea3)
elseif(WIN32 AND cadmpeg_arch MATCHES "^(amd64|x86_64|x64)$")
    set(cadmpeg_asset x86_64-pc-windows-msvc.zip)
    set(cadmpeg_sha256 0fe7ed27af4bf289b309c2a1a22bc707bbb0be6b8dbd1d58773a0a71c00b99e2)
elseif(WIN32 AND cadmpeg_arch MATCHES "^(arm64|aarch64)$")
    # Upstream has no native Windows ARM64 release. Windows 11 runs this helper
    # through x64 emulation while the viewer itself remains native ARM64.
    set(cadmpeg_asset x86_64-pc-windows-msvc.zip)
    set(cadmpeg_sha256 0fe7ed27af4bf289b309c2a1a22bc707bbb0be6b8dbd1d58773a0a71c00b99e2)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND cadmpeg_arch MATCHES "^(amd64|x86_64|x64)$")
    set(cadmpeg_asset x86_64-unknown-linux-gnu.tar.xz)
    set(cadmpeg_sha256 88366e96420481830911f7d390575fd871d8ee2488bf430b3700f46a67343305)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND cadmpeg_arch MATCHES "^(arm64|aarch64)$")
    set(cadmpeg_asset aarch64-unknown-linux-gnu.tar.xz)
    set(cadmpeg_sha256 d50be20395f01e0d57dd4404caac385d87a53dd49e585ee2b13ac2d64f88f7d9)
else()
    message(FATAL_ERROR "No bundled cadmpeg release for ${CMAKE_SYSTEM_NAME} ${cadmpeg_arch}.")
endif()

set(APIUM_CADMPEG_ARCHIVE "" CACHE FILEPATH "Local copy of the pinned cadmpeg release archive")
set(cadmpeg_url "https://github.com/cadmpeg/cadmpeg/releases/download/v${cadmpeg_version}/cadmpeg-${cadmpeg_asset}")
if(APIUM_CADMPEG_ARCHIVE)
    set(cadmpeg_url "${APIUM_CADMPEG_ARCHIVE}")
endif()
FetchContent_Declare(cadmpeg
    URL "${cadmpeg_url}"
    URL_HASH "SHA256=${cadmpeg_sha256}"
    TLS_VERIFY TRUE)
FetchContent_MakeAvailable(cadmpeg)

set(cadmpeg_program "${cadmpeg_SOURCE_DIR}/cadmpeg${CMAKE_EXECUTABLE_SUFFIX}")
if(NOT EXISTS "${cadmpeg_program}" OR NOT EXISTS "${cadmpeg_SOURCE_DIR}/LICENSE")
    message(FATAL_ERROR "The cadmpeg release must contain its executable and LICENSE.")
endif()
