# SPDX-License-Identifier: GPL-3.0-or-later

# Each app owns its catalogs. A new locale can arrive in one Weblate
# component before the others. Never manufacture empty TS files for them.
function(vela_add_translations target directory)
    file(GLOB catalogs CONFIGURE_DEPENDS LIST_DIRECTORIES false
        "${CMAKE_CURRENT_SOURCE_DIR}/${directory}/${target}_*.ts")
    set(translations)
    foreach(path IN LISTS catalogs)
        get_filename_component(filename "${path}" NAME)
        if(NOT filename MATCHES "^${target}_([a-z][a-z][a-z]?([-_][A-Za-z0-9]+)*)[.]ts$")
            message(WARNING "Ignoring invalid translation filename: ${filename}")
            continue()
        endif()
        set(code "${CMAKE_MATCH_1}")
        if(code STREQUAL "en")
            # Files has a separate English plurals-only catalog.
            continue()
        endif()
        list(APPEND translations "${path}")
        set_property(GLOBAL APPEND PROPERTY VELA_TRANSLATION_CODES "${code}")
    endforeach()

    qt_add_translations(TARGETS ${target} ${ARGN}
        TS_FILES ${translations}
        RESOURCE_PREFIX /i18n
        LUPDATE_TARGET ${target}_lupdate
        LRELEASE_TARGET ${target}_lrelease
        LUPDATE_OPTIONS -source-language en -no-obsolete -locations none)
endfunction()

# Write one allowlist for the language picker and all consumers of vela.conf.
function(vela_write_languages)
    get_property(codes GLOBAL PROPERTY VELA_TRANSLATION_CODES)
    list(REMOVE_DUPLICATES codes)
    list(SORT codes)
    list(PREPEND codes en)
    list(JOIN codes "," languages)
    file(CONFIGURE OUTPUT "${PROJECT_BINARY_DIR}/i18n/vela_languages.h"
        CONTENT "#pragma once\n#define VELA_LANGUAGE_CODES \"@languages@\"\n" @ONLY)
endfunction()
