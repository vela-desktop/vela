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
    if(NOT _arg_COMMAND)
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

    if(_use_private_dbus)
        if(NOT "VELA_TEST_PRIVATE_BUS" IN_LIST _caller_env_keys)
            list(APPEND _env "VELA_TEST_PRIVATE_BUS=1")
        endif()
        if(NOT "DBUS_SYSTEM_BUS_ADDRESS" IN_LIST _caller_env_keys)
            list(APPEND _env "DBUS_SYSTEM_BUS_ADDRESS=unix:path=/nonexistent")
        endif()
    else()
        if(NOT "DBUS_SESSION_BUS_ADDRESS" IN_LIST _caller_env_keys)
            list(APPEND _env "DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent")
        endif()
        if(NOT "DBUS_SYSTEM_BUS_ADDRESS" IN_LIST _caller_env_keys)
            list(APPEND _env "DBUS_SYSTEM_BUS_ADDRESS=unix:path=/nonexistent")
        endif()
    endif()

    if(_arg_ISOLATE_XDG)
        string(REGEX REPLACE "[^A-Za-z0-9._-]" "_" _safe_name "${_arg_NAME}")
        set(_xdg_root "${CMAKE_CURRENT_BINARY_DIR}/ctest-xdg/${_safe_name}")
        foreach(_sub home config cache data state config-dirs)
            file(MAKE_DIRECTORY "${_xdg_root}/${_sub}")
        endforeach()
        set(_xdg_pairs
            "HOME=${_xdg_root}/home"
            "XDG_CONFIG_HOME=${_xdg_root}/config"
            "XDG_CACHE_HOME=${_xdg_root}/cache"
            "XDG_DATA_HOME=${_xdg_root}/data"
            "XDG_STATE_HOME=${_xdg_root}/state"
            "XDG_CONFIG_DIRS=${_xdg_root}/config-dirs")
        foreach(_pair IN LISTS _xdg_pairs)
            _vela_qt_test_env_key("${_pair}" _key)
            if(NOT "${_key}" IN_LIST _caller_env_keys)
                list(APPEND _env "${_pair}")
            endif()
        endforeach()
    endif()

    list(APPEND _env ${_arg_ENVIRONMENT})
    list(APPEND _envmod ${_arg_ENVIRONMENT_MODIFICATION})

    # When wrapping with dbus-run-session, convert a CMake target name at
    # COMMAND[0] into $<TARGET_FILE:...> so CTest runs the build-tree binary
    # and scripts/ci-lanes.py still classifies the test as Qt.
    set(_command ${_arg_COMMAND})
    if(_use_private_dbus)
        list(GET _command 0 _cmd_exe)
        list(REMOVE_AT _command 0)
        if(TARGET "${_cmd_exe}")
            set(_cmd_exe "$<TARGET_FILE:${_cmd_exe}>")
        endif()
        set(_command ${DBUS_RUN_SESSION_EXECUTABLE} -- ${_cmd_exe} ${_command})
    endif()

    add_test(NAME "${_arg_NAME}" COMMAND ${_command})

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
