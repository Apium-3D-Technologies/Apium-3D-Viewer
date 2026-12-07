set(staged_source "")
if(EXISTS "${stamp}")
    file(READ "${stamp}" staged_source)
endif()
if(NOT EXISTS "${destination}" OR NOT "${staged_source}" STREQUAL "${source}"
        OR "${source}" IS_NEWER_THAN "${stamp}")
    get_filename_component(destination_dir "${destination}" DIRECTORY)
    file(MAKE_DIRECTORY "${destination_dir}")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E copy "${source}" "${destination}"
        COMMAND_ERROR_IS_FATAL ANY)
    file(WRITE "${stamp}" "${source}")
endif()
