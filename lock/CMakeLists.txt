# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# vela-lock: the lock screen (ext-session-lock-v1 + PAM).

find_package(Qt6 6.5 REQUIRED COMPONENTS Gui Svg)
find_package(PkgConfig REQUIRED)
pkg_check_modules(LOCK_DEPS REQUIRED IMPORTED_TARGET wayland-client xkbcommon)
pkg_get_variable(LOCK_WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
find_program(WAYLAND_SCANNER NAMES wayland-scanner REQUIRED)
find_library(PAM_LIBRARY pam REQUIRED)

set(LOCK_GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/protocols)
file(MAKE_DIRECTORY ${LOCK_GENERATED_DIR})
set(LOCK_PROTOCOL_SOURCES)
foreach(xml
        staging/ext-session-lock/ext-session-lock-v1.xml
        staging/fractional-scale/fractional-scale-v1.xml
        stable/viewporter/viewporter.xml)
    get_filename_component(name ${xml} NAME_WE)
    set(header ${LOCK_GENERATED_DIR}/${name}-client-protocol.h)
    set(code ${LOCK_GENERATED_DIR}/${name}-protocol.c)
    add_custom_command(
        OUTPUT ${header} ${code}
        COMMAND ${WAYLAND_SCANNER} client-header ${LOCK_WAYLAND_PROTOCOLS_DIR}/${xml} ${header}
        COMMAND ${WAYLAND_SCANNER} private-code ${LOCK_WAYLAND_PROTOCOLS_DIR}/${xml} ${code}
        DEPENDS ${LOCK_WAYLAND_PROTOCOLS_DIR}/${xml}
        COMMENT "Generating the ${name} client")
    list(APPEND LOCK_PROTOCOL_SOURCES ${header} ${code})
endforeach()

qt_add_executable(vela-lock main.cpp coredump.h drawing.h look.h secret.h pam_auth.h shm_pool.h ${LOCK_PROTOCOL_SOURCES})
# The shell's default wallpaper.
qt_add_resources(vela-lock "images"
    PREFIX "/vela"
    BASE ${PROJECT_SOURCE_DIR}
    FILES ${PROJECT_SOURCE_DIR}/images/vela_splash_169.svg)
target_include_directories(vela-lock PRIVATE ${LOCK_GENERATED_DIR} ${PROJECT_SOURCE_DIR}/common/src ${PROJECT_SOURCE_DIR}/shell/src)
target_compile_options(vela-lock PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
# The theme, the accent and its tonal roles (look.h).
target_link_libraries(vela-lock PRIVATE vela-alloc Qt6::Gui Qt6::Svg PkgConfig::LOCK_DEPS ${PAM_LIBRARY}
    vela-color vela-theme-tokens)

# Fast, display-independent pixel tests for the actual login blur implementation.
# These run in regular non-GPU CTest jobs and do not require a Wayland session.
if(VELA_BUILD_TOOLS)
    add_executable(vela-lock-blur-tests tests/test_wallpaper_blur.cpp)
    target_link_libraries(vela-lock-blur-tests PRIVATE Qt6::Gui)
    target_compile_options(vela-lock-blur-tests PRIVATE -Wall -Wextra)
    add_test(NAME lock-wallpaper-blur COMMAND vela-lock-blur-tests)
    set_tests_properties(lock-wallpaper-blur PROPERTIES TIMEOUT 30 LABELS unit)

    # The lock's theme, accent and colors (look.h), on private settings.
    add_executable(vela-lock-look-tests tests/test_lock_look.cpp)
    target_include_directories(vela-lock-look-tests PRIVATE ${PROJECT_SOURCE_DIR}/common/src)
    target_link_libraries(vela-lock-look-tests PRIVATE Qt6::Gui vela-color vela-theme-tokens)
    target_compile_options(vela-lock-look-tests PRIVATE -Wall -Wextra)
    add_test(NAME lock-look COMMAND vela-lock-look-tests)
    set_tests_properties(lock-look PROPERTIES TIMEOUT 30 LABELS unit)

    # The lock's drawing (drawing.h), painted offscreen and read back.
    add_executable(vela-lock-drawing-tests tests/test_lock_drawing.cpp)
    target_include_directories(vela-lock-drawing-tests PRIVATE ${PROJECT_SOURCE_DIR}/common/src)
    target_link_libraries(vela-lock-drawing-tests PRIVATE Qt6::Gui vela-color vela-theme-tokens)
    target_compile_options(vela-lock-drawing-tests PRIVATE -Wall -Wextra)
    add_test(NAME lock-drawing COMMAND vela-lock-drawing-tests)
    set_tests_properties(lock-drawing PROPERTIES TIMEOUT 30 LABELS unit)

    # Pure C++20 tests for vela-lock's security-sensitive pieces (no Qt,
    # Wayland server, or system PAM needed).
    add_executable(vela-lock-security-tests tests/test_lock_security.cpp)
    target_link_libraries(vela-lock-security-tests PRIVATE PkgConfig::LOCK_DEPS ${PAM_LIBRARY})
    target_compile_options(vela-lock-security-tests PRIVATE -Wall -Wextra -Werror)
    add_test(NAME lock-security COMMAND vela-lock-security-tests)
    set_tests_properties(lock-security PROPERTIES TIMEOUT 30 LABELS unit)
endif()

install(TARGETS vela-lock RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
# The PAM service: the same check as a console login.
install(FILES vela-lock.pam DESTINATION /etc/pam.d RENAME vela-lock)

# Translations: strings in the code are in English. Each language has its
# i18n/vela-lock_<lang>.ts (it: Italian, pt: Brazilian Portuguese, de: German), compiled
# into the executable as :/i18n/vela-lock_<lang>.qm and loaded by
# common/src/language.h. After changing texts:
#   cmake --build build --target update_translations
find_package(Qt6 6.7 REQUIRED COMPONENTS LinguistTools)
qt_add_translations(TARGETS vela-lock SOURCE_TARGETS vela-lock
    TS_FILES i18n/vela-lock_it.ts i18n/vela-lock_pt.ts i18n/vela-lock_de.ts
    RESOURCE_PREFIX /i18n
    LUPDATE_TARGET vela-lock_lupdate
    LRELEASE_TARGET vela-lock_lrelease
    LUPDATE_OPTIONS -source-language en -no-obsolete -locations none)
