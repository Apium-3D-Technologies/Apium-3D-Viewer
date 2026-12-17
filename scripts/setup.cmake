cmake_minimum_required(VERSION 3.21)
find_program(GIT git REQUIRED)
find_program(NINJA ninja REQUIRED)
get_filename_component(root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(vcpkg "${root}/out/vcpkg")
set(revision 9eec002df1cd109f8f104cd966a763daf9751489)
file(MAKE_DIRECTORY "${root}/out")
# Serialize inspection, publication and bootstrap. NO_REPLACE directory renames
# can fail with EPERM on macOS even when a normal rename is permitted.
file(LOCK "${root}/out/vcpkg-setup.lock" GUARD PROCESS TIMEOUT 120)

function(rename_checkout source destination)
    if(EXISTS "${destination}" OR IS_SYMLINK "${destination}")
        message(FATAL_ERROR "Refusing to replace the existing checkout at ${destination}.")
    endif()
    file(RENAME "${source}" "${destination}" RESULT rename_status)
    if(NOT rename_status STREQUAL "0")
        message(FATAL_ERROR
            "Could not move ${source} to ${destination}.\n${rename_status}\n"
            "The checkout has been left at ${source}.")
    endif()
endfunction()

set(preserve_reason "")
if(EXISTS "${vcpkg}/.git")
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env LC_ALL=C "${GIT}" -C "${vcpkg}" rev-parse HEAD
        RESULT_VARIABLE status OUTPUT_VARIABLE actual OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_VARIABLE git_error ERROR_STRIP_TRAILING_WHITESPACE)
    if(NOT status STREQUAL "0")
        if(git_error MATCHES "detected dubious ownership")
            set(preserve_reason "checkout owned by another account")
        else()
            message(FATAL_ERROR "Could not inspect out/vcpkg.\n${git_error}")
        endif()
    elseif(NOT actual STREQUAL revision)
        message(FATAL_ERROR "Expected pinned vcpkg revision ${revision} in out/vcpkg.")
    elseif(NOT EXISTS "${vcpkg}/.git/index" OR
           NOT EXISTS "${vcpkg}/scripts/buildsystems/vcpkg.cmake")
        set(preserve_reason "incomplete checkout")
    endif()
elseif(EXISTS "${vcpkg}")
    set(preserve_reason "missing Git metadata")
endif()

if(preserve_reason)
    string(RANDOM LENGTH 12 ALPHABET 0123456789abcdef suffix)
    set(backup "${vcpkg}-previous-${suffix}")
    rename_checkout("${vcpkg}" "${backup}")
    message(STATUS "Preserved ${preserve_reason} at ${backup}")
endif()

if(NOT EXISTS "${vcpkg}")
    string(RANDOM LENGTH 12 ALPHABET 0123456789abcdef suffix)
    set(checkout "${vcpkg}-cloning-${suffix}")
    message(STATUS "Cloning the pinned vcpkg checkout")
    # Publish the checkout only after Git has finished writing the working tree.
    execute_process(COMMAND "${GIT}" -c advice.detachedHead=false clone --progress
        --depth 1 --branch 2026.10.16 https://github.com/microsoft/vcpkg "${checkout}"
        COMMAND_ERROR_IS_FATAL ANY)
    execute_process(COMMAND "${GIT}" -C "${checkout}" rev-parse HEAD
        OUTPUT_VARIABLE actual OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    if(NOT actual STREQUAL revision)
        message(FATAL_ERROR "Expected pinned vcpkg revision ${revision} in ${checkout}.")
    endif()
    rename_checkout("${checkout}" "${vcpkg}")
endif()

set(overlay_ports "${root}/out/vcpkg-ports")
file(MAKE_DIRECTORY "${overlay_ports}")
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
    # Keep the upstream SHA-512 and the original mirror as a fallback.
    file(COPY "${vcpkg}/ports/libmount" DESTINATION "${overlay_ports}"
        PATTERN "portfile.cmake" EXCLUDE)
    file(READ "${vcpkg}/ports/libmount/portfile.cmake" libmount_portfile)
    string(REGEX REPLACE [=[URLS "https://mirrors[.]edge[.]kernel[.]org/([^"]+)"]=]
        [=[URLS "https://cdn.kernel.org/\1" "https://mirrors.edge.kernel.org/\1"]=]
        libmount_portfile "${libmount_portfile}")
    file(CONFIGURE OUTPUT "${overlay_ports}/libmount/portfile.cmake" CONTENT "${libmount_portfile}" @ONLY)
endif()

# Qt's base port already permits the Command Line Tools on macOS, but its
# extension ports omit that option. Stage overlays from the same pinned tree
# so their manifests and patches stay in sync with the baseline.
set(qt_port_options [=[if(VCPKG_TARGET_IS_OSX)
    list(APPEND VCPKG_CMAKE_CONFIGURE_OPTIONS -DQT_NO_XCODE_MIN_VERSION_CHECK:BOOL=ON)
endif()
]=])
foreach(port IN ITEMS qtshadertools qtsvg qttools qttranslations)
    file(COPY "${vcpkg}/ports/${port}" DESTINATION "${overlay_ports}"
        PATTERN "portfile.cmake" EXCLUDE)
    file(READ "${vcpkg}/ports/${port}/portfile.cmake" upstream_portfile)
    set(portfile "${qt_port_options}\n${upstream_portfile}")
    set(destination "${overlay_ports}/${port}/portfile.cmake")
    set(previous_portfile "")
    if(EXISTS "${destination}")
        file(READ "${destination}" previous_portfile)
    endif()
    if(NOT portfile STREQUAL previous_portfile)
        file(WRITE "${destination}" "${portfile}")
    endif()
endforeach()

# VS 2026's native ARM64 compiler crashes while optimizing one OpenCASCADE
# source file. Keep the workaround scoped to that port and host architecture.
if(CMAKE_HOST_WIN32 AND "$ENV{PROCESSOR_ARCHITECTURE}" STREQUAL "ARM64")
    file(COPY "${vcpkg}/ports/opencascade" DESTINATION "${overlay_ports}")
    set(occt_portfile "${overlay_ports}/opencascade/portfile.cmake")
    file(READ "${occt_portfile}" occt_port)
    string(REPLACE "        0005-drop-bin-letter.patch"
        "        0005-drop-bin-letter.patch\n        arm64-msvc-ice.patch"
        occt_port "${occt_port}")
    file(WRITE "${occt_portfile}" "${occt_port}")
    file(COPY_FILE "${CMAKE_CURRENT_LIST_DIR}/../cmake/arm64-msvc-ice.patch"
        "${overlay_ports}/opencascade/arm64-msvc-ice.patch")
endif()

# Use the HarfBuzz sources shipped with the pinned Qt release for text shaping.
# Keep the qtbase feature explicit in the app manifest without a second copy.
file(COPY "${vcpkg}/ports/qtbase" DESTINATION "${overlay_ports}"
    PATTERN "portfile.cmake" EXCLUDE PATTERN "vcpkg.json" EXCLUDE)
file(READ "${vcpkg}/ports/qtbase/vcpkg.json" qtbase_manifest)
string(JSON qtbase_manifest REMOVE "${qtbase_manifest}" features harfbuzz dependencies 0)
file(CONFIGURE OUTPUT "${overlay_ports}/qtbase/vcpkg.json" CONTENT "${qtbase_manifest}" @ONLY)
file(READ "${vcpkg}/ports/qtbase/portfile.cmake" qtbase_portfile)
string(REPLACE [=[    if("${_input}" IN_LIST FEATURES)
        string(APPEND INPUT_OPTIONS system)]=]
    [=[    if(_input STREQUAL "harfbuzz" AND "harfbuzz" IN_LIST FEATURES)
        string(APPEND INPUT_OPTIONS qt)
    elseif("${_input}" IN_LIST FEATURES)
        string(APPEND INPUT_OPTIONS system)]=]
    qtbase_portfile "${qtbase_portfile}")
file(CONFIGURE OUTPUT "${overlay_ports}/qtbase/portfile.cmake" CONTENT "${qtbase_portfile}" @ONLY)

# GitHub's regenerated kubazip 0.3.15 archive has the checksum corrected
# by upstream vcpkg. Keep the port version and other pinned sources intact.
file(COPY "${vcpkg}/ports/kubazip" DESTINATION "${overlay_ports}"
    PATTERN "portfile.cmake" EXCLUDE)
file(READ "${vcpkg}/ports/kubazip/portfile.cmake" kubazip_portfile)
string(REPLACE
    "817da7dd6f477adeb4986d542c20b6f28bed24895b09d3a69cfddf28cc78a7259db3a5e8f879ac263b6bda11c7bb70d00d1d8b626e33b4280366c769bb30bf50"
    "f445120d03c9d21b91784a12fd2ae33357a7d116270158ff8e5a88eade586a534d69c50de059d4a9399610720b2076a39117721ca6cd16bade60c676197f2e9c"
    kubazip_portfile "${kubazip_portfile}")
file(CONFIGURE OUTPUT "${overlay_ports}/kubazip/portfile.cmake" CONTENT "${kubazip_portfile}" @ONLY)

if(CMAKE_HOST_WIN32)
    if(NOT EXISTS "${vcpkg}/vcpkg.exe")
        message(STATUS "Bootstrapping the Windows vcpkg executable")
        execute_process(COMMAND cmd /c bootstrap-vcpkg.bat -disableMetrics
            WORKING_DIRECTORY "${vcpkg}" COMMAND_ERROR_IS_FATAL ANY)
    endif()
elseif(NOT EXISTS "${vcpkg}/vcpkg")
    message(STATUS "Bootstrapping the vcpkg executable")
    execute_process(COMMAND sh bootstrap-vcpkg.sh -disableMetrics
        WORKING_DIRECTORY "${vcpkg}" COMMAND_ERROR_IS_FATAL ANY)
endif()
message(STATUS "vcpkg is ready at ${vcpkg}")
