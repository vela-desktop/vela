# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# The session: SDDM entry, startup, ties to systemd and the portals.

set(VELA_SESSION_PROVIDER compat)
configure_file(vela-session.in vela-session @ONLY)
configure_file(vela.desktop.in vela.desktop @ONLY)
if(VELA_BUILD_SECRETS)
    set(VELA_SESSION_PROVIDER oo7)
    configure_file(vela-session.in vela-session-secrets @ONLY)
    # SDDM can preselect the first file by name on a fresh account.
    # Sort after vela.desktop, including when both are the only sessions.
    configure_file(vela-secrets.desktop.in vela_secrets.desktop @ONLY)
    configure_file(vela-secrets.service.in vela-secrets.service @ONLY)
    configure_file(credential-compat/start-secrets.in ${CMAKE_BINARY_DIR}/compositor/credential-compat/start-secrets @ONLY)
    install(PROGRAMS ${CMAKE_CURRENT_BINARY_DIR}/vela-session-secrets DESTINATION ${CMAKE_INSTALL_BINDIR})
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/vela_secrets.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/wayland-sessions)
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/vela-secrets.service DESTINATION ${CMAKE_INSTALL_PREFIX}/lib/systemd/user)
    install(FILES ${CMAKE_BINARY_DIR}/compositor/credential-compat/start-secrets
        DESTINATION ${CMAKE_INSTALL_LIBEXECDIR}/credential-compat)
endif()
configure_file(xdpw-vela.conf.in xdpw-vela.conf @ONLY)
# Also next to the compositor in the build directory, where it looks first.
configure_file(vela-session-env ${CMAKE_BINARY_DIR}/compositor/vela-session-env COPYONLY)

install(PROGRAMS ${CMAKE_CURRENT_BINARY_DIR}/vela-session DESTINATION ${CMAKE_INSTALL_BINDIR})
install(PROGRAMS vela-session-env DESTINATION ${CMAKE_INSTALL_LIBEXECDIR})
install(PROGRAMS vela-cpu-check DESTINATION ${CMAKE_INSTALL_LIBEXECDIR})
# A removable compatibility shim until Vela Secrets replaces external stores.
install(FILES credential-compat/select-backend credential-compat/ensure-backend
    DESTINATION ${CMAKE_INSTALL_LIBEXECDIR}/credential-compat)
# The build-tree compositor uses the same session hook as the installed one.
file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/compositor/credential-compat)
configure_file(credential-compat/ensure-backend
    ${CMAKE_BINARY_DIR}/compositor/credential-compat/ensure-backend COPYONLY)
install(FILES vela-gnome-keyring-compat.service vela-kwallet-compat.service
    DESTINATION ${CMAKE_INSTALL_PREFIX}/lib/systemd/user)
# vela-login-watch: after the shim masks the other password manager, waits
# for another desktop's login without polling (credential-compat/README.md).
add_library(vela-login-watch-core STATIC login-watch/login_watch.c)
target_include_directories(vela-login-watch-core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/login-watch)
target_compile_options(vela-login-watch-core PRIVATE -Wall -Wextra)
set_target_properties(vela-login-watch-core PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
find_package(PkgConfig)
if(PkgConfig_FOUND)
    pkg_check_modules(SYSTEMD IMPORTED_TARGET libsystemd)
endif()
if(SYSTEMD_FOUND)
    add_executable(vela-login-watch login-watch/main.c)
    target_compile_definitions(vela-login-watch PRIVATE _GNU_SOURCE)
    target_compile_options(vela-login-watch PRIVATE -Wall -Wextra)
    set_target_properties(vela-login-watch PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF
        # Next to the build-tree session hook, which looks for it there.
        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/compositor)
    target_link_libraries(vela-login-watch PRIVATE vela-login-watch-core PkgConfig::SYSTEMD)
    install(TARGETS vela-login-watch RUNTIME DESTINATION ${CMAKE_INSTALL_LIBEXECDIR})
else()
    message(STATUS "libsystemd not found: a saved password manager choice keeps the other one masked until logout")
endif()
if(VELA_BUILD_TOOLS)
    add_test(NAME session.credential-compat
        COMMAND /bin/sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/credential-compat.sh
            ${CMAKE_CURRENT_SOURCE_DIR}/credential-compat/select-backend
            ${CMAKE_CURRENT_SOURCE_DIR}/credential-compat/ensure-backend
            ${CMAKE_CURRENT_SOURCE_DIR}/vela-session-env
            ${CMAKE_CURRENT_SOURCE_DIR}/vela-kwallet-compat.service)
    set_tests_properties(session.credential-compat PROPERTIES TIMEOUT 30)
    add_test(NAME session.secrets
        COMMAND /bin/sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/secrets.sh ${CMAKE_CURRENT_SOURCE_DIR})
    set_tests_properties(session.secrets PROPERTIES TIMEOUT 30)
    add_test(NAME session.session-env
        COMMAND /bin/sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/session-env.sh
            ${CMAKE_CURRENT_SOURCE_DIR}/vela-session-env)
    set_tests_properties(session.session-env PROPERTIES TIMEOUT 30)
    add_executable(vela-login-watch-tests login-watch/tests/login_watch_test.c)
    target_compile_options(vela-login-watch-tests PRIVATE -Wall -Wextra)
    set_target_properties(vela-login-watch-tests PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    target_link_libraries(vela-login-watch-tests PRIVATE vela-login-watch-core)
    add_test(NAME session.login-watch COMMAND vela-login-watch-tests)
    set_tests_properties(session.login-watch PROPERTIES TIMEOUT 30)
    add_executable(vela-credential-pending-fixture tests/credential-pending.c)
    set_target_properties(vela-credential-pending-fixture PROPERTIES OUTPUT_NAME ksecretd)
    add_test(NAME session.credential-pending
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/credential-pending.py
            ${CMAKE_CURRENT_SOURCE_DIR}/credential-compat/ensure-backend
            $<TARGET_FILE:vela-credential-pending-fixture>)
    set_tests_properties(session.credential-pending PROPERTIES TIMEOUT 30)
endif()
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/vela.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/wayland-sessions)
install(FILES vela-portals.conf DESTINATION ${CMAKE_INSTALL_DATADIR}/xdg-desktop-portal)
install(FILES vela-session.target DESTINATION ${CMAKE_INSTALL_PREFIX}/lib/systemd/user)
# xdg-desktop-portal-wlr configuration when the desktop is Vela.
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/xdpw-vela.conf
    DESTINATION ${VELA_INSTALL_SYSCONFDIR}/xdg/xdg-desktop-portal-wlr RENAME Vela)
