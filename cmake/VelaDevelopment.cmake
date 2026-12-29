# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

option(VELA_DEV_TOOLS "Use ccache and LLD when available for local development" OFF)
option(VELA_FAST_TESTS "Reduce optimization and debug info in RelWithDebInfo test sources" OFF)
option(VELA_TEST_PCH "Precompile GoogleTest for the compositor test suite" OFF)

function(vela_try_lld)
    if(DEFINED CMAKE_LINKER_TYPE)
        return()
    endif()
    # Respect the toolchain's linker, including per-configuration overrides.
    set(configs "" ${CMAKE_BUILD_TYPE} ${CMAKE_CONFIGURATION_TYPES})
    foreach(config IN LISTS configs)
        string(TOUPPER "${config}" suffix)
        if(suffix)
            string(PREPEND suffix "_")
        endif()
        # LLD cannot read GCC's LTO objects. Recheck before using cached
        # linker probes, since IPO can change on an existing build tree.
        foreach(lang IN ITEMS C CXX)
            if(CMAKE_${lang}_COMPILER_ID STREQUAL "GNU" AND
               (CMAKE_INTERPROCEDURAL_OPTIMIZATION${suffix} OR
                CMAKE_${lang}_FLAGS${suffix} MATCHES "(^|[ \t])-flto(=|[ \t]|$)"))
                return()
            endif()
        endforeach()
        foreach(kind IN ITEMS C CXX EXE_LINKER MODULE_LINKER SHARED_LINKER)
            if(CMAKE_${kind}_FLAGS${suffix} MATCHES "-fuse-ld=|--ld-path=")
                return()
            endif()
        endforeach()
    endforeach()
    # Multiple link steps run in parallel under Ninja.
    include(CheckLinkerFlag)
    set(flags -fuse-ld=lld "LINKER:--threads=2")
    check_linker_flag(C "${flags}" VELA_C_LLD)
    check_linker_flag(CXX "${flags}" VELA_CXX_LLD)
    if(VELA_C_LLD AND VELA_CXX_LLD)
        add_link_options(${flags})
    endif()
endfunction()

if(VELA_DEV_TOOLS)
    find_program(VELA_CCACHE ccache)
    if(VELA_CCACHE)
        foreach(lang IN ITEMS C CXX)
            if(NOT DEFINED CMAKE_${lang}_COMPILER_LAUNCHER)
                set(CMAKE_${lang}_COMPILER_LAUNCHER "${VELA_CCACHE}")
            endif()
        endforeach()
    endif()
    vela_try_lld()
endif()

# A test executable may also compile production code or generated QML.
# Limit the flags to its own test sources, even when another target in
# the same directory uses the same file. -Og keeps glibc fortification.
function(vela_fast_test_sources directory)
    set(flags "$<$<AND:$<CONFIG:RelWithDebInfo>,$<COMPILE_LANG_AND_ID:CXX,GNU,Clang>>:-Og;-g1>")
    get_property(targets DIRECTORY "${directory}" PROPERTY BUILDSYSTEM_TARGETS)
    foreach(target IN LISTS targets)
        get_target_property(libraries ${target} LINK_LIBRARIES)
        if(target STREQUAL "vela-compositor-tests" AND VELA_TEST_PCH)
            # This target is entirely GoogleTest. Its PCH needs matching flags.
            target_compile_options(${target} PRIVATE "${flags}")
        elseif(target MATCHES "^vela-(fake-bluez|updates-harness)$" OR
               (target MATCHES "-tests?$" AND
                libraries MATCHES "(^|;)(Qt6::(Quick)?Test|GTest::gtest_main|vela-updates-harness)(;|$)"))
            get_target_property(sources ${target} SOURCES)
            foreach(source IN LISTS sources)
                if(NOT source MATCHES "[.]cpp$" OR source MATCHES "[$]<")
                    continue()
                endif()
                get_filename_component(path "${source}" ABSOLUTE BASE_DIR "${directory}")
                file(RELATIVE_PATH relative "${PROJECT_SOURCE_DIR}" "${path}")
                if(relative MATCHES "(^|/)tests/" AND NOT relative MATCHES "^[.][.]/" AND EXISTS "${path}")
                    set_property(SOURCE "${path}" DIRECTORY "${directory}" APPEND PROPERTY COMPILE_OPTIONS
                        "$<$<STREQUAL:$<TARGET_PROPERTY:NAME>,${target}>:${flags}>")
                endif()
            endforeach()
        endif()
    endforeach()
    get_property(children DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
    foreach(child IN LISTS children)
        vela_fast_test_sources("${child}")
    endforeach()
endfunction()
