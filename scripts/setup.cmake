cmake_minimum_required(VERSION 3.21)
find_program(GIT git REQUIRED)
find_program(NINJA ninja REQUIRED)
get_filename_component(root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(vcpkg "${root}/out/vcpkg")
set(revision 9eec002df1cd109f8f104cd966a763daf9751489)
file(MAKE_DIRECTORY "${root}/out")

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
    file(RENAME "${vcpkg}" "${backup}" NO_REPLACE RESULT rename_status)
    if(NOT rename_status STREQUAL "0")
        message(FATAL_ERROR "Could not preserve the previous vcpkg checkout at ${vcpkg}.\n${rename_status}")
    endif()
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
    file(RENAME "${checkout}" "${vcpkg}" NO_REPLACE)
endif()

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
