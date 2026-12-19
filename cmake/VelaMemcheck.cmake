# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# Build the test programs without first building the desktop. The full
# sanitizer build verifies this partition against CTest and the linked ELF
# files in scripts/ci-lanes.py. Helpers are dependencies of their tests.
function(vela_memcheck_targets)
    foreach(lane native qt notifications)
        add_custom_target(vela-memcheck-${lane})
    endforeach()
    set(programs "")
    set(directories "${PROJECT_SOURCE_DIR}")
    while(directories)
        list(POP_FRONT directories source)
        get_property(children DIRECTORY "${source}" PROPERTY SUBDIRECTORIES)
        list(APPEND directories ${children})
        file(RELATIVE_PATH dir "${PROJECT_SOURCE_DIR}" "${source}")
        get_property(targets DIRECTORY "${source}" PROPERTY BUILDSYSTEM_TARGETS)
        foreach(target IN LISTS targets)
            get_target_property(kind ${target} TYPE)
            if(NOT kind STREQUAL "EXECUTABLE" OR dir STREQUAL "tests/audio"
                    OR NOT target MATCHES "(-tests?$|^vela-fuzz-replay-|^vela-brightness$)")
                continue()
            endif()
            if(target MATCHES "^vela-(cursor-allocator|text-rendering)-test$")
                continue() # GPU and RHI
            elseif(target STREQUAL "vela-fuzz-replay-notifications")
                set(lane notifications)
            elseif(dir MATCHES "^(common|shell|settings|explorer|tests/bluetooth|tests/updates)$"
                    OR (dir STREQUAL "lock" AND NOT target STREQUAL "vela-lock-security-tests")
                    OR target MATCHES "^vela-fuzz-replay-(calculator|themefile)$")
                set(lane qt)
            else()
                set(lane native)
            endif()
            add_dependencies(vela-memcheck-${lane} ${target})
            string(APPEND programs "${lane} $<TARGET_FILE:${target}>\n")
        endforeach()
    endwhile()
    file(GENERATE OUTPUT "${PROJECT_BINARY_DIR}/memcheck-targets-$<CONFIG>.txt" CONTENT "${programs}")
endfunction()

vela_memcheck_targets()
