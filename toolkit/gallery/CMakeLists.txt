# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# Compile the production Settings rows only into the development gallery.
# Vela.Controls and the standalone library never import Settings.
set(settings_fixture
    ../../settings/qml/Card.qml
    ../../settings/qml/SwitchRow.qml
    ../../settings/tests/gallery/ServiceExample.qml)
foreach(path IN LISTS settings_fixture)
    get_filename_component(name "${path}" NAME)
    set_source_files_properties("${path}" PROPERTIES QT_RESOURCE_ALIAS "qml/${name}")
endforeach()

qt_add_library(vela-samples STATIC)
qt_add_qml_module(vela-samples
    URI Vela.Gallery
    VERSION 1.0
    OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/Vela/Gallery
    IMPORT_PATH ${PROJECT_BINARY_DIR}/common
    QML_FILES
        qml/GalleryWindow.qml
        qml/Example.qml
        qml/TextExample.qml
        qml/ControlExample.qml
        qml/NavigationExample.qml
        qml/SheetExample.qml
        qml/MenuExample.qml
        qml/DialogExample.qml
        qml/FeedbackExample.qml
        ${settings_fixture}
    SOURCES
        src/fixtures.cpp src/fixtures.h
        ../../settings/tests/gallery/fakeservice.h
        ../../common/tests/sheet.h)
target_include_directories(vela-samples PUBLIC src ../../common/tests ../../settings/tests/gallery)
target_compile_options(vela-samples PRIVATE -Wall -Wextra)
target_link_libraries(vela-samples PUBLIC Vela::Controls)
vela_configure_qml(vela-samples)

qt_add_executable(vela-gallery src/main.cpp)
target_link_libraries(vela-gallery PRIVATE vela-samples vela-samplesplugin)
target_compile_options(vela-gallery PRIVATE -Wall -Wextra)
vela_add_qt_import_test(vela-gallery-qt-imports vela-gallery)

qt_add_executable(vela-gallery-test tests/runner.cpp ../../common/tests/accessibleprobe.h)
target_compile_definitions(vela-gallery-test PRIVATE QUICK_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests")
target_link_libraries(vela-gallery-test PRIVATE vela-samples vela-samplesplugin Qt6::QuickTest)
target_compile_options(vela-gallery-test PRIVATE -Wall -Wextra)
vela_add_translations(vela-gallery i18n vela-gallery-test
    SOURCE_TARGETS vela-samples vela-gallery vela-controls)

vela_add_qt_test(NAME toolkit-gallery COMMAND vela-gallery-test PRIVATE_DBUS ISOLATE_XDG
    ENVIRONMENT "VELA_TEST_LANGUAGE=en")
vela_add_qt_test(NAME toolkit-gallery-expressive COMMAND vela-gallery-test PRIVATE_DBUS ISOLATE_XDG
    ENVIRONMENT "VELA_TEST_THEME=expressive" "VELA_TEST_LANGUAGE=it")
vela_add_qt_test(NAME toolkit-gallery-shell COMMAND vela-gallery-test PRIVATE_DBUS ISOLATE_XDG
    ENVIRONMENT "VELA_TEST_SHELL=yes" "VELA_TEST_ANIMATION_EFFECTS=no" "VELA_TEST_LANGUAGE=en")

find_package(Python3 REQUIRED COMPONENTS Interpreter)
vela_add_qt_test(NAME toolkit-gallery-roles
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/roles.py" $<TARGET_FILE:vela-gallery> --check
    PRIVATE_DBUS ISOLATE_XDG)
