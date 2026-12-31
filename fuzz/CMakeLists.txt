# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# Fuzz targets for the parsers that read bytes Vela doesn't control:
#   - native (C17): vela.conf, .desktop/.ini/desktop.conf, DDC/CI replies,
#     compositor IPC commands, icon theme index.theme + PNG headers;
#   - Qt (C++20): notification markup/image-data, theme/style files,
#     Start calculator expressions and unit conversions.
# Each target is built twice when asked:
#   - vela-fuzz-replay-<name>: the target with replay.c, any compiler; ctest
#     runs it over corpus/<name> and a few thousand seeded inputs;
#   - vela-fuzz-<name>: the target with libFuzzer (Clang,
#     -DVELA_BUILD_FUZZERS=ON), for real fuzzing runs.

if(VELA_BUILD_TOOLS)
    add_library(vela-fuzz-replay STATIC replay.c)
    target_include_directories(vela-fuzz-replay PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(vela-fuzz-replay PRIVATE -Wall -Wextra -Werror)
    set_target_properties(vela-fuzz-replay PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
endif()

if(VELA_BUILD_FUZZERS)
    if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "VELA_BUILD_FUZZERS needs Clang (libFuzzer)")
    endif()
    if(VELA_BUILD_SHELL AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "VELA_BUILD_FUZZERS with VELA_BUILD_SHELL needs Clang++ (libFuzzer)")
    endif()
    set(fuzz_compile_options -fsanitize=fuzzer-no-link,address,undefined -fno-sanitize-recover=undefined)
endif()

if(VELA_BUILD_COMPOSITOR)
    set(VELA_FUZZ_NATIVE_TARGETS config ini ddc command icons)
    set(VELA_FUZZ_config_LIBS vela-pure)
    set(VELA_FUZZ_ini_LIBS vela-pure)
    set(VELA_FUZZ_ddc_LIBS vela-brightness-core)
    set(VELA_FUZZ_command_LIBS vela-pure)
    set(VELA_FUZZ_icons_LIBS vela-pure)
    if(VELA_BUILD_TOOLS)
        add_library(vela-fuzz-files STATIC fuzz_files.c)
        target_compile_options(vela-fuzz-files PRIVATE -Wall -Wextra -Werror)
        target_link_libraries(vela-fuzz-files PRIVATE vela-pure)
        set_target_properties(vela-fuzz-files PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
        foreach(name IN ITEMS config ini icons)
            list(APPEND VELA_FUZZ_${name}_LIBS vela-fuzz-files)
        endforeach()
    endif()

    if(VELA_BUILD_FUZZERS)
        # Rebuild the parser code for libFuzzer so coverage and sanitizer checks
        # reach inside the parsers. Replay and production keep their usual libraries.
        add_library(vela-fuzz-native-parsers OBJECT
            fuzz_files.c
            ../compositor/src/command_parse.c
            ../compositor/src/config.c
            ../compositor/src/desktop_conf.c
            ../compositor/src/icon_theme.c
            ../compositor/src/legacy_names.c
            ../compositor/src/path_security.c
            ../compositor/src/security_policy.c
            ../compositor/src/util.c
            ../common/alloc/alloc.c
            ../common/caller/sandbox.c)
        target_include_directories(vela-fuzz-native-parsers PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ../compositor/src ../common)
        target_compile_definitions(vela-fuzz-native-parsers PUBLIC _GNU_SOURCE)
        target_compile_options(vela-fuzz-native-parsers PRIVATE ${fuzz_compile_options})
        set_target_properties(vela-fuzz-native-parsers PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
    endif()

    foreach(name IN LISTS VELA_FUZZ_NATIVE_TARGETS)
        if(VELA_BUILD_TOOLS)
            add_executable(vela-fuzz-replay-${name} fuzz_${name}.c)
            target_link_libraries(vela-fuzz-replay-${name} PRIVATE vela-fuzz-replay ${VELA_FUZZ_${name}_LIBS})
            target_compile_options(vela-fuzz-replay-${name} PRIVATE -Wall -Wextra -Werror)
            set_target_properties(vela-fuzz-replay-${name} PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
            add_test(NAME fuzz-replay.${name}
                COMMAND vela-fuzz-replay-${name} ${CMAKE_CURRENT_SOURCE_DIR}/corpus/${name} --random 5000)
        endif()
        if(VELA_BUILD_FUZZERS)
            add_executable(vela-fuzz-${name} fuzz_${name}.c)
            target_include_directories(vela-fuzz-${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
            if(name STREQUAL "ddc")
                target_sources(vela-fuzz-${name} PRIVATE ../brightness/src/ddc.c)
                target_include_directories(vela-fuzz-${name} PRIVATE ../brightness/src)
            else()
                target_link_libraries(vela-fuzz-${name} PRIVATE vela-fuzz-native-parsers)
            endif()
            target_compile_options(vela-fuzz-${name} PRIVATE ${fuzz_compile_options})
            target_link_options(vela-fuzz-${name} PRIVATE -fsanitize=fuzzer,address,undefined)
            set_target_properties(vela-fuzz-${name} PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
        endif()
    endforeach()
endif()

if(VELA_BUILD_SHELL)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui)
    set(VELA_FUZZ_QT_TARGETS notifications themefile calculator)
    set(VELA_REPLAY_notifications_LIB vela-notification-parse)
    set(VELA_REPLAY_themefile_LIB vela-themefile vela-theme-tokens)
    set(VELA_REPLAY_calculator_LIB vela-calculator)
    set(VELA_FUZZ_notifications_SOURCES ../shell/src/notification_parse.cpp)
    set(VELA_FUZZ_notifications_LIBS Qt6::Core Qt6::Gui)
    set(VELA_FUZZ_themefile_SOURCES ../common/src/themefile.cpp)
    set(VELA_FUZZ_themefile_LIBS vela-theme-tokens Qt6::Core Qt6::Gui)
    set(VELA_FUZZ_calculator_SOURCES ../shell/src/calculator.cpp)
    set(VELA_FUZZ_calculator_LIBS Qt6::Core)

    # The replay drivers and their parsers used to compile together with
    # -Werror. Preserve the same diagnostics on the shared objects.
    if(VELA_BUILD_TOOLS)
        set_property(SOURCE ../shell/src/calculator.cpp ../shell/src/notification_parse.cpp
            DIRECTORY ../shell APPEND PROPERTY COMPILE_OPTIONS -Werror)
        set_property(SOURCE ../common/src/themefile.cpp
            DIRECTORY ../common APPEND PROPERTY COMPILE_OPTIONS -Werror)
    endif()

    foreach(name IN LISTS VELA_FUZZ_QT_TARGETS)
        if(VELA_BUILD_TOOLS)
            add_executable(vela-fuzz-replay-${name} fuzz_${name}.cpp)
            target_include_directories(vela-fuzz-replay-${name} PRIVATE ../shell/src ../common/src)
            target_link_libraries(vela-fuzz-replay-${name} PRIVATE vela-fuzz-replay ${VELA_REPLAY_${name}_LIB})
            target_compile_options(vela-fuzz-replay-${name} PRIVATE -Wall -Wextra -Werror)
            set_target_properties(vela-fuzz-replay-${name} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
            add_test(NAME fuzz-replay.${name}
                COMMAND vela-fuzz-replay-${name} ${CMAKE_CURRENT_SOURCE_DIR}/corpus/${name} --random 5000)
        endif()
        if(VELA_BUILD_FUZZERS)
            add_executable(vela-fuzz-${name} fuzz_${name}.cpp ${VELA_FUZZ_${name}_SOURCES})
            target_include_directories(vela-fuzz-${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ../shell/src ../common/src)
            target_link_libraries(vela-fuzz-${name} PRIVATE ${VELA_FUZZ_${name}_LIBS})
            target_compile_options(vela-fuzz-${name} PRIVATE ${fuzz_compile_options})
            target_link_options(vela-fuzz-${name} PRIVATE -fsanitize=fuzzer,address,undefined)
            set_target_properties(vela-fuzz-${name} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
        endif()
    endforeach()
endif()
