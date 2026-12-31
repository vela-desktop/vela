# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

include_guard(GLOBAL)

# The script uses file(CONFIGURE) so that an unchanged header keeps its
# timestamp. Ninja remembers successful commands even if their output is
# older than an input. Make needs a separate timestamp for that check.
function(vela_generated_header target header script)
    cmake_parse_arguments(gen "" "" "ARGS;DEPENDS" ${ARGN})
    set(generate "${CMAKE_COMMAND}" ${gen_ARGS} "-DOUTPUT=${header}" -P "${script}")
    set(inputs "${script}" ${gen_DEPENDS})
    if(CMAKE_GENERATOR MATCHES "Makefiles")
        add_custom_command(OUTPUT "${header}.stamp"
            COMMAND ${generate}
            COMMAND "${CMAKE_COMMAND}" -E touch "${header}.stamp"
            DEPENDS ${inputs} VERBATIM)
        # Order the header rule after the check. It then runs only if the
        # header was deleted independently of its stamp. A second OUTPUT
        # on the stamp rule would make CMake touch the unchanged header.
        add_custom_target(${target}-check DEPENDS "${header}.stamp")
        set(inputs ${target}-check)
    endif()
    add_custom_command(OUTPUT "${header}" COMMAND ${generate} DEPENDS ${inputs} VERBATIM)
    add_library(${target} INTERFACE "${header}")
    get_filename_component(directory "${header}" DIRECTORY)
    target_include_directories(${target} INTERFACE "${directory}")
endfunction()
