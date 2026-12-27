# SPDX-FileCopyrightText: 2026 Vela contributors
# SPDX-License-Identifier: GPL-3.0-or-later

find_package(Qt6 6.7 REQUIRED COMPONENTS DBus Gui Qml Quick QuickControls2 Svg WaylandClient)
find_package(PkgConfig REQUIRED)
pkg_check_modules(SECRET REQUIRED IMPORTED_TARGET libsecret-1>=0.21)
qt_standard_project_setup(REQUIRES 6.7)

add_library(vela-secrets-store STATIC
    src/store.cpp src/store.h src/archive.cpp src/archive.h
    src/importmetadata.cpp src/importmetadata.h)
target_link_libraries(vela-secrets-store PUBLIC Qt6::Core PRIVATE PkgConfig::SECRET)
target_include_directories(vela-secrets-store PUBLIC src)
target_compile_definitions(vela-secrets-store PRIVATE VELA_OO7_DAEMON="${VELA_OO7_DAEMON}")
target_compile_options(vela-secrets-store PRIVATE -Wall -Wextra)

qt_add_executable(vela-secrets src/main.cpp src/vault.cpp src/vault.h)
set(secrets_qml qml/Main.qml qml/CredentialDialog.qml qml/CredentialSummary.qml)
foreach(file IN LISTS secrets_qml)
    get_filename_component(name ${file} NAME)
    set_source_files_properties(${file} PROPERTIES QT_RESOURCE_ALIAS ${name})
endforeach()
qt_add_qml_module(vela-secrets
    URI Vela.Secrets
    VERSION 1.0
    IMPORT_PATH ${PROJECT_BINARY_DIR}/common
    QML_FILES ${secrets_qml})
target_link_libraries(vela-secrets PRIVATE vela-alloc vela-controls vela-controlsplugin
    Qt6::DBus Qt6::QuickControls2 vela-secrets-store)
target_compile_options(vela-secrets PRIVATE -Wall -Wextra)
vela_add_translations(vela-secrets i18n SOURCE_TARGETS vela-secrets
    PLURALS_TS_FILE i18n/vela-secrets_en.ts)
install(TARGETS vela-secrets RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES vela-secrets.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES vela-secrets.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)

if(VELA_BUILD_TOOLS)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    qt_add_executable(vela-secrets-metadata-test tests/importmetadata_test.cpp)
    target_link_libraries(vela-secrets-metadata-test PRIVATE vela-secrets-store Qt6::Test)
    vela_add_qt_test(NAME secrets-metadata COMMAND vela-secrets-metadata-test ISOLATE_XDG)
    qt_add_executable(vela-secrets-archive-test tests/archive_test.cpp)
    target_link_libraries(vela-secrets-archive-test PRIVATE vela-secrets-store Qt6::Test)
    vela_add_qt_test(NAME secrets-archive COMMAND vela-secrets-archive-test ISOLATE_XDG)
    qt_add_executable(vela-secrets-vault-test tests/vault_test.cpp src/vault.cpp src/vault.h)
    target_include_directories(vela-secrets-vault-test PRIVATE src)
    target_link_libraries(vela-secrets-vault-test PRIVATE Qt6::DBus Qt6::Test)
    vela_add_qt_test(NAME secrets-vault COMMAND vela-secrets-vault-test
        ISOLATE_XDG REQUIRE_PRIVATE_DBUS ENVIRONMENT VELA_SECRET_BACKEND=oo7 TIMEOUT 30)
    vela_add_qt_test(NAME secrets-controls
        COMMAND vela-controls-test -input ${CMAKE_CURRENT_SOURCE_DIR}/tests/qml
        ISOLATE_XDG ENVIRONMENT QT_NO_XDG_DESKTOP_PORTAL=1)
endif()
