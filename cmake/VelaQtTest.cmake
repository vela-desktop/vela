# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Shared CTest registration helper for Qt unit tests: applies a consistent,
# isolated default environment so running ctest inside an active desktop
# session (for example Plasma or Vela) never inherits host platform themes,
# Wayland reconnect, live D-Bus buses, or the host's PipeWire socket.
#
# Usage:
#   vela_add_qt_test(
#       NAME <test-name>
#       COMMAND <target-or-executable> [args...]
#       [PLATFORM <qpa-platform>]        # default: offscreen
#       [INHERIT_PLATFORM]               # opt out of setting QT_QPA_PLATFORM
#       [PLATFORMTHEME <theme>]          # default: generic
#       [KEEP_PIPEWIRE]                  # opt out of PIPEWIRE_REMOTE=vela-nonexistent
#       [PRIVATE_DBUS]                   # wrap with dbus-run-session if found,
#                                        # else isolate DBUS_SESSION_BUS_ADDRESS
#       [REQUIRE_PRIVATE_DBUS]           # wrap with dbus-run-session; skip test if absent
#       [ISOLATE_XDG]                    # point HOME and XDG_* dirs to a private test dir
#       [TIMEOUT <seconds>]              # default: 60
#       [SKIP_RETURN_CODE <code>]
#       [LABELS <label>...]
#       [ENVIRONMENT <KEY=VALUE>...]
#       [ENVIRONMENT_MODIFICATION <KEY=OP:VALUE>...]
#   )

include_guard(GLOBAL)

set(VELA_QT_TEST_DEFAULT_TIMEOUT 60 CACHE STRING
    "Default timeout in seconds for Qt unit tests registered with vela_add_qt_test")

function(_vela_qt_test_env_key entry out_var)
    string(FIND "${entry}" "=" _eq_pos)
    if(_eq_pos LESS 1)
        message(FATAL_ERROR "vela_add_qt_test: invalid ENVIRONMENT entry '${entry}' (expected KEY=VALUE)")
    endif()
    string(SUBSTRING "${entry}" 0 ${_eq_pos} _key)
    set(${out_var} "${_key}" PARENT_SCOPE)
endfunction()

function(vela_add_qt_test)
    set(_options
        INHERIT_PLATFORM
        KEEP_PIPEWIRE
        PRIVATE_DBUS
        REQUIRE_PRIVATE_DBUS
        ISOLATE_XDG)
    set(_one_value_args
        NAME
        PLATFORM
        PLATFORMTHEME
        TIMEOUT
        SKIP_RETURN_CODE)
    set(_multi_value_args
        COMMAND
        LABELS
        ENVIRONMENT
        ENVIRONMENT_MODIFICATION)
    cmake_parse_arguments(PARSE_ARGV 0 _arg "${_options}" "${_one_value_args}" "${_multi_value_args}")

    if(_arg_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "vela_add_qt_test: unexpected arguments: ${_arg_UNPARSED_ARGUMENTS}")
    endif()
    if(_arg_KEYWORDS_MISSING_VALUES)
        message(FATAL_ERROR "vela_add_qt_test: missing values for: ${_arg_KEYWORDS_MISSING_VALUES}")
    endif()
    if(NOT _arg_NAME)
        message(FATAL_ERROR "vela_add_qt_test: NAME is required")
    endif()
    if(NOT DEFINED _arg_COMMAND OR "${_arg_COMMAND}" STREQUAL "")
        message(FATAL_ERROR "vela_add_qt_test(${_arg_NAME}): COMMAND is required")
    endif()
    if(_arg_INHERIT_PLATFORM AND DEFINED _arg_PLATFORM)
        message(FATAL_ERROR "vela_add_qt_test(${_arg_NAME}): INHERIT_PLATFORM and PLATFORM are mutually exclusive")
    endif()
    if(_arg_PRIVATE_DBUS AND _arg_REQUIRE_PRIVATE_DBUS)
        message(FATAL_ERROR "vela_add_qt_test(${_arg_NAME}): PRIVATE_DBUS and REQUIRE_PRIVATE_DBUS are mutually exclusive")
    endif()

    set(_use_private_dbus FALSE)
    if(_arg_PRIVATE_DBUS OR _arg_REQUIRE_PRIVATE_DBUS)
        find_program(DBUS_RUN_SESSION_EXECUTABLE dbus-run-session)
        if(DBUS_RUN_SESSION_EXECUTABLE)
            set(_use_private_dbus TRUE)
        elseif(_arg_REQUIRE_PRIVATE_DBUS)
            return()
        endif()
    endif()

    # Collect keys explicitly supplied by the caller so overrides never produce
    # duplicate entries or get clobbered by defaults.
    set(_caller_env_keys "")
    foreach(_entry IN LISTS _arg_ENVIRONMENT)
        _vela_qt_test_env_key("${_entry}" _key)
        list(APPEND _caller_env_keys "${_key}")
    endforeach()

    set(_caller_envmod_keys "")
    foreach(_entry IN LISTS _arg_ENVIRONMENT_MODIFICATION)
        _vela_qt_test_env_key("${_entry}" _key)
        list(APPEND _caller_envmod_keys "${_key}")
    endforeach()

    set(_env "")
    set(_envmod "")

    if(NOT _arg_INHERIT_PLATFORM AND NOT "QT_QPA_PLATFORM" IN_LIST _caller_env_keys)
        if(DEFINED _arg_PLATFORM)
            list(APPEND _env "QT_QPA_PLATFORM=${_arg_PLATFORM}")
        else()
            list(APPEND _env "QT_QPA_PLATFORM=offscreen")
        endif()
    endif()

    if(NOT "QT_QPA_PLATFORMTHEME" IN_LIST _caller_env_keys)
        if(DEFINED _arg_PLATFORMTHEME)
            list(APPEND _env "QT_QPA_PLATFORMTHEME=${_arg_PLATFORMTHEME}")
        else()
            list(APPEND _env "QT_QPA_PLATFORMTHEME=generic")
        endif()
    endif()

    if(NOT "QT_WAYLAND_RECONNECT" IN_LIST _caller_env_keys
       AND NOT "QT_WAYLAND_RECONNECT" IN_LIST _caller_envmod_keys)
        list(APPEND _envmod "QT_WAYLAND_RECONNECT=unset:")
    endif()

    if(NOT _arg_KEEP_PIPEWIRE AND NOT "PIPEWIRE_REMOTE" IN_LIST _caller_env_keys)
        list(APPEND _env "PIPEWIRE_REMOTE=vela-nonexistent")
    endif()

    # AppModel also finds Flatpak installations outside the XDG data tree.
    foreach(_key IN ITEMS FLATPAK_USER_DIR FLATPAK_SYSTEM_DIR)
        if(NOT _key IN_LIST _caller_env_keys AND NOT _key IN_LIST _caller_envmod_keys)
            list(APPEND _envmod "${_key}=unset:")
        endif()
    endforeach()

    if(NOT "DBUS_SYSTEM_BUS_ADDRESS" IN_LIST _caller_env_keys)
        list(APPEND _env "DBUS_SYSTEM_BUS_ADDRESS=unix:path=/nonexistent")
    endif()
    if(_use_private_dbus)
        if(NOT "VELA_TEST_PRIVATE_BUS" IN_LIST _caller_env_keys)
            list(APPEND _env "VELA_TEST_PRIVATE_BUS=1")
        endif()
    else()
        if(NOT "DBUS_SESSION_BUS_ADDRESS" IN_LIST _caller_env_keys)
            list(APPEND _env "DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent")
        endif()
        if(NOT "VELA_TEST_PRIVATE_BUS" IN_LIST _caller_env_keys)
            list(APPEND _envmod "VELA_TEST_PRIVATE_BUS=unset:")
        endif()
    endif()

    set(_command "")
    if(_use_private_dbus)
        list(APPEND _command "${DBUS_RUN_SESSION_EXECUTABLE}" --)
    endif()

    # PARSE_ARGV escapes literal semicolons. Preserve that escaping and defer
    # empty arguments until generation, as unquoted expansion drops them.
    set(_first TRUE)
    foreach(_item IN LISTS _arg_COMMAND)
        if(_first AND (_arg_ISOLATE_XDG OR _use_private_dbus) AND TARGET "${_item}")
            set(_item "$<TARGET_FILE:${_item}>")
        endif()
        set(_first FALSE)
        if("${_item}" STREQUAL "")
            set(_item "$<0:empty>")
        else()
            string(REPLACE ";" "\;" _item "${_item}")
        endif()
        list(APPEND _command "${_item}")
    endforeach()
    if(_arg_ISOLATE_XDG)
        # Bind the launcher to the registered argv. Separate entries preserve
        # empty arguments and avoid shell parsing or delimiter ambiguity.
        set(_index 0)
        foreach(_item IN LISTS _command)
            string(REPLACE ";" "\;" _value "${_item}")
            list(APPEND _env "VELA_TEST_XDG_ARG_${_index}=${_value}")
            math(EXPR _index "${_index} + 1")
        endforeach()
        string(JOIN "," _keep ${_caller_env_keys} ${_caller_envmod_keys})
        list(APPEND _env "VELA_TEST_XDG_ARGC=${_index}" "VELA_TEST_XDG_KEEP=${_keep}")
        # Memcheck matches the launcher against the physical scripts directory.
        get_filename_component(_launcher "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../scripts/qt-test-xdg.sh" REALPATH)
        list(PREPEND _command "${_launcher}")
    endif()
    add_test(NAME "${_arg_NAME}" COMMAND ${_command})

    if(DEFINED _arg_ENVIRONMENT)
        list(APPEND _env "${_arg_ENVIRONMENT}")
    endif()
    if(DEFINED _arg_ENVIRONMENT_MODIFICATION)
        list(APPEND _envmod "${_arg_ENVIRONMENT_MODIFICATION}")
    endif()

    set(_timeout "${VELA_QT_TEST_DEFAULT_TIMEOUT}")
    if(DEFINED _arg_TIMEOUT)
        set(_timeout "${_arg_TIMEOUT}")
    endif()
    if(NOT _timeout MATCHES "^[1-9][0-9]*$")
        message(FATAL_ERROR "vela_add_qt_test(${_arg_NAME}): TIMEOUT must be a positive integer, got '${_timeout}'")
    endif()

    set_tests_properties("${_arg_NAME}" PROPERTIES TIMEOUT "${_timeout}")
    if(_env)
        set_tests_properties("${_arg_NAME}" PROPERTIES ENVIRONMENT "${_env}")
    endif()
    if(_envmod)
        set_tests_properties("${_arg_NAME}" PROPERTIES ENVIRONMENT_MODIFICATION "${_envmod}")
    endif()
    if(DEFINED _arg_SKIP_RETURN_CODE)
        set_tests_properties("${_arg_NAME}" PROPERTIES SKIP_RETURN_CODE "${_arg_SKIP_RETURN_CODE}")
    endif()
    if(_arg_LABELS)
        set_tests_properties("${_arg_NAME}" PROPERTIES LABELS "${_arg_LABELS}")
    endif()
endfunction()

# Conventional single-binary tests. Keep the executable and CTest names explicit
# and pass runtime requirements through the same isolation policy as other tests.
function(vela_qt_unit target name)
    cmake_parse_arguments(PARSE_ARGV 2 unit "" "" "SOURCES;INCLUDES;LIBRARIES;OPTIONS")
    if(unit_UNPARSED_ARGUMENTS OR unit_KEYWORDS_MISSING_VALUES OR NOT unit_SOURCES)
        message(FATAL_ERROR "Invalid test specification for ${target}")
    endif()
    qt_add_executable(${target} ${unit_SOURCES})
    if(unit_INCLUDES)
        target_include_directories(${target} PRIVATE ${unit_INCLUDES})
    endif()
    target_compile_options(${target} PRIVATE -Wall -Wextra)
    target_link_libraries(${target} PRIVATE ${unit_LIBRARIES} Qt6::Test)
    vela_add_qt_test(NAME ${name} COMMAND ${target} ${unit_OPTIONS})
endfunction()
