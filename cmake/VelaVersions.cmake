# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Reads VELA_VERSION from packaging/versions.conf, the single source of this
# branch's version. project(VERSION)
# keeps a literal copy only because vela-update and PKGBUILD from before
# versions.conf parse it with sed: configuring stops when the two differ.

set(VELA_VERSIONS_FILE "${PROJECT_SOURCE_DIR}/packaging/versions.conf")
if(NOT EXISTS "${VELA_VERSIONS_FILE}")
    message(FATAL_ERROR "Missing version metadata file: packaging/versions.conf")
endif()
# Editing the file reconfigures, so the check below never goes stale.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${VELA_VERSIONS_FILE}")

set(_vela_version_formats
    VELA_VERSION "^[0-9]+\\.[0-9]+\\.[0-9]+$")
set(_vela_version_keys VELA_VERSION)
foreach(_key IN LISTS _vela_version_keys)
    unset(_vela_seen_${_key})
endforeach()

file(STRINGS "${VELA_VERSIONS_FILE}" _vela_version_lines)
foreach(_line IN LISTS _vela_version_lines)
    if(_line MATCHES "^[ \t]*(#|$)")
        continue()
    endif()
    if(NOT _line MATCHES "^([A-Z_]+)=([^ \t]*)$")
        message(FATAL_ERROR "packaging/versions.conf: invalid line '${_line}'")
    endif()
    set(_key "${CMAKE_MATCH_1}")
    set(_value "${CMAKE_MATCH_2}")
    if(NOT _key IN_LIST _vela_version_keys)
        message(FATAL_ERROR "packaging/versions.conf: unknown key ${_key}")
    endif()
    if(DEFINED _vela_seen_${_key})
        message(FATAL_ERROR "packaging/versions.conf: ${_key} is defined twice")
    endif()
    list(FIND _vela_version_formats ${_key} _index)
    math(EXPR _index "${_index} + 1")
    list(GET _vela_version_formats ${_index} _format)
    if(NOT _value MATCHES "${_format}")
        message(FATAL_ERROR "packaging/versions.conf: invalid ${_key}=${_value}")
    endif()
    set(_vela_seen_${_key} TRUE)
    set(${_key} "${_value}")
endforeach()
foreach(_key IN LISTS _vela_version_keys)
    if(NOT DEFINED _vela_seen_${_key})
        message(FATAL_ERROR "packaging/versions.conf: missing ${_key}")
    endif()
endforeach()

if(NOT VELA_VERSION STREQUAL PROJECT_VERSION)
    message(FATAL_ERROR
        "CMakeLists.txt project(VERSION ${PROJECT_VERSION}) differs from "
        "packaging/versions.conf VELA_VERSION=${VELA_VERSION}: "
        "edit both, or let scripts/release.py do it")
endif()
