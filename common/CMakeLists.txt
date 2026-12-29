# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# Vela.Controls (docs/polkit-agent.md §8): theme, controls and blur shared by
# Vela's Qt Quick interfaces (the shell, Settings, Files, the polkit dialog).
#
# From C++: link Vela::Controls,
# Q_IMPORT_QML_PLUGIN(Vela_ControlsPlugin) and, before loading QML,
# vela::controls::install(engine, mode).
find_package(Qt6 6.5 REQUIRED COMPONENTS DBus Gui Qml Quick QuickControls2 Svg WaylandClient)

# Process-local environment defaults and external launches need only Qt Core.
add_library(vela-process STATIC src/processenvironment.cpp)
target_include_directories(vela-process PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(vela-process PRIVATE -Wall -Wextra)
target_link_libraries(vela-process PUBLIC Qt6::Core PRIVATE vela-kdeconfig) # the chosen cursor

# KDE's configuration files (kdeglobals, kcminputrc) read and written as
# KConfig does, without KDE (docs/system-appearance.md).
add_library(vela-kdeconfig STATIC src/kdeconfig.cpp src/kdeconfig.h)
target_include_directories(vela-kdeconfig PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(vela-kdeconfig PRIVATE -Wall -Wextra)
target_link_libraries(vela-kdeconfig PUBLIC Qt6::Core PRIVATE Qt6::DBus)
set_target_properties(vela-kdeconfig PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(NOT VELA_TOOLKIT_ONLY)
    # Files and the desktop share item creation, Recycle Bin selection and removal.
    add_library(vela-removal STATIC src/permanentremoval.cpp src/permanentremoval.h src/newitem.cpp src/newitem.h)
    set_target_properties(vela-removal PROPERTIES AUTOMOC ON)
    target_include_directories(vela-removal PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_options(vela-removal PRIVATE -Wall -Wextra)
    target_link_libraries(vela-removal PUBLIC Qt6::Core)
endif()

# Explicit Qt Quick text policy, independent from the Vela.Controls module.
add_library(vela-rendering STATIC src/renderingpolicy.cpp)
target_include_directories(vela-rendering PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(vela-rendering PRIVATE -Wall -Wextra)
target_link_libraries(vela-rendering PUBLIC Qt6::Quick PRIVATE vela-process)
# Some Qt packages export all graphics libraries on Qt6::Quick. Retain
# only the ones the client uses, even without distribution linker flags.
if(VELA_TOOLKIT_ONLY)
    target_link_options(vela-rendering INTERFACE "LINKER:--as-needed")
endif()

# vela-color: Material's HCT color space, tonal palettes, the Tonal Spot
# scheme and a wallpaper's source color, ported from Material Color
# Utilities (Apache-2.0, color/LICENSE). Plain C++, no Qt: the shell, the
# apps' Style and the lock screen compute the same palette.
add_library(vela-color STATIC
    color/hct.cpp
    color/hct.h
    color/palette.cpp
    color/palette.h
    color/scheme.cpp
    color/scheme.h
    color/quantize.cpp
    color/quantize.h)
target_include_directories(vela-color PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/color)
target_compile_options(vela-color PRIVATE -Wall -Wextra)
set_target_properties(vela-color PROPERTIES POSITION_INDEPENDENT_CODE ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(CONTROLS_WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
pkg_get_variable(CONTROLS_WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
find_program(WAYLAND_SCANNER NAMES wayland-scanner REQUIRED)

qt_standard_project_setup(REQUIRES 6.5)

# How every program writes dates (dates.h), Qt Core only: the lock screen
# has no QML.
add_library(vela-dates STATIC src/dates.cpp src/dates.h)
target_include_directories(vela-dates PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(vela-dates PRIVATE -Wall -Wextra)
target_link_libraries(vela-dates PUBLIC Qt6::Core)
# Vela.Controls registers its class for QML: without this qmllint can't see it.
qt_extract_metatypes(vela-dates)

# The tokens a theme file may set (common/src/themefile.h), with their type:
# every `readonly property <color|int|real|bool|string> <name>: ... themed("<token>"`
# of Theme.qml (the shared colors, radii and variants), plus the shell surface
# style tokens declared in controls/surface-tokens.txt (verified against
# shell/qml/Styles.qml by shell-themefile). Written at configure time and again
# whenever either file changes.
set(THEME_QML ${CMAKE_CURRENT_SOURCE_DIR}/controls/Theme.qml)
set(SURFACE_TOKENS ${CMAKE_CURRENT_SOURCE_DIR}/controls/surface-tokens.txt)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${THEME_QML} ${SURFACE_TOKENS})
set(theme_tokens "")
set(theme_token_names "")
function(vela_theme_token name kind)
    if(NOT name IN_LIST theme_token_names)
        set(theme_token_names ${theme_token_names} ${name} PARENT_SCOPE)
        set(theme_tokens "${theme_tokens}    { \"${name}\", TokenKind::${kind} },\n" PARENT_SCOPE)
    endif()
endfunction()
# The window background is now resolved for QML and decorations by
# windowmaterial.h. It keeps its original type and precedence.
vela_theme_token(background Color)
file(STRINGS ${THEME_QML} themed_lines REGEX "themed\\(\"")
foreach(line IN LISTS themed_lines)
    if(NOT line MATCHES "readonly property (color|int|real|bool|string) [A-Za-z0-9_]+: .*themed\\(\"([A-Za-z0-9_-]+)\"")
        message(FATAL_ERROR "Theme.qml: themed() outside a `readonly property color|int|real|bool|string` line:\n${line}")
    endif()
    if(CMAKE_MATCH_1 STREQUAL "color")
        vela_theme_token(${CMAKE_MATCH_2} Color)
    elseif(CMAKE_MATCH_1 STREQUAL "string")
        vela_theme_token(${CMAKE_MATCH_2} Variant)
    else()
        vela_theme_token(${CMAKE_MATCH_2} Number)
    endif()
endforeach()
file(STRINGS ${SURFACE_TOKENS} surface_token_lines)
foreach(line IN LISTS surface_token_lines)
    string(STRIP "${line}" trimmed)
    if(trimmed STREQUAL "" OR trimmed MATCHES "^#")
        continue()
    endif()
    if(NOT trimmed MATCHES "^([a-z0-9-]+)[ \t]+(Color|Number|Variant)$")
        message(FATAL_ERROR "surface-tokens.txt: unrecognized token line:\n${line}")
    endif()
    vela_theme_token(${CMAKE_MATCH_1} ${CMAKE_MATCH_2})
endforeach()
if(theme_tokens STREQUAL "")
    message(FATAL_ERROR "Theme.qml: no themed() token found")
endif()
set(THEME_TOKENS_DIR ${CMAKE_CURRENT_BINARY_DIR}/themetokens)
file(CONFIGURE OUTPUT ${THEME_TOKENS_DIR}/themetokens.h CONTENT
"// Generated by common/CMakeLists.txt from common/controls/Theme.qml and
// common/controls/surface-tokens.txt: do not edit.
#pragma once

namespace vela::themes {

// Color: #RRGGBB or #AARRGGBB; Number; Variant: one of Vela's own layouts
// (themefile.h).
enum class TokenKind { Color, Number, Variant };

struct Token {
    const char* name;
    TokenKind kind;
};

inline constexpr Token tokens[] = {
@theme_tokens@};

} // namespace vela::themes
" @ONLY)
add_library(vela-theme-tokens INTERFACE)
target_include_directories(vela-theme-tokens INTERFACE ${THEME_TOKENS_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/src)

# The blur (ext-background-effect-v1), as in the shell.
set(CONTROLS_GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/protocols)
file(MAKE_DIRECTORY ${CONTROLS_GENERATED_DIR})
set(xml ${CONTROLS_WAYLAND_PROTOCOLS_DIR}/staging/ext-background-effect/ext-background-effect-v1.xml)
add_custom_command(
    OUTPUT ${CONTROLS_GENERATED_DIR}/ext-background-effect-v1-client-protocol.h
           ${CONTROLS_GENERATED_DIR}/ext-background-effect-v1-protocol.c
    COMMAND ${WAYLAND_SCANNER} client-header ${xml} ${CONTROLS_GENERATED_DIR}/ext-background-effect-v1-client-protocol.h
    COMMAND ${WAYLAND_SCANNER} private-code ${xml} ${CONTROLS_GENERATED_DIR}/ext-background-effect-v1-protocol.c
    DEPENDS ${xml}
    COMMENT "Generating the ext-background-effect-v1 client")

set(discovery_xml ${CMAKE_CURRENT_SOURCE_DIR}/../protocols/vela-surface-discovery-v1.xml)
set(discovery_protocol ${CONTROLS_GENERATED_DIR}/vela-surface-discovery-v1)
add_custom_command(
    OUTPUT ${discovery_protocol}-client-protocol.h ${discovery_protocol}-protocol.c
    COMMAND ${WAYLAND_SCANNER} client-header ${discovery_xml} ${discovery_protocol}-client-protocol.h
    COMMAND ${WAYLAND_SCANNER} private-code ${discovery_xml} ${discovery_protocol}-protocol.c
    DEPENDS ${discovery_xml})
add_library(vela-surface-discovery STATIC src/surfacewatch.cpp src/surfacewatch.h
    ${discovery_protocol}-client-protocol.h ${discovery_protocol}-protocol.c)
target_compile_options(vela-surface-discovery PRIVATE -Wall -Wextra)
target_include_directories(vela-surface-discovery PUBLIC src PRIVATE ${CONTROLS_GENERATED_DIR})
target_link_libraries(vela-surface-discovery PUBLIC Qt6::Gui PRIVATE PkgConfig::CONTROLS_WAYLAND_CLIENT)

add_library(vela-look STATIC src/looksettings.cpp src/looksettings.h)
target_compile_options(vela-look PRIVATE -Wall -Wextra)
target_include_directories(vela-look PRIVATE "${PROJECT_BINARY_DIR}/i18n")
target_link_libraries(vela-look PUBLIC vela-theme-tokens Qt6::Gui)

# Only Settings and the shell follow the touch capability across reconnects.
add_library(vela-touchscreen STATIC src/touchscreenwatch.cpp src/touchscreenwatch.h)
target_compile_options(vela-touchscreen PRIVATE -Wall -Wextra)
target_include_directories(vela-touchscreen PUBLIC src)
target_link_libraries(vela-touchscreen PUBLIC Qt6::Gui PRIVATE Qt6::WaylandClient PkgConfig::CONTROLS_WAYLAND_CLIENT)

qt_add_library(vela-controls STATIC)

set(CONTROLS_QML_FILES
    controls/Theme.qml
    controls/AppWindow.qml
    controls/PageLayout.qml
    controls/PageMessage.qml
    controls/RoleText.qml
    controls/OverlayScope.qml
    controls/TonalSurface.qml
    controls/Fill.qml
    controls/Eased.qml
    controls/Spatial.qml
    controls/ColorFade.qml
    controls/Icon.qml
    controls/Chevron.qml
    controls/FocusRing.qml
    controls/Button.qml
    controls/AnswerButton.qml
    controls/Command.qml
    controls/CommandLayout.qml
    controls/CommandStrip.qml
    controls/ToolButton.qml
    controls/Switch.qml
    controls/PreferenceSwitch.qml
    controls/Slider.qml
    controls/TextBox.qml
    controls/ReplyField.qml
    controls/ListItem.qml
    controls/RoundClip.qml
    controls/Shadow.qml
    controls/PanelMotion.qml
    controls/Choice.qml
    controls/Flyout.qml
    controls/Dialog.qml
    controls/HoverTip.qml
    controls/MenuStack.qml
    controls/MenuPanel.qml
    controls/menufilter.js
    controls/StartIcon.qml
    controls/Breadcrumbs.qml
    controls/LocationHistory.qml
    controls/NavigationPane.qml
    controls/NavigationRow.qml
    controls/NavigationShortcuts.qml
    controls/TouchPress.qml
    controls/WheelScroll.qml)
# RectangularShadow joined QtQuick.Effects in Qt 6.9. On older Qt,
# supply the same subset used by Shadow and the authentication dialog.
if(Qt6_VERSION VERSION_LESS 6.9)
    list(APPEND CONTROLS_QML_FILES controls/compat/RectangularShadow.qml)
endif()
foreach(file IN LISTS CONTROLS_QML_FILES)
    get_filename_component(name ${file} NAME)
    set_source_files_properties(${file} PROPERTIES QT_RESOURCE_ALIAS ${name})
endforeach()
set_source_files_properties(controls/Theme.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
set_source_files_properties(controls/MenuPanel.qml PROPERTIES QT_QML_INTERNAL_TYPE TRUE)

qt_add_qml_module(vela-controls
    URI Vela.Controls
    VERSION 1.0
    OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/Vela/Controls
    QML_FILES ${CONTROLS_QML_FILES}
    SOURCES
        src/controls.h
        src/controls.cpp
        src/accentsource.h
        src/appearance.cpp
        src/appearance.h
        src/backgroundeffects.cpp
        src/backgroundeffects.h
        src/touchevents.cpp
        src/touchevents.h
        src/breezeicons.h
        src/defaults.h
        src/iconprovider.h
        src/language.h
        src/mica.h
        src/inputprivacy.cpp
        src/inputprivacy.h
        src/navigationbuttons.cpp
        src/navigationbuttons.h
        src/pixelaligneditem.cpp
        src/pixelaligneditem.h
        src/systemfont.h
        src/themefile.h
        src/velaconf.h
        src/wheelscroller.cpp
        src/wheelscroller.h
        src/windowrecovery.cpp
        src/waylandpresence.h
        ${CONTROLS_GENERATED_DIR}/ext-background-effect-v1-client-protocol.h
        ${CONTROLS_GENERATED_DIR}/ext-background-effect-v1-protocol.c)

target_include_directories(vela-controls PUBLIC src "${PROJECT_BINARY_DIR}/i18n" PRIVATE ${CONTROLS_GENERATED_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../compositor/src)
target_compile_options(vela-controls PRIVATE -Wall -Wextra)
target_link_libraries(vela-controls PUBLIC
    vela-look
    vela-color # Style.tonal (appearance.cpp)
    vela-dates # Dates (controls.h)
    vela-rendering
    vela-process
    vela-kdeconfig # KDE's icon theme (appearance.cpp, iconprovider.h)
    vela-theme-tokens
    Qt6::DBus
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    Qt6::QuickControls2
    Qt6::Svg
    PRIVATE
    vela-surface-discovery
    Qt6::WaylandClient
    PkgConfig::CONTROLS_WAYLAND_CLIENT)

# A single in-tree entry point for clients. Keep the two underlying
# targets for tools that inspect sources, including lupdate.
add_library(vela-ui INTERFACE)
add_library(Vela::Controls ALIAS vela-ui)
target_link_libraries(vela-ui INTERFACE vela-controls vela-controlsplugin)
target_compile_features(vela-ui INTERFACE cxx_std_20)

if(VELA_TOOLKIT_ONLY)
    return()
endif()

# The pages of Settings and what its search finds there, shared by Settings
# and Start's search (docs/start-menu.md §4.4). Its texts are translated in
# both programs, from their own context.
add_library(vela-settings-catalog STATIC src/settingscatalog.cpp src/settingscatalog.h)
target_include_directories(vela-settings-catalog PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(vela-settings-catalog PRIVATE -Wall -Wextra)
target_link_libraries(vela-settings-catalog PUBLIC Qt6::Core)
if(NOT VELA_BUILD_UPDATER)
    target_compile_definitions(vela-settings-catalog PRIVATE VELA_UPDATES_MANAGED_BY_SYSTEM)
endif()

# The shared pieces under Qt Quick Test (tests/tst_*.qml): their states,
# fades, keyboard and accessibility, with animation effects on and off.
if(VELA_BUILD_TOOLS)
    find_package(Qt6 6.5 REQUIRED COMPONENTS QuickTest)
    qt_add_executable(vela-controls-test tests/controls_test.cpp tests/accessibleprobe.h tests/inputmethod.h tests/look.h tests/sheet.h)
    target_compile_definitions(vela-controls-test PRIVATE QUICK_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_compile_options(vela-controls-test PRIVATE -Wall -Wextra)
    target_include_directories(vela-controls-test PRIVATE ${PROJECT_SOURCE_DIR}/common/tests)
    target_link_libraries(vela-controls-test PRIVATE vela-controls vela-controlsplugin Qt6::QuickTest)
    vela_add_qt_test(NAME controls COMMAND vela-controls-test TIMEOUT 120)
    vela_add_qt_test(NAME controls-no-effects COMMAND vela-controls-test TIMEOUT 120
        ENVIRONMENT "VELA_TEST_ANIMATION_EFFECTS=no")
    # The same runner with a theme of expressive controls and motion
    # (quicktest.h, VELA_TEST_THEME), on the tests in tests/expressive/ only:
    # the others assert the default look, and those skip themselves there.
    vela_add_qt_test(NAME controls-expressive
        COMMAND vela-controls-test -input ${CMAKE_CURRENT_SOURCE_DIR}/tests/expressive
        TIMEOUT 120 ENVIRONMENT "VELA_TEST_THEME=expressive")
    vela_add_qt_test(NAME controls-expressive-no-effects
        COMMAND vela-controls-test -input ${CMAKE_CURRENT_SOURCE_DIR}/tests/expressive
        TIMEOUT 120 ENVIRONMENT "VELA_TEST_THEME=expressive" "VELA_TEST_ANIMATION_EFFECTS=no")
    # Each expressive piece alone inside the default theme (VELA_TEST_THEME=
    # controls, motion, color): the mixed combinations.
    foreach(piece controls motion color)
        vela_add_qt_test(NAME controls-expressive-${piece}
            COMMAND vela-controls-test -input ${CMAKE_CURRENT_SOURCE_DIR}/tests/expressive
            TIMEOUT 120 ENVIRONMENT "VELA_TEST_THEME=${piece}")
    endforeach()

    find_package(Qt6 6.5 REQUIRED COMPONENTS Test)
    qt_add_executable(vela-windows-test tests/windows_test.cpp)
    target_compile_options(vela-windows-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-windows-test PRIVATE Vela::Controls Qt6::Test)
    vela_add_qt_test(NAME controls-windows COMMAND vela-windows-test engines badRoot ISOLATE_XDG)

    # The mouse's side buttons as Back and Forward requests (navigationbuttons.cpp).
    qt_add_executable(vela-navigation-buttons-test tests/navigation_buttons_test.cpp
        src/navigationbuttons.cpp src/navigationbuttons.h)
    target_include_directories(vela-navigation-buttons-test PRIVATE src)
    target_compile_options(vela-navigation-buttons-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-navigation-buttons-test PRIVATE Qt6::Gui Qt6::Test)
    vela_add_qt_test(NAME navigation-buttons COMMAND vela-navigation-buttons-test TIMEOUT 30)

    # The wheel as Qt sends it on Wayland (wheelscroller.cpp).
    qt_add_executable(vela-wheelscroller-test tests/wheelscroller_test.cpp)
    target_compile_options(vela-wheelscroller-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-wheelscroller-test PRIVATE vela-controls vela-controlsplugin Qt6::Test)
    vela_add_qt_test(NAME wheelscroller COMMAND vela-wheelscroller-test TIMEOUT 30)

    # vela-color against Material Color Utilities' own results.
    qt_add_executable(vela-color-test tests/color_test.cpp)
    target_compile_options(vela-color-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-color-test PRIVATE vela-color Qt6::Test)
    vela_add_qt_test(NAME color COMMAND vela-color-test TIMEOUT 60)

    # Settings' pages shared with Start's search, against Settings' files.
    qt_add_executable(vela-settingscatalog-test tests/settingscatalog.cpp)
    target_compile_options(vela-settingscatalog-test PRIVATE -Wall -Wextra)
    target_compile_definitions(vela-settingscatalog-test PRIVATE
        SETTINGS_PAGES_DIR="${PROJECT_SOURCE_DIR}/settings/qml/pages")
    target_link_libraries(vela-settingscatalog-test PRIVATE vela-settings-catalog Qt6::Test)
    vela_add_qt_test(NAME settingscatalog COMMAND vela-settingscatalog-test TIMEOUT 30)

    # The date formats, for every locale Qt knows.
    qt_add_executable(vela-dates-test tests/dates_test.cpp)
    target_compile_options(vela-dates-test PRIVATE -Wall -Wextra)
    target_compile_definitions(vela-dates-test PRIVATE SOURCE_ROOT="${PROJECT_SOURCE_DIR}")
    target_link_libraries(vela-dates-test PRIVATE vela-dates Qt6::Test)
    vela_add_qt_test(NAME dates COMMAND vela-dates-test ISOLATE_XDG TIMEOUT 30)

    # The automatic suspend inhibitor, against a fake logind.
    qt_add_executable(vela-keepawake-test tests/keepawake_test.cpp tests/fakeinhibitors.h src/keepawake.h)
    target_include_directories(vela-keepawake-test PRIVATE src)
    target_compile_options(vela-keepawake-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-keepawake-test PRIVATE Qt6::DBus Qt6::Gui Qt6::Test)
    vela_add_qt_test(NAME keepawake COMMAND vela-keepawake-test REQUIRE_PRIVATE_DBUS TIMEOUT 60)

    qt_add_executable(vela-dbuscall-test tests/dbuscall_test.cpp dbuscall.h)
    target_include_directories(vela-dbuscall-test PRIVATE .)
    target_compile_options(vela-dbuscall-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-dbuscall-test PRIVATE Qt6::DBus Qt6::Test)
    vela_add_qt_test(NAME dbuscall COMMAND vela-dbuscall-test REQUIRE_PRIVATE_DBUS TIMEOUT 60)

    # KDE's configuration files without KDE; the D-Bus messages on a bus of
    # its own.
    qt_add_executable(vela-kdeconfig-test tests/kdeconfig_test.cpp)
    target_compile_options(vela-kdeconfig-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-kdeconfig-test PRIVATE vela-kdeconfig Qt6::DBus Qt6::Test)
    # Without dbus-run-session: no bus at all (the desktop's would hear KDE's
    # reload signals), and the D-Bus test skipped.
    vela_add_qt_test(NAME kdeconfig COMMAND vela-kdeconfig-test PRIVATE_DBUS TIMEOUT 60)

    # Real-process environment tests need no GPU, display, or Qt 6.6 APIs.
    qt_add_executable(vela-process-launch-test tests/process_launch.cpp)
    target_compile_options(vela-process-launch-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-process-launch-test PRIVATE vela-process)
    vela_add_qt_test(NAME process-launch-environment COMMAND vela-process-launch-test TIMEOUT 30)

    include(tests/text_rendering.cmake)
endif()

# vela-audio: the audio backend of the shell and Settings (docs/audio.md).
add_subdirectory(audio)
# vela-bluetooth-client: Bluetooth for the shell and Settings
# (docs/bluetooth.md §8).
add_subdirectory(bluetooth)
# vela-updates-client: updates for the shell and Settings
# (docs/updates.md §8).
add_subdirectory(updates)
