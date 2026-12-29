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
        # Empty catalogs still need lupdate. A first or last translation
        # can change the picker without adding or removing a file.
        list(APPEND translations "${path}")
        set_property(GLOBAL APPEND PROPERTY VELA_TRANSLATION_CATALOGS "${path}")
        set_property(GLOBAL APPEND_STRING PROPERTY VELA_TRANSLATION_MANIFEST "${code} ${path}\n")
    endforeach()

    # Without any inputs Qt synthesizes a project-wide source-language TS
    # in the source directory. Files still needs its explicit plurals file.
    if(NOT translations AND NOT "PLURALS_TS_FILE" IN_LIST ARGN)
        return()
    endif()
    qt_add_translations(TARGETS ${target} ${ARGN}
        TS_FILES ${translations}
        RESOURCE_PREFIX /i18n
        LUPDATE_TARGET ${target}_lupdate
        LRELEASE_TARGET ${target}_lrelease
        LRELEASE_OPTIONS -nounfinished
        LUPDATE_OPTIONS -source-language en -no-obsolete -locations none)
endfunction()

# Write one allowlist for the language picker and all consumers of vela.conf.
function(vela_write_languages)
    get_property(catalogs GLOBAL PROPERTY VELA_TRANSLATION_CATALOGS)
    get_property(entries GLOBAL PROPERTY VELA_TRANSLATION_MANIFEST)
    set(directory "${PROJECT_BINARY_DIR}/i18n")
    set(generator "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/GenerateLanguages.cmake")
    # The manifest also invalidates the header when a catalog disappears.
    file(CONFIGURE OUTPUT "${directory}/catalogs.txt" CONTENT "@entries@" @ONLY)
    add_custom_command(OUTPUT "${directory}/vela_languages.h"
        COMMAND "${CMAKE_COMMAND}" "-DLCONVERT=$<TARGET_FILE:Qt6::lconvert>"
            "-DMANIFEST=${directory}/catalogs.txt" "-DOUTPUT=${directory}/vela_languages.h"
            -P "${generator}"
        DEPENDS Qt6::lconvert "${generator}" "${directory}/catalogs.txt" ${catalogs}
        VERBATIM)
    add_library(vela-languages INTERFACE "${directory}/vela_languages.h")
    target_include_directories(vela-languages INTERFACE "${directory}")
endfunction()
