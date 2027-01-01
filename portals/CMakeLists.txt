# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

find_package(Qt6 6.5 REQUIRED COMPONENTS Core DBus Gui)
qt_standard_project_setup(REQUIRES 6.5)

add_library(vela-chooser-wire STATIC src/wire.cpp src/wire.h)
target_link_libraries(vela-chooser-wire PUBLIC Qt6::Core)
target_include_directories(vela-chooser-wire PUBLIC src)
target_compile_options(vela-chooser-wire PRIVATE -Wall -Wextra)

add_library(vela-portals STATIC
    src/settings.cpp src/settings.h
    src/options.cpp src/options.h
    src/filechooser.cpp src/filechooser.h
    src/service.cpp src/service.h)
target_link_libraries(vela-portals PUBLIC vela-look vela-chooser-wire Qt6::DBus PRIVATE vela-alloc)
target_include_directories(vela-portals PUBLIC src)
target_compile_options(vela-portals PRIVATE -Wall -Wextra)

add_executable(xdg-desktop-portal-vela-apps src/main.cpp)
target_compile_definitions(xdg-desktop-portal-vela-apps PRIVATE VELA_FILES_BINARY="${CMAKE_INSTALL_FULL_BINDIR}/vela-files")
target_compile_options(xdg-desktop-portal-vela-apps PRIVATE -Wall -Wextra)
target_link_libraries(xdg-desktop-portal-vela-apps PRIVATE vela-portals)
install(TARGETS xdg-desktop-portal-vela-apps RUNTIME DESTINATION ${CMAKE_INSTALL_LIBEXECDIR})

set(portal_service org.freedesktop.impl.portal.desktop.vela.apps.service)
configure_file(data/${portal_service}.in ${portal_service} @ONLY)
configure_file(data/xdg-desktop-portal-vela-apps.service.in xdg-desktop-portal-vela-apps.service @ONLY)
install(FILES data/vela-apps.portal DESTINATION ${CMAKE_INSTALL_DATADIR}/xdg-desktop-portal/portals)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/${portal_service}
    DESTINATION ${CMAKE_INSTALL_DATADIR}/dbus-1/services)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/xdg-desktop-portal-vela-apps.service
    DESTINATION ${CMAKE_INSTALL_PREFIX}/lib/systemd/user)

if(VELA_BUILD_TOOLS)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Test)
    qt_add_executable(vela-portal-test tests/chooser_test.cpp)
    target_link_libraries(vela-portal-test PRIVATE vela-portals Qt6::Test)
    vela_add_qt_test(NAME portal-chooser COMMAND vela-portal-test REQUIRE_PRIVATE_DBUS ISOLATE_XDG TIMEOUT 90)

    qt_add_executable(vela-portal-settings-test tests/settings_test.cpp)
    target_link_libraries(vela-portal-settings-test PRIVATE vela-portals Qt6::Test)
    target_compile_definitions(vela-portal-settings-test PRIVATE VELA_PORTAL_BINARY="$<TARGET_FILE:xdg-desktop-portal-vela-apps>")
    add_dependencies(vela-portal-settings-test xdg-desktop-portal-vela-apps)
    vela_add_qt_test(NAME portal-settings COMMAND vela-portal-settings-test REQUIRE_PRIVATE_DBUS ISOLATE_XDG)
endif()
