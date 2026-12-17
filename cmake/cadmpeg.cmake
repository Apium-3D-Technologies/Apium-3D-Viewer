# CI restores the patched executable and its license together. Local builds
# always use the pinned sources unless a prebuilt directory is supplied.
set(APIUM_CADMPEG_PREBUILT_DIR "" CACHE PATH "Directory containing a prebuilt cadmpeg and its license")
if(APIUM_CADMPEG_PREBUILT_DIR)
    set(cadmpeg_program "${APIUM_CADMPEG_PREBUILT_DIR}/cadmpeg${CMAKE_EXECUTABLE_SUFFIX}")
    set(cadmpeg_source_dir "${APIUM_CADMPEG_PREBUILT_DIR}")
    if(NOT EXISTS "${cadmpeg_program}" OR NOT EXISTS "${cadmpeg_source_dir}/LICENSE")
        message(FATAL_ERROR "Incomplete cadmpeg package in ${APIUM_CADMPEG_PREBUILT_DIR}")
    endif()
    message(STATUS "Using prebuilt cadmpeg from ${APIUM_CADMPEG_PREBUILT_DIR}")
    return()
endif()

include(FetchContent)
find_package(Git REQUIRED)
find_program(cadmpeg_cargo NAMES cargo REQUIRED)

set(cadmpeg_arch "${CMAKE_SYSTEM_PROCESSOR}")
if(APPLE AND CMAKE_OSX_ARCHITECTURES)
    set(cadmpeg_arch "${CMAKE_OSX_ARCHITECTURES}")
elseif(WIN32 AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID)
    set(cadmpeg_arch "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}")
endif()
string(TOLOWER "${cadmpeg_arch}" cadmpeg_arch)
if(cadmpeg_arch MATCHES "^(arm64|aarch64)$")
    set(cadmpeg_cpu aarch64)
elseif(cadmpeg_arch MATCHES "^(amd64|x86_64|x64)$")
    set(cadmpeg_cpu x86_64)
else()
    message(FATAL_ERROR "Unsupported cadmpeg architecture: ${cadmpeg_arch}")
endif()

set(cadmpeg_build_env "")
if(APPLE)
    set(cadmpeg_target "${cadmpeg_cpu}-apple-darwin")
    if(CMAKE_OSX_DEPLOYMENT_TARGET)
        set(cadmpeg_build_env "MACOSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}")
    endif()
elseif(WIN32)
    set(cadmpeg_target "${cadmpeg_cpu}-pc-windows-msvc")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(cadmpeg_target "${cadmpeg_cpu}-unknown-linux-gnu")
else()
    message(FATAL_ERROR "Unsupported cadmpeg platform: ${CMAKE_SYSTEM_NAME}")
endif()

set(cadmpeg_version 0.6.12)
set(cadmpeg_source_sha256 7f54ba970226408fb5784fb3aebde0ae76b1ed8e32b7c417fc4035e5a7c170f7)
set(cadmpeg_url "https://codeload.github.com/cadmpeg/cadmpeg/tar.gz/refs/tags/v${cadmpeg_version}")
set(APIUM_CADMPEG_ARCHIVE "" CACHE FILEPATH "Local copy of the pinned cadmpeg source tarball")
if(APIUM_CADMPEG_ARCHIVE)
    set(cadmpeg_url "${APIUM_CADMPEG_ARCHIVE}")
endif()

set(cadmpeg_patch "${CMAKE_CURRENT_LIST_DIR}/cadmpeg/exactcur.patch")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${cadmpeg_patch}")
file(SHA256 "${cadmpeg_patch}" cadmpeg_patch_sha256)
string(SHA256 cadmpeg_revision "${cadmpeg_source_sha256}:${cadmpeg_patch_sha256}")
string(SUBSTRING "${cadmpeg_revision}" 0 16 cadmpeg_revision)
set(cadmpeg_root "${CMAKE_CURRENT_BINARY_DIR}/_deps/cadmpeg-${cadmpeg_revision}")

# A change to the patch starts from a fresh source tree. Stop Git from discovering
# the enclosing viewer checkout, where it would skip patch paths outside its index.
FetchContent_Declare(cadmpeg_source
    URL "${cadmpeg_url}"
    URL_HASH "SHA256=${cadmpeg_source_sha256}"
    TLS_VERIFY TRUE
    SOURCE_DIR "${cadmpeg_root}/src"
    PATCH_COMMAND "${CMAKE_COMMAND}" -E env "GIT_CEILING_DIRECTORIES=${cadmpeg_root}"
        "${GIT_EXECUTABLE}" apply -- "${cadmpeg_patch}")
FetchContent_MakeAvailable(cadmpeg_source)

set(cadmpeg_source_dir "${cadmpeg_source_SOURCE_DIR}")
set(cadmpeg_target_dir "${CMAKE_CURRENT_BINARY_DIR}/_deps/cadmpeg-target")
set(cadmpeg_program "${cadmpeg_root}/${cadmpeg_target}/cadmpeg${CMAKE_EXECUTABLE_SUFFIX}")
add_custom_command(OUTPUT "${cadmpeg_program}"
    COMMAND "${CMAKE_COMMAND}" -E env ${cadmpeg_build_env}
        "${cadmpeg_cargo}" build --locked --profile dist --package cadmpeg
        --no-default-features --features f3d,sat,step
        --target "${cadmpeg_target}" --target-dir "${cadmpeg_target_dir}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${cadmpeg_root}/${cadmpeg_target}"
    COMMAND "${CMAKE_COMMAND}" -E copy
        "${cadmpeg_target_dir}/${cadmpeg_target}/dist/cadmpeg${CMAKE_EXECUTABLE_SUFFIX}"
        "${cadmpeg_program}"
    WORKING_DIRECTORY "${cadmpeg_source_dir}"
    DEPENDS "${cadmpeg_patch}" "${cadmpeg_source_dir}/Cargo.lock"
    COMMENT "Building patched cadmpeg ${cadmpeg_version} for ${cadmpeg_target}"
    USES_TERMINAL
    VERBATIM)
