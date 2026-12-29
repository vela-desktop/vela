# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# The audio tests' fixture (docs/audio.md §11): a private PipeWire and
# WirePlumber with fake devices, and a fake app. Without libpipewire there
# is no fixture; without the pipewire and wireplumber programs the tests
# are reported as skipped (code 77).

find_package(PkgConfig REQUIRED)
pkg_check_modules(AUDIO_TEST_PIPEWIRE IMPORTED_TARGET libpipewire-0.3)
if(NOT AUDIO_TEST_PIPEWIRE_FOUND)
    message(STATUS "libpipewire-0.3 not found: no audio test fixture")
    return()
endif()

add_executable(vela-audio-fake-stream fake-stream.c)
target_compile_options(vela-audio-fake-stream PRIVATE -Wall -Wextra)
target_link_libraries(vela-audio-fake-stream PRIVATE PkgConfig::AUDIO_TEST_PIPEWIRE m)
# A fake sound card with profiles: null sinks have no device.
add_executable(vela-audio-fake-device fake-device.c)
target_compile_options(vela-audio-fake-device PRIVATE -Wall -Wextra)
target_link_libraries(vela-audio-fake-device PRIVATE PkgConfig::AUDIO_TEST_PIPEWIRE)

add_test(NAME audio-fixture
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_fixture.py)
set_tests_properties(audio-fixture PROPERTIES
    ENVIRONMENT "VELA_AUDIO_FAKE_STREAM=$<TARGET_FILE:vela-audio-fake-stream>;PYTHONDONTWRITEBYTECODE=1"
    SKIP_RETURN_CODE 77
    TIMEOUT 120)

# vela-audio's tests (common/audio) and the shell's sound keys, each run
# inside the fixture.
if(TARGET vela-audio)
    find_package(Qt6 6.5 REQUIRED COMPONENTS DBus Network Test)
    foreach(suite core view keys streams config noglib)
        qt_add_executable(vela-audio-${suite}-test ${suite}.cpp harness.h)
        set_target_properties(vela-audio-${suite}-test PROPERTIES AUTOMOC ON)
        target_compile_options(vela-audio-${suite}-test PRIVATE -Wall -Wextra)
        target_link_libraries(vela-audio-${suite}-test PRIVATE vela-audio vela-bluetooth-client Qt6::DBus Qt6::Network Qt6::Test)
        add_test(NAME audio-${suite}
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/fixture.py
                -- $<TARGET_FILE:vela-audio-${suite}-test>)
        set_tests_properties(audio-${suite} PROPERTIES
            ENVIRONMENT "VELA_AUDIO_FAKE_STREAM=$<TARGET_FILE:vela-audio-fake-stream>;VELA_AUDIO_FAKE_DEVICE=$<TARGET_FILE:vela-audio-fake-device>;PYTHONDONTWRITEBYTECODE=1"
            SKIP_RETURN_CODE 77
            TIMEOUT 180)
    endforeach()
    # Qt selects its event dispatcher before the first test runs.
    set_property(TEST audio-noglib APPEND PROPERTY ENVIRONMENT "QT_NO_GLIB=1")
    # The shell's sound keys, on the library.
    target_link_libraries(vela-audio-keys-test PRIVATE vela-sound-keys)
    target_include_directories(vela-audio-keys-test PRIVATE ${PROJECT_SOURCE_DIR}/shell/src)
endif()
