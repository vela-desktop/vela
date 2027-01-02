# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# Build the test programs without first building the desktop. The full
# Arch build verifies this partition against CTest and the linked ELF
# files in scripts/ci-lanes.py. Helpers are dependencies of their tests.
function(vela_memcheck_targets)
    foreach(lane native qt notifications)
        add_custom_target(vela-memcheck-${lane})
    endforeach()
    # Sanitizers also exercise programs behind launchers and the application
    # binaries inspected by the Qt import checks. Keep their fixtures here.
    add_custom_target(vela-cpu-tests)
    add_dependencies(vela-cpu-tests vela-memcheck-native vela-memcheck-qt vela-memcheck-notifications)
    foreach(helper IN ITEMS xdg-desktop-portal-vela xdg-desktop-portal-vela-apps vela-portal-probe-fixture
            ${vela_qml_apps} vela-notebook vela-gallery vela-lock vela-report-gui
            vela-credential-pending-fixture
            vela-display-test-server vela-bench-corpus vela-bench-cpuload vela-bench-cpuload-fixture vela-bench-desktop
            vela-bench-input-fixture vela-bench-probe vela-slowgpu)
        if(TARGET ${helper})
            add_dependencies(vela-cpu-tests ${helper})
        endif()
    endforeach()
    # The partial Fedora and Ubuntu builds run compositor.lavapipe if
    # Mesa is installed. CMake cannot see the tools the Python test starts.
    if(TEST compositor.lavapipe)
        add_dependencies(vela-cpu-tests vela-compositor vela-screen-dump vela-capture-probe
            vela-input vela-panel vela-pattern vela-windows vela-share)
        if(TARGET vela-rendering-probe)
            add_dependencies(vela-cpu-tests vela-rendering-probe)
        endif()
    endif()
    set(programs "")
    set(directories "${PROJECT_SOURCE_DIR}")
    while(directories)
        list(POP_FRONT directories source)
        get_property(children DIRECTORY "${source}" PROPERTY SUBDIRECTORIES)
        list(APPEND directories ${children})
        file(RELATIVE_PATH dir "${PROJECT_SOURCE_DIR}" "${source}")
        if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.28 AND CMAKE_C_FLAGS MATCHES "-fsanitize=[^ ]*address")
            # Start long cases early, particularly the late-registered D-Bus tests.
            get_property(tests DIRECTORY "${source}" PROPERTY TESTS)
            foreach(test IN LISTS tests)
                if(test MATCHES "^(bluetooth-daemon|controls|shell-controls|settings-controls|audio-view)$")
                    set_tests_properties(${test} DIRECTORY "${source}" PROPERTIES COST 3)
                elseif(test MATCHES "^(shell-battery-notices|fuzz-replay[.]notifications|audio-config|updates-daemon)$")
                    set_tests_properties(${test} DIRECTORY "${source}" PROPERTIES COST 2)
                endif()
            endforeach()
        endif()
        get_property(targets DIRECTORY "${source}" PROPERTY BUILDSYSTEM_TARGETS)
        foreach(target IN LISTS targets)
            get_target_property(kind ${target} TYPE)
            if(NOT kind STREQUAL "EXECUTABLE")
                continue()
            elseif(dir STREQUAL "tests/audio")
                add_dependencies(vela-cpu-tests ${target})
                continue()
            elseif(NOT target MATCHES "(-tests?$|^vela-fuzz-replay-|^vela-brightness$)")
                continue()
            endif()
            if(target MATCHES "^vela-(cursor-allocator|text-rendering)-test$")
                continue() # GPU and RHI
            # Balance Files' QML suites against Shell, Settings and the long
            # notification replay. Move entire programs, including their helpers.
            elseif(dir MATCHES "^(shell|settings)$"
                    OR target MATCHES "^vela-(fuzz-replay-(notifications|themefile)|controls-test)$")
                set(lane notifications)
            elseif(dir MATCHES "^(common|explorer|portals|tests/bluetooth|tests/updates|polkit/prompt|toolkit/example|toolkit/gallery)$"
                    OR (dir STREQUAL "lock" AND NOT target STREQUAL "vela-lock-security-tests")
                    OR target STREQUAL "vela-fuzz-replay-calculator")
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
