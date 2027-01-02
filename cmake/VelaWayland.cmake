# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

include_guard(DIRECTORY)

# Keep each client's generated sources in its own build directory. Each pair
# must belong to a single target so parallel builds run the scanner only once.
function(vela_client_sources output scanner directory)
    file(MAKE_DIRECTORY "${directory}")
    set(sources)
    foreach(xml IN LISTS ARGN)
        get_filename_component(name "${xml}" NAME_WE)
        set(header "${directory}/${name}-client-protocol.h")
        set(code "${directory}/${name}-protocol.c")
        add_custom_command(
            OUTPUT "${header}" "${code}"
            COMMAND "${scanner}" client-header "${xml}" "${header}"
            COMMAND "${scanner}" private-code "${xml}" "${code}"
            DEPENDS "${xml}"
            COMMENT "Generating the ${name} client"
            VERBATIM)
        list(APPEND sources "${header}" "${code}")
    endforeach()
    set(${output} ${sources} PARENT_SCOPE)
endfunction()
