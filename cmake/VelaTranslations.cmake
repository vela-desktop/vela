# SPDX-License-Identifier: GPL-3.0-or-later

# Let Qt normalize TS markup and discard empty and obsolete messages.
# Unfinished drafts retain their type attribute in the filtered output.
function(vela_read_translations path result)
    get_target_property(lconvert Qt6::lconvert LOCATION)
    execute_process(COMMAND "${lconvert}" -no-obsolete -no-untranslated -of ts -i "${path}"
        OUTPUT_VARIABLE filtered COMMAND_ERROR_IS_FATAL ANY)
    set(${result} "${filtered}" PARENT_SCOPE)
endfunction()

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
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
        get_property(enabled GLOBAL PROPERTY VELA_TRANSLATION_CODES)
        if(NOT code IN_LIST enabled)
            vela_read_translations("${path}" filtered)
            # Empty plural or length-variant tags alone aren't translated text.
            string(REGEX REPLACE "</?(lengthvariant|numerusform)( variants=\"yes\")?>" "" filtered "${filtered}")
            if(filtered MATCHES "<translation( variants=\"yes\")?>[ \t\r\n]*([^ \t\r\n<]|<[a-z])")
                set_property(GLOBAL APPEND PROPERTY VELA_TRANSLATION_CODES "${code}")
            endif()
        endif()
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
    get_property(codes GLOBAL PROPERTY VELA_TRANSLATION_CODES)
    list(SORT codes)
    list(PREPEND codes en)
    list(JOIN codes "," languages)
    file(CONFIGURE OUTPUT "${PROJECT_BINARY_DIR}/i18n/vela_languages.h"
        CONTENT "#pragma once\n#define VELA_LANGUAGE_CODES \"@languages@\"\n" @ONLY)
endfunction()
