# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# vela-lock: the lock screen (ext-session-lock-v1 + PAM).

find_package(Qt6 6.5 REQUIRED COMPONENTS Gui Svg DBus)
find_package(PkgConfig REQUIRED)
pkg_check_modules(LOCK_DEPS REQUIRED IMPORTED_TARGET wayland-client xkbcommon)
pkg_get_variable(LOCK_WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
find_program(WAYLAND_SCANNER NAMES wayland-scanner REQUIRED)
find_library(PAM_LIBRARY pam REQUIRED)

set(LOCK_GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/protocols)
file(MAKE_DIRECTORY ${LOCK_GENERATED_DIR})
set(LOCK_PROTOCOL_SOURCES)
# The cursor-shape protocol references zwp_tablet_tool_v2 even for mouse-only clients.
foreach(xml
        staging/cursor-shape/cursor-shape-v1.xml
        unstable/tablet/tablet-unstable-v2.xml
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

qt_add_executable(vela-lock main.cpp coredump.h drawing.h look.h secret.h pam_auth.h password_field.h
    artwork.h background.h glyphs.h handshake.h keyboard.h onscreenkeyboard.h status.h shm_pool.h ${LOCK_PROTOCOL_SOURCES})
set_target_properties(vela-lock PROPERTIES AUTOMOC ON)
# The shell's default wallpaper.
qt_add_resources(vela-lock "images"
    PREFIX "/vela"
    BASE ${PROJECT_SOURCE_DIR}
    FILES ${PROJECT_SOURCE_DIR}/images/vela_splash_169.svg)
target_include_directories(vela-lock PRIVATE ${LOCK_GENERATED_DIR} ${PROJECT_SOURCE_DIR}/common/src ${PROJECT_SOURCE_DIR}/shell/src)
target_compile_options(vela-lock PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
# The theme, the accent and its tonal roles (look.h); Ctrl+A as the other
# shortcuts find it (common/shortcuts).
target_link_libraries(vela-lock PRIVATE vela-alloc Qt6::Gui Qt6::Svg Qt6::DBus PkgConfig::LOCK_DEPS ${PAM_LIBRARY}
    vela-color vela-languages vela-dates vela-shortcuts vela-themefile)

# Fast, display-independent pixel tests for the actual login blur implementation.
# These run in regular non-GPU CTest jobs and do not require a Wayland session.
if(VELA_BUILD_TOOLS)
    add_executable(vela-lock-blur-tests tests/test_wallpaper_blur.cpp)
    target_link_libraries(vela-lock-blur-tests PRIVATE Qt6::Gui)
    target_compile_options(vela-lock-blur-tests PRIVATE -Wall -Wextra)
    vela_add_qt_test(NAME lock-wallpaper-blur COMMAND vela-lock-blur-tests TIMEOUT 30 LABELS unit)

    # The lock's theme, accent and colors (look.h), on private settings.
    add_executable(vela-lock-look-tests tests/test_lock_look.cpp)
    target_include_directories(vela-lock-look-tests PRIVATE ${PROJECT_SOURCE_DIR}/common/src)
    target_link_libraries(vela-lock-look-tests PRIVATE Qt6::Gui vela-color vela-languages vela-themefile)
    target_compile_options(vela-lock-look-tests PRIVATE -Wall -Wextra)
    vela_add_qt_test(NAME lock-look COMMAND vela-lock-look-tests TIMEOUT 30 LABELS unit)

    # The lock's drawing (drawing.h), painted offscreen and read back.
    add_executable(vela-lock-drawing-tests tests/test_lock_drawing.cpp)
    target_include_directories(vela-lock-drawing-tests PRIVATE ${PROJECT_SOURCE_DIR}/common/src)
    target_link_libraries(vela-lock-drawing-tests PRIVATE Qt6::Gui Qt6::Svg vela-color vela-languages vela-themefile)
    target_compile_options(vela-lock-drawing-tests PRIVATE -Wall -Wextra)
    vela_add_qt_test(NAME lock-drawing COMMAND vela-lock-drawing-tests ISOLATE_XDG TIMEOUT 30 LABELS unit)

    add_executable(vela-lock-keyboard-tests tests/test_lock_keyboard.cpp)
    target_include_directories(vela-lock-keyboard-tests PRIVATE ${PROJECT_SOURCE_DIR}/common/src)
    target_link_libraries(vela-lock-keyboard-tests PRIVATE Qt6::Gui Qt6::Svg PkgConfig::LOCK_DEPS vela-color vela-languages vela-themefile)
    target_compile_options(vela-lock-keyboard-tests PRIVATE -Wall -Wextra)
    vela_add_qt_test(NAME lock-keyboard COMMAND vela-lock-keyboard-tests ISOLATE_XDG TIMEOUT 30 LABELS unit)

    find_package(Qt6 6.5 REQUIRED COMPONENTS Test)
    add_executable(vela-lock-services-tests tests/test_lock_services.cpp status.h)
    set_target_properties(vela-lock-services-tests PROPERTIES AUTOMOC ON)
    target_include_directories(vela-lock-services-tests PRIVATE ${PROJECT_SOURCE_DIR}/common/src)
    qt_add_resources(vela-lock-services-tests "test_lock_images"
        PREFIX "/vela" BASE ${PROJECT_SOURCE_DIR} FILES ${PROJECT_SOURCE_DIR}/images/vela_splash_169.svg)
    target_link_libraries(vela-lock-services-tests PRIVATE Qt6::Gui Qt6::Svg Qt6::DBus Qt6::Test)
    target_compile_options(vela-lock-services-tests PRIVATE -Wall -Wextra)
    vela_add_qt_test(NAME lock-services COMMAND vela-lock-services-tests ISOLATE_XDG REQUIRE_PRIVATE_DBUS TIMEOUT 30 LABELS unit)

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
install(FILES vela-lock.pam DESTINATION ${VELA_INSTALL_SYSCONFDIR}/pam.d RENAME vela-lock)

vela_add_translations(vela-lock i18n
    SOURCE_TARGETS vela-lock)
