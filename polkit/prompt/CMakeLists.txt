# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# vela-polkit-prompt: the User Account Control dialog (Qt Quick,
# LayerShellQt, Vela.Controls). Built into the agent's directory.

# Also the modules Vela.Controls uses: they are needed here to link them.
find_package(Qt6 6.5 REQUIRED COMPONENTS DBus Gui Qml Quick QuickControls2 Svg WaylandClient)
find_package(LayerShellQt REQUIRED)

qt_standard_project_setup(REQUIRES 6.5)

# Caps Lock's real state (capslock.h): a wl_keyboard of our own.
find_package(PkgConfig REQUIRED)
pkg_check_modules(PROMPT_WAYLAND REQUIRED IMPORTED_TARGET wayland-client xkbcommon)

qt_add_executable(vela-polkit-prompt main.cpp request.cpp request.h capslock.cpp capslock.h ../protocol.hpp)
set_target_properties(vela-polkit-prompt PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/..)

set(PROMPT_QML_FILES qml/Dialog.qml qml/Veil.qml)
foreach(file IN LISTS PROMPT_QML_FILES)
    get_filename_component(name ${file} NAME)
    set_source_files_properties(${file} PROPERTIES QT_RESOURCE_ALIAS ${name})
endforeach()
qt_add_qml_module(vela-polkit-prompt
    URI Vela.Polkit
    VERSION 1.0
    IMPORT_PATH ${PROJECT_BINARY_DIR}/common # Vela.Controls, for qmllint
    QML_FILES ${PROMPT_QML_FILES})

target_compile_options(vela-polkit-prompt PRIVATE -Wall -Wextra)
target_link_libraries(vela-polkit-prompt PRIVATE vela-alloc
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    vela-controls
    vela-controlsplugin
    LayerShellQt::Interface
    PkgConfig::PROMPT_WAYLAND)

install(TARGETS vela-polkit-prompt RUNTIME DESTINATION ${CMAKE_INSTALL_LIBEXECDIR})
configure_file(vela-polkit-prompt.desktop.in vela-polkit-prompt.desktop @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/vela-polkit-prompt.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)

vela_add_translations(vela-polkit-prompt ../i18n
    SOURCE_TARGETS vela-polkit-prompt vela-controls)

if(VELA_BUILD_TOOLS)
    find_package(Qt6 6.7 REQUIRED COMPONENTS QuickTest)
    qt_add_executable(vela-polkit-prompt-test ../tests/prompt/runner.cpp
        ${PROJECT_SOURCE_DIR}/common/tests/accessibleprobe.h)
    target_compile_definitions(vela-polkit-prompt-test PRIVATE
        QUICK_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../tests/prompt")
    target_include_directories(vela-polkit-prompt-test PRIVATE ${PROJECT_SOURCE_DIR}/common/tests)
    target_link_libraries(vela-polkit-prompt-test PRIVATE Vela::Controls Qt6::QuickTest)
    target_compile_options(vela-polkit-prompt-test PRIVATE -Wall -Wextra)
    vela_add_qt_test(NAME prompt-fields COMMAND vela-polkit-prompt-test PRIVATE_DBUS ISOLATE_XDG)
    vela_add_qt_test(NAME prompt-fields-expressive COMMAND vela-polkit-prompt-test PRIVATE_DBUS ISOLATE_XDG
        ENVIRONMENT "VELA_TEST_THEME=expressive" "VELA_TEST_ANIMATION_EFFECTS=no")
endif()
