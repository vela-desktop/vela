# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

add_library(vela-portal-probe STATIC portalprobe.cpp portalprobe.h)
set_target_properties(vela-portal-probe PROPERTIES AUTOMOC OFF AUTOUIC OFF)
target_compile_options(vela-portal-probe PRIVATE -Wall -Wextra)
target_link_libraries(vela-portal-probe PUBLIC Qt6::DBus)

qt_add_executable(xdg-desktop-portal-vela inhibit.cpp)
target_compile_options(xdg-desktop-portal-vela PRIVATE -Wall -Wextra)
target_include_directories(xdg-desktop-portal-vela PRIVATE ../src)
target_link_libraries(xdg-desktop-portal-vela PRIVATE Qt6::DBus vela-compositor-connection)

set(service org.freedesktop.impl.portal.desktop.vela.service)
configure_file(vela.service.in ${service} @ONLY)
install(TARGETS xdg-desktop-portal-vela RUNTIME DESTINATION ${CMAKE_INSTALL_LIBEXECDIR})
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/${service} DESTINATION ${CMAKE_INSTALL_DATADIR}/dbus-1/services)
install(FILES vela.portal DESTINATION ${CMAKE_INSTALL_DATADIR}/xdg-desktop-portal/portals)

if(VELA_BUILD_TOOLS AND Python3_FOUND)
    qt_add_executable(vela-portal-probe-fixture probe_fixture.cpp)
    target_link_libraries(vela-portal-probe-fixture PRIVATE vela-portal-probe)
    add_test(NAME shell-inhibit-portal COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/test_portal.py $<TARGET_FILE:xdg-desktop-portal-vela>)
    set_tests_properties(shell-inhibit-portal PROPERTIES ENVIRONMENT "VELA_BUILD=${CMAKE_BINARY_DIR}"
        TIMEOUT 60 SKIP_RETURN_CODE 77)
    if(VELA_BUILD_GPU_TEST_TOOLS)
        # Distribution frontend + bubblewrap require a real GPU, a portal
        # installation and user namespaces (unavailable on some CI hosts).
        add_test(NAME portal-public COMMAND ${Python3_EXECUTABLE}
            ${PROJECT_SOURCE_DIR}/tests/functional/portal_integration.py)
        set_tests_properties(portal-public PROPERTIES ENVIRONMENT "VELA_BUILD=${CMAKE_BINARY_DIR}"
            LABELS gpu RUN_SERIAL TRUE TIMEOUT 60 SKIP_RETURN_CODE 77)
    endif()
endif()
