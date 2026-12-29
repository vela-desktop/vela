# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.22)

# Let Qt normalize TS markup and discard empty and obsolete messages.
# Unfinished drafts retain their type attribute in the filtered output.
file(STRINGS "${MANIFEST}" entries ENCODING UTF-8)
set(codes)
foreach(entry IN LISTS entries)
    string(REGEX MATCH "^([^ ]+) (.+)$" match "${entry}")
    set(code "${CMAKE_MATCH_1}")
    set(path "${CMAKE_MATCH_2}")
    if(code IN_LIST codes)
        continue()
    endif()
    execute_process(COMMAND "${LCONVERT}" -no-obsolete -no-untranslated -of ts -i "${path}"
        OUTPUT_VARIABLE filtered COMMAND_ERROR_IS_FATAL ANY)
    # Empty plural or length-variant tags alone aren't translated text.
    string(REGEX REPLACE "</?(lengthvariant|numerusform)( variants=\"yes\")?>" "" filtered "${filtered}")
    if(filtered MATCHES "<translation( variants=\"yes\")?>[ \t\r\n]*([^ \t\r\n<]|<[a-z])")
        list(APPEND codes "${code}")
    endif()
endforeach()

list(SORT codes)
list(PREPEND codes en)
list(JOIN codes "," languages)
file(CONFIGURE OUTPUT "${OUTPUT}"
    CONTENT "#pragma once\n#define VELA_LANGUAGE_CODES \"@languages@\"\n" @ONLY)
