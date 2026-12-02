if(NOT EXISTS "${destination}" OR NOT EXISTS "${stamp}" OR "${source}" IS_NEWER_THAN "${stamp}")
    get_filename_component(destination_dir "${destination}" DIRECTORY)
    file(MAKE_DIRECTORY "${destination_dir}")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E copy "${source}" "${destination}"
        COMMAND_ERROR_IS_FATAL ANY)
    file(TOUCH "${stamp}")
endif()
