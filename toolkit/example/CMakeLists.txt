# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# The launcher and the Qt Quick tests share the same static module.
qt_add_library(vela-journal STATIC)
qt_add_qml_module(vela-journal
    URI Vela.Journal
    VERSION 1.0
    OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/Vela/Journal
    IMPORT_PATH ${PROJECT_BINARY_DIR}/common
    QML_FILES
        qml/NotebookWindow.qml
        qml/JournalList.qml
        qml/EntryPage.qml
    RESOURCES qml/postcard.svg
    SOURCES src/notebook.cpp src/notebook.h)
target_include_directories(vela-journal PUBLIC src)
target_compile_options(vela-journal PRIVATE -Wall -Wextra)
target_link_libraries(vela-journal PUBLIC Vela::Controls)
vela_configure_qml(vela-journal)

qt_add_executable(vela-notebook src/main.cpp)
target_link_libraries(vela-notebook PRIVATE vela-journal vela-journalplugin)
target_compile_options(vela-notebook PRIVATE -Wall -Wextra)
vela_add_qt_import_test(vela-notebook-qt-imports vela-notebook)

qt_add_executable(vela-notebook-test tests/runner.cpp ../../common/tests/look.h ../../common/tests/accessibleprobe.h)
target_compile_definitions(vela-notebook-test PRIVATE QUICK_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests")
target_include_directories(vela-notebook-test PRIVATE ../../common/tests)
target_compile_options(vela-notebook-test PRIVATE -Wall -Wextra)
target_link_libraries(vela-notebook-test PRIVATE vela-journal vela-journalplugin Qt6::QuickTest)
vela_add_translations(vela-notebook i18n vela-notebook-test
    SOURCE_TARGETS vela-journal vela-notebook vela-controls
    PLURALS_TS_FILE i18n/vela-notebook_en.ts)

vela_add_qt_test(NAME toolkit-notebook COMMAND vela-notebook-test PRIVATE_DBUS ISOLATE_XDG)
vela_add_qt_test(NAME toolkit-notebook-expressive COMMAND vela-notebook-test PRIVATE_DBUS ISOLATE_XDG
    ENVIRONMENT "VELA_TEST_THEME=expressive" "VELA_TEST_ANIMATION_EFFECTS=no")
vela_add_qt_test(NAME toolkit-notebook-italian COMMAND vela-notebook-test PRIVATE_DBUS ISOLATE_XDG
    ENVIRONMENT "VELA_TEST_LANGUAGE=it")
