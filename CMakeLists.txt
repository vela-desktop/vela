# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.22)

project(vela
    VERSION 0.3.0
    DESCRIPTION "A modern, fluid and sharp desktop environment for Linux"
    LANGUAGES C CXX)

# Version metadata comes from packaging/versions.conf.
include(cmake/VelaVersions.cmake)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# CPU code generation and compiler feature probes (also tested standalone).
include(cmake/VelaCpuTarget.cmake)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

# Files workers can execute the same instrumented line concurrently.
# Lost gcov updates make the reconstructed branch counts negative.
foreach(language IN ITEMS C CXX)
    if(NOT CMAKE_${language}_COMPILER_ID STREQUAL "GNU")
        continue()
    endif()
    if(CMAKE_${language}_FLAGS MATCHES "(^|[ \t])--coverage([ \t]|$)")
        add_compile_options("$<$<COMPILE_LANGUAGE:${language}>:-fprofile-update=atomic>")
        continue()
    endif()
    foreach(config IN LISTS CMAKE_CONFIGURATION_TYPES CMAKE_BUILD_TYPE)
        string(TOUPPER "${config}" config_upper)
        if(CMAKE_${language}_FLAGS_${config_upper} MATCHES "(^|[ \t])--coverage([ \t]|$)")
            add_compile_options("$<$<AND:$<COMPILE_LANGUAGE:${language}>,$<CONFIG:${config}>>:-fprofile-update=atomic>")
        endif()
    endforeach()
endforeach()

# When generating a Debian package without explicit install paths, match
# CPack's /usr prefix and the libexec/vela helper directory that vela-update
# and vela-update-beta search. Placed before GNUInstallDirs so
# CMAKE_INSTALL_FULL_LIBEXECDIR matches the packaged paths.
if(VELA_PACKAGE_DEB)
    if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
        set(CMAKE_INSTALL_PREFIX "/usr" CACHE PATH "Install path prefix" FORCE)
    endif()
    if(NOT DEFINED CMAKE_INSTALL_LIBEXECDIR)
        set(CMAKE_INSTALL_LIBEXECDIR "libexec/vela" CACHE PATH "Private executable directory for Vela helpers")
    endif()
endif()

include(GNUInstallDirs)

# PAM and xdg-desktop-portal-wlr read /etc whatever the prefix is, so this
# isn't CMAKE_INSTALL_SYSCONFDIR (/usr/local/etc by default). For packages
# that can only write below their own prefix, whose system then links the
# files into /etc. Not a PATH: CMake would make "etc" absolute.
set(VELA_INSTALL_SYSCONFDIR "/etc" CACHE STRING "Where to install Vela's files for /etc")

# Resolve dynamic symbols before starting an executable and make the complete
# relocation table read-only. Distribution toolchains often add these flags,
# but release artifacts built directly with CMake need the same protection.
include(CheckLinkerFlag)
check_linker_flag(C "LINKER:-z,relro,-z,now" VELA_LINKER_FULL_RELRO)
if(VELA_LINKER_FULL_RELRO)
    add_link_options("LINKER:-z,relro,-z,now")
endif()

# Qt6::Gui and Qt6::Quick put OpenGL on the link line of everything that uses
# them. Record only the libraries a program calls, as distribution flags do.
check_linker_flag(C "LINKER:--as-needed" VELA_LINKER_AS_NEEDED)
if(VELA_LINKER_AS_NEEDED)
    add_link_options("LINKER:--as-needed")
endif()

include(cmake/VelaDevelopment.cmake)

option(VELA_BUILD_CAPTURE_TOOLS "Build the lightweight screen-dump CLI separately from the GPU test tools" OFF)
option(VELA_BUILD_GPU_TEST_TOOLS "Build GPU-intensive test clients (only relevant when VELA_BUILD_TOOLS=ON)" ON)

option(VELA_BUILD_TREE_PATHS "Allow daemons run from the build tree to use local commands and clients" ON)
option(VELA_BUILD_COMPOSITOR "Build the compositor (needs wlroots)" ON)
option(VELA_BUILD_UPDATER "Build Vela's updater; OFF where only the system's package manager updates Vela" ON)
option(VELA_BUILD_FUZZERS "Build libFuzzer fuzz targets (needs Clang)" OFF)
option(VELA_BUILD_SHELL "Build the shell, Files and Settings (needs Qt 6 and LayerShellQt)" ON)
option(VELA_BUILD_SECRETS "Build the separate Vela Secrets prototype session (for disposable VMs)" OFF)
if(VELA_BUILD_SECRETS)
    if(NOT VELA_BUILD_SHELL OR NOT VELA_BUILD_COMPOSITOR)
        message(FATAL_ERROR "The Vela Secrets session needs both the compositor and the shell")
    endif()
    set(VELA_OO7_DAEMON "/usr/libexec/oo7-daemon" CACHE FILEPATH "Absolute path to the packaged oo7 daemon")
    if(NOT VELA_OO7_DAEMON MATCHES "^/[-A-Za-z0-9_./+]+/oo7-daemon$")
        message(FATAL_ERROR "Set VELA_OO7_DAEMON to an absolute path ending in /oo7-daemon")
    endif()
endif()
option(VELA_BUILD_TOOLS "Build the test tools (vela-screen-dump, vela-windows, vela-input...) and the tests (ctest)" ON)
if(VELA_BUILD_FUZZERS AND NOT VELA_BUILD_COMPOSITOR AND NOT VELA_BUILD_SHELL)
    message(FATAL_ERROR "VELA_BUILD_FUZZERS requires VELA_BUILD_COMPOSITOR or VELA_BUILD_SHELL. For a standalone build, use sh fuzz/build.sh.")
endif()
if(VELA_BUILD_TOOLS)
    enable_testing()
    include(cmake/VelaQtTest.cmake)
    find_package(Python3 3.13 REQUIRED COMPONENTS Interpreter)
    add_test(NAME benchmark-core COMMAND ${Python3_EXECUTABLE} -m unittest discover
        -s ${PROJECT_SOURCE_DIR}/benchmarks/tests -v)
    # Archive and campaign fixtures sync files and directories under parallel CI load.
    set_tests_properties(benchmark-core PROPERTIES
        ENVIRONMENT "PYTHONPATH=${PROJECT_SOURCE_DIR}/benchmarks" TIMEOUT 120)
    # Use the same class-level parallelism as Build. On hosted runners the
    # suite took 153 seconds even before contention with sanitizer tests.
    add_test(NAME packaging-update COMMAND ${Python3_EXECUTABLE}
        "${PROJECT_SOURCE_DIR}/scripts/ci/packaging-tests.py")
    set_tests_properties(packaging-update PROPERTIES TIMEOUT 600 PROCESSORS 4 LABELS distro-packaging)
    add_test(NAME script-tests COMMAND ${Python3_EXECUTABLE} -m unittest discover
        -s ${PROJECT_SOURCE_DIR}/scripts/tests -v)
    # The script suite runs Git and release-signing subprocesses under parallel CI load.
    set_tests_properties(script-tests PROPERTIES TIMEOUT 120)
    add_test(NAME documentation COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/scripts/check-docs.py)
    add_test(NAME shared-values COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/scripts/check-shared-values.py)
    # Direct libc allocations outside common/alloc (docs/memory-allocation-policy.md, "Enforcement").
    add_test(NAME allocation-sites COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/scripts/check-allocations.py)
    # The context menu entries' keys: the menus' and Settings' (docs/renderer.md §14.12).
    add_test(NAME context-menu-keys COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/scripts/check-menu-keys.py)
    # Enforces Theme motion tokens and fading state colors, failing on unexempted violations (docs/visual-coherence.md §6.11).
    add_test(NAME qml-motion COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/scripts/check-qml-motion.py)
    add_test(NAME functional-harness COMMAND ${Python3_EXECUTABLE} -m unittest discover
        -s ${PROJECT_SOURCE_DIR}/tests/harness -v)
    set_tests_properties(documentation shared-values allocation-sites context-menu-keys qml-motion
        functional-harness PROPERTIES TIMEOUT 30)
    set_tests_properties(functional-harness PROPERTIES
        ENVIRONMENT "PYTHONPATH=${PROJECT_SOURCE_DIR}/tests/functional")
endif()

option(VELA_BUILD_REPORT "Build the standalone diagnostic reporter (needs Python 3.13+)" ON)
if(VELA_BUILD_REPORT)
    add_subdirectory(report)
endif()

# The allocation helpers, in every build: the C code allocates through them,
# and every C++ program installs their new handler (alloc/new_handler.h).
add_subdirectory(common/alloc)
# The shortcut table and matcher (needs xkbcommon), for the compositor, the
# shell, Settings and the lock screen only: a reporter-only build must not need xkbcommon.
if(VELA_BUILD_COMPOSITOR OR VELA_BUILD_SHELL)
    add_subdirectory(common/shortcuts)
    # The terminal lookup and vela-terminal (Win+Enter, the updater, Settings).
    add_subdirectory(common/terminal)
endif()
if(VELA_BUILD_COMPOSITOR)
    add_subdirectory(common/caller)
    add_subdirectory(compositor)
    add_subdirectory(brightness)
    add_subdirectory(bluetooth)
    if(VELA_BUILD_UPDATER)
        add_subdirectory(updates)
    endif()
    add_subdirectory(session)
endif()
option(VELA_BUILD_POLKIT "Build the polkit agent (needs polkit-agent-1; the prompt also needs the shell's Qt)" ON)
if(VELA_BUILD_SHELL OR VELA_BUILD_CAPTURE_TOOLS OR VELA_BUILD_TOOLS)
    add_subdirectory(capture)
endif()
if(VELA_BUILD_SHELL)
    if(VELA_BUILD_TOOLS)
        configure_file(cmake/CheckQtImports.cmake.in CheckQtImports.cmake @ONLY)
        function(vela_add_qt_import_test name target)
            add_test(NAME ${name} COMMAND ${CMAKE_COMMAND}
                -P "${PROJECT_BINARY_DIR}/CheckQtImports.cmake" -- "$<TARGET_FILE:${target}>")
        endfunction()
    endif()
    find_package(Qt6 6.7 REQUIRED COMPONENTS LinguistTools)
    include(cmake/VelaTranslations.cmake)

    # A model and its meta-object have the same dependencies in the app
    # and in its tests. Keep test-only definitions on the executables.
    function(vela_add_model target source)
        add_library(${target} STATIC src/${source}.cpp src/${source}.h)
        target_compile_options(${target} PRIVATE -Wall -Wextra)
        target_link_libraries(${target} PUBLIC ${ARGN})
    endfunction()

    add_subdirectory(common)
    add_subdirectory(shell)
    add_subdirectory(settings)
    add_subdirectory(explorer)
    add_subdirectory(lock)
    if(VELA_BUILD_SECRETS)
        add_subdirectory(secrets)
    endif()
    # Theme and style files and the styles' pictures (docs/configuration.md,
    # "Theme files"): theme= and the *-style= keys of vela.conf pick them.
    install(DIRECTORY themes/ DESTINATION ${CMAKE_INSTALL_DATADIR}/vela/themes FILES_MATCHING PATTERN "*.conf" PATTERN "*.png")
endif()
if(VELA_BUILD_COMPOSITOR OR VELA_BUILD_SHELL)
    # Parsers of untrusted bytes: replayed in ctest, fuzzed with libFuzzer
    # when VELA_BUILD_FUZZERS is on (docs/testing.md, "Fuzzing").
    add_subdirectory(fuzz)
endif()
if(VELA_BUILD_POLKIT)
    add_subdirectory(polkit)
endif()
if(VELA_BUILD_SHELL)
    vela_write_languages()
    # Keep embedded sources and bytecode, but avoid qmlcachegen's native
    # bindings to private Qt Declarative helpers (docs/qt-private-api.md).
    set(vela_qml_apps vela-shell vela-settings vela-files)
    if(TARGET vela-secrets)
        list(APPEND vela_qml_apps vela-secrets)
    endif()
    if(VELA_BUILD_POLKIT)
        list(APPEND vela_qml_apps vela-polkit-prompt)
    endif()
    set(vela_qml_modules vela-controls vela-bluetooth-ui ${vela_qml_apps})
    if(VELA_BUILD_TOOLS)
        # This test embeds the production taskbar and notification center.
        list(APPEND vela_qml_modules vela-taskbar-test)
    endif()
    set(vela_cachegen_args --only-bytecode)
    # Qt 6.12 emits an AOT validator even with no native bindings. In
    # unoptimized builds it still imports a private Qt QML symbol.
    get_directory_property(vela_qt_version DIRECTORY common DEFINITION Qt6_VERSION)
    if(vela_qt_version VERSION_GREATER_EQUAL 6.12)
        list(APPEND vela_cachegen_args --no-aot-validation)
    endif()
    # Only batch the C++ arrays generated by qmlcachegen. Group mode keeps
    # hand-written files independent for incremental builds and analysers.
    # Older Qt layouts without matching sources keep the normal build.
    function(vela_group_qml_cache target)
        get_target_property(sources ${target} SOURCES)
        set(index 0)
        foreach(source IN LISTS sources)
            if(source MATCHES "/qmlcache/.*_(qml|js|mjs)[.]cpp$")
                math(EXPR group "${index} / 32")
                set_source_files_properties("${source}" TARGET_DIRECTORY ${target}
                    PROPERTIES UNITY_GROUP "qml_cache_${group}")
                math(EXPR index "${index} + 1")
            endif()
        endforeach()
        if(index GREATER 1)
            set_target_properties(${target} PROPERTIES UNITY_BUILD ON UNITY_BUILD_MODE GROUP)
        endif()
    endfunction()

    foreach(target IN LISTS vela_qml_modules)
        set_property(TARGET ${target} PROPERTY QT_QMLCACHEGEN_ARGUMENTS ${vela_cachegen_args})
        if(NOT DEFINED CMAKE_UNITY_BUILD)
            vela_group_qml_cache(${target})
        endif()
    endforeach()
    if(VELA_BUILD_TOOLS)
        foreach(app IN LISTS vela_qml_apps ITEMS vela-lock vela-report-gui xdg-desktop-portal-vela)
            if(TARGET ${app})
                vela_add_qt_import_test(${app}-qt-imports ${app})
            endif()
        endforeach()
    endif()
endif()
if(VELA_BUILD_TOOLS OR VELA_BUILD_CAPTURE_TOOLS)
    add_subdirectory(tools)
endif()

# Build the desktop from a development tree without first building every
# test executable. Keep optional components in sync with install(TARGETS).
add_custom_target(vela-desktop)
foreach(program IN ITEMS vela-compositor vela-brightness vela-bluetooth vela-update-daemon xdg-desktop-portal-vela
        vela-login-watch vela-terminal vela-shell vela-settings vela-files vela-lock vela-secrets
        vela-polkit-agent vela-polkit-prompt vela-report-gui)
    if(TARGET ${program})
        add_dependencies(vela-desktop ${program})
    endif()
endforeach()

if(VELA_BUILD_TOOLS)
    # The functional and sharpness tests, in sessions without a display
    # (tests/functional): they need the compositor and a GPU; without a GPU
    # they are reported as skipped (code 77).
    if(VELA_BUILD_COMPOSITOR)
        # Python launches these helpers and loads the fault-injection
        # modules by path, so CMake cannot infer the dependencies.
        add_custom_target(vela-gpu-tests)
        add_dependencies(vela-gpu-tests vela-desktop vela-cursor-allocator-test
            vela-compositor-alloc-count vela-compositor-region-fail
            vela-getline-fail-preload vela-libc-fail-preload)
        if(VELA_BUILD_SHELL)
            add_dependencies(vela-gpu-tests vela-displays-test vela-customshortcuts-test)
        endif()
        get_property(clients DIRECTORY tools PROPERTY BUILDSYSTEM_TARGETS)
        foreach(client IN LISTS clients)
            get_target_property(kind ${client} TYPE)
            if(kind STREQUAL "EXECUTABLE")
                add_dependencies(vela-gpu-tests ${client})
            endif()
        endforeach()

        if(Python3_FOUND)
            # Exercise the CPU ICD separately so it never satisfies a GPU lane.
            add_test(NAME compositor.lavapipe
                COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/functional/lavapipe.py)
            set_tests_properties(compositor.lavapipe PROPERTIES ENVIRONMENT "VELA_BUILD=${CMAKE_BINARY_DIR}"
                SKIP_RETURN_CODE 77 TIMEOUT 90 LABELS lavapipe)
            # One entry per module (test_shell.py becomes functional-shell),
            # so each stays well within its timeout however the suite grows.
            file(GLOB VELA_FUNCTIONAL_MODULES CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/tests/functional/test_*.py)
            set(VELA_FUNCTIONAL_TESTS)
            foreach(module_path IN LISTS VELA_FUNCTIONAL_MODULES)
                get_filename_component(module ${module_path} NAME_WE)
                string(REGEX REPLACE "^test_" "" name ${module})
                string(REPLACE "_" "-" name ${name})
                add_test(NAME functional-${name}
                    COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/functional/run.py ${module})
                list(APPEND VELA_FUNCTIONAL_TESTS functional-${name})
            endforeach()
            add_test(NAME sharpness COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/functional/run.py --sharpness)
            add_test(NAME sharpness-cpu COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/functional/run.py --sharpness
                --sync-file=0)
            set_tests_properties(${VELA_FUNCTIONAL_TESTS} sharpness sharpness-cpu PROPERTIES
                ENVIRONMENT "VELA_BUILD=${CMAKE_BINARY_DIR}"
                SKIP_RETURN_CODE 77
                TIMEOUT 600
                LABELS gpu
                RUN_SERIAL TRUE)
            set_property(TEST ${VELA_FUNCTIONAL_TESTS} APPEND PROPERTY LABELS functional)
        endif()
    endif()
    # A private PipeWire and WirePlumber for the audio tests (docs/audio.md).
    add_subdirectory(tests/audio)
    # A fake BlueZ for vela-bluetooth (docs/bluetooth.md §11).
    if(TARGET vela-bluetooth-testing AND VELA_BUILD_SHELL)
        add_subdirectory(tests/bluetooth)
    endif()
    # A fake vela-update, terminal and NetworkManager for vela-update-daemon
    # (docs/updates.md §10).
    if(TARGET vela-update-daemon-testing AND VELA_BUILD_SHELL)
        add_subdirectory(tests/updates)
    endif()

    if(VELA_FAST_TESTS)
        vela_fast_test_sources("${PROJECT_SOURCE_DIR}")
    endif()
    include(cmake/VelaMemcheck.cmake)

    # Memcheck runs a test tens of times slower: its workflow multiplies every
    # declared TIMEOUT (docs/ci-lanes.md, "Stage 3").
    set(VELA_TEST_TIMEOUT_SCALE 1 CACHE STRING "Multiply every declared test TIMEOUT by this")
    if(NOT VELA_TEST_TIMEOUT_SCALE EQUAL 1)
        if(CMAKE_VERSION VERSION_LESS 3.28)
            message(FATAL_ERROR "VELA_TEST_TIMEOUT_SCALE needs CMake 3.28")
        endif()
        function(vela_scale_test_timeouts directory)
            get_property(tests DIRECTORY ${directory} PROPERTY TESTS)
            foreach(test IN LISTS tests)
                # Start the longest Memcheck cases before the short tests.
                if(test MATCHES "^(fuzz-replay[.]notifications|compositor[.]text|files-views-(tabdestinations|tabs|tabarrivals))$")
                    set_tests_properties(${test} DIRECTORY ${directory} PROPERTIES COST 3)
                elseif(test MATCHES "^(settings-(controls(-no-effects)?|customshortcuts)|files-(views(-conflicts|-renamelayout)?|(conflicts|renamelayout)-expressive))$")
                    set_tests_properties(${test} DIRECTORY ${directory} PROPERTIES COST 2)
                elseif(test MATCHES "^(shell-(controls|taskbar)(-no-effects)?|files-(views-rename|rename-expressive))$")
                    set_tests_properties(${test} DIRECTORY ${directory} PROPERTIES COST 1)
                endif()
                get_test_property(${test} TIMEOUT DIRECTORY ${directory} timeout)
                if(timeout)
                    math(EXPR timeout "${timeout} * ${VELA_TEST_TIMEOUT_SCALE}")
                    set_tests_properties(${test} DIRECTORY ${directory} PROPERTIES TIMEOUT ${timeout})
                endif()
            endforeach()
            get_property(children DIRECTORY ${directory} PROPERTY SUBDIRECTORIES)
            foreach(child IN LISTS children)
                vela_scale_test_timeouts(${child})
            endforeach()
        endfunction()
        vela_scale_test_timeouts(${PROJECT_SOURCE_DIR})
    endif()
endif()

# Experimental Ubuntu 26.10 binary package. Opt-in so other distributions and
# local builds do not accidentally produce Debian packages.
option(VELA_PACKAGE_DEB "Enable experimental Debian package generation" OFF)
if(VELA_PACKAGE_DEB)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
        message(FATAL_ERROR "Vela DEB packaging requires Linux")
    endif()
    set(CPACK_GENERATOR "DEB")
    set(VELA_PACKAGE_CHANNEL "experimental" CACHE STRING "Vela distribution channel (experimental or beta)")
    if(VELA_PACKAGE_CHANNEL STREQUAL "beta")
        set(CPACK_PACKAGE_NAME "vela")
        set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
        set(CPACK_DEBIAN_PACKAGE_CONFLICTS "vela-git")
        set(CPACK_DEBIAN_PACKAGE_REPLACES "vela-git")
    elseif(VELA_PACKAGE_CHANNEL STREQUAL "experimental")
        set(CPACK_PACKAGE_NAME "vela-git")
        set(CPACK_DEBIAN_PACKAGE_CONFLICTS "vela")
        set(CPACK_DEBIAN_PACKAGE_REPLACES "vela")
        set(CPACK_DEBIAN_PACKAGE_SUGGESTS "mesa-vulkan-drivers")
    else()
        message(FATAL_ERROR "Unknown VELA_PACKAGE_CHANNEL: ${VELA_PACKAGE_CHANNEL}")
    endif()
    # Embed the selected revision in Debian Version for reliable updater comparisons.
    # Unstamped local/CI preview builds retain the ordinary project version.
    set(VELA_PACKAGE_COMMIT "" CACHE STRING "Short Git commit for the DEB version")
    if(VELA_PACKAGE_CHANNEL STREQUAL "experimental" AND NOT VELA_PACKAGE_COMMIT STREQUAL "")
        string(LENGTH "${VELA_PACKAGE_COMMIT}" VELA_PACKAGE_COMMIT_LENGTH)
        if(NOT VELA_PACKAGE_COMMIT MATCHES "^[0-9a-f]+$" OR
           VELA_PACKAGE_COMMIT_LENGTH LESS 7 OR VELA_PACKAGE_COMMIT_LENGTH GREATER 40)
            message(FATAL_ERROR "VELA_PACKAGE_COMMIT must be a hexadecimal Git commit abbreviation")
        endif()
        set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}+git${VELA_PACKAGE_COMMIT}")
    endif()
    set(CPACK_PACKAGE_VENDOR "Vela Desktop")
    set(CPACK_PACKAGE_CONTACT "Vela contributors <dev@velade.org>")
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "${PROJECT_DESCRIPTION}")
    set(CPACK_RESOURCE_FILE_LICENSE "${PROJECT_SOURCE_DIR}/LICENSE")
    set(CPACK_DEBIAN_PACKAGE_MAINTAINER "${CPACK_PACKAGE_CONTACT}")
    set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
    # Stripped, as makepkg and rpmbuild do: with debug info the 0.1.0 DEB was
    # 78 MiB. Build IDs stay, so a backtrace can still be matched to the binary.
    set(CPACK_STRIP_FILES ON)
    set(CPACK_DEBIAN_COMPRESSION_TYPE "xz")
    # Executables, icon themes and launch scripts require these at runtime
    # even when not linked as ELF libraries (shlibdeps handles the rest).
    # Vela uses Breeze by default; Qt needs the SVG icon engine to render it.
    # ScreenCast and Screenshot use wlr; this is required even without Recommends.
    # Compress and Extract All invoke bsdtar from libarchive-tools.
    set(CPACK_DEBIAN_PACKAGE_DEPENDS
        "git, curl, apt, dpkg, sudo, util-linux, libarchive-tools, xdg-utils, xdg-terminal-exec, xdg-desktop-portal-wlr, breeze-icon-theme, qt6-svg-plugins, qt6-wayland, layer-shell-qt, xwayland, pipewire, wireplumber, polkitd, systemd, dbus-user-session, python3 (>= 3.13), qml6-module-qtquick, qml6-module-qtquick-controls, qml6-module-qtquick-layouts, qml6-module-qtqml-workerscript")
    # Beta updates require cosign to verify signed release provenance, matching
    # Arch's PKGBUILD.beta (Ubuntu 26.10 ships cosign in universe).
    if(VELA_PACKAGE_CHANNEL STREQUAL "beta")
        string(APPEND CPACK_DEBIAN_PACKAGE_DEPENDS ", cosign")
    endif()
    # Bluetooth needs only BlueZ (docs/bluetooth.md §10), as Fedora's
    # Recommends and Arch's optional dependency. Settings > Updates runs
    # vela-update in a terminal (docs/updates.md §6.3): xdg-terminal-exec
    # (Depends) picks any one installed, Konsole by default. GTK remains a
    # recommended backend for generic portals; wlr is a hard dependency for
    # screen capture (session/vela-portals.conf). qml6-module-qtmultimedia
    # powers File Explorer's video/audio quick preview, matching Arch and Fedora.
    set(CPACK_DEBIAN_PACKAGE_RECOMMENDS
        "bluez, konsole | x-terminal-emulator, qml6-module-qtmultimedia, upower, xdg-desktop-portal, xdg-desktop-portal-gtk")
    # Unlike the native Arch/Fedora specs, CPack installs these explicitly.
    if(VELA_BUILD_UPDATER)
        install(PROGRAMS "${PROJECT_SOURCE_DIR}/packaging/vela-update"
            DESTINATION "${CMAKE_INSTALL_BINDIR}")
        install(PROGRAMS "${PROJECT_SOURCE_DIR}/packaging/vela-update-beta"
            DESTINATION "${CMAKE_INSTALL_LIBEXECDIR}")
        install(FILES "${PROJECT_SOURCE_DIR}/packaging/verify-attestation.py"
            "${PROJECT_SOURCE_DIR}/packaging/vela-update-packages"
            DESTINATION "${CMAKE_INSTALL_LIBEXECDIR}")
        install(PROGRAMS "${PROJECT_SOURCE_DIR}/packaging/vela-update-state"
            DESTINATION "${CMAKE_INSTALL_LIBEXECDIR}")
    endif()
    set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
    include(CPack)
endif()
