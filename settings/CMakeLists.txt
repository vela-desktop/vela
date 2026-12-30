# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# Vela's Settings app: Qt Quick, like the shell, whose pieces it partly reuses
# (installed apps, system programs, system status).
find_package(Qt6 6.5 REQUIRED COMPONENTS DBus Gui Network Qml Quick QuickControls2 Svg WaylandClient)

qt_standard_project_setup(REQUIRES 6.5)

# Output configuration is native and built even when test tools are disabled.
find_package(PkgConfig REQUIRED)
pkg_check_modules(DISPLAYS_WAYLAND REQUIRED IMPORTED_TARGET wayland-client)
# The keyboard layouts' catalogue (docs/keyboard.md §5.1).
pkg_check_modules(XKBREGISTRY REQUIRED IMPORTED_TARGET xkbregistry)
# Its preview: keymaps and Compose (§5.4).
pkg_check_modules(XKBCOMMON REQUIRED IMPORTED_TARGET xkbcommon)
find_program(DISPLAYS_WAYLAND_SCANNER NAMES wayland-scanner REQUIRED)
set(DISPLAYS_GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/protocols)
file(MAKE_DIRECTORY ${DISPLAYS_GENERATED_DIR})
set(DISPLAYS_PROTOCOL_SOURCES)
foreach(name wlr-output-management-unstable-v1 vela-output-preview-v1)
    set(xml ${PROJECT_SOURCE_DIR}/protocols/${name}.xml)
    set(header ${DISPLAYS_GENERATED_DIR}/${name}-client-protocol.h)
    set(code ${DISPLAYS_GENERATED_DIR}/${name}-protocol.c)
    add_custom_command(OUTPUT ${header} ${code}
        COMMAND ${DISPLAYS_WAYLAND_SCANNER} client-header ${xml} ${header}
        COMMAND ${DISPLAYS_WAYLAND_SCANNER} private-code ${xml} ${code}
        DEPENDS ${xml})
    list(APPEND DISPLAYS_PROTOCOL_SOURCES ${header} ${code})
endforeach()
# Recording a custom shortcut: the compositor's shortcuts stay off for
# Settings' window meanwhile (docs/keyboard.md §9.1).
pkg_get_variable(SETTINGS_WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
set(SETTINGS_INHIBIT_XML
    ${SETTINGS_WAYLAND_PROTOCOLS_DIR}/unstable/keyboard-shortcuts-inhibit/keyboard-shortcuts-inhibit-unstable-v1.xml)
set(SETTINGS_INHIBIT_HEADER ${DISPLAYS_GENERATED_DIR}/keyboard-shortcuts-inhibit-unstable-v1-client-protocol.h)
set(SETTINGS_INHIBIT_CODE ${DISPLAYS_GENERATED_DIR}/keyboard-shortcuts-inhibit-unstable-v1-protocol.c)
add_custom_command(OUTPUT ${SETTINGS_INHIBIT_HEADER} ${SETTINGS_INHIBIT_CODE}
    COMMAND ${DISPLAYS_WAYLAND_SCANNER} client-header ${SETTINGS_INHIBIT_XML} ${SETTINGS_INHIBIT_HEADER}
    COMMAND ${DISPLAYS_WAYLAND_SCANNER} private-code ${SETTINGS_INHIBIT_XML} ${SETTINGS_INHIBIT_CODE}
    DEPENDS ${SETTINGS_INHIBIT_XML})
# One target compiles it, for Settings and its test: two targets with the
# same custom command could run it at once.
add_library(vela-settings-inhibit STATIC ${SETTINGS_INHIBIT_HEADER} ${SETTINGS_INHIBIT_CODE})
target_include_directories(vela-settings-inhibit PUBLIC ${DISPLAYS_GENERATED_DIR})
target_link_libraries(vela-settings-inhibit PUBLIC PkgConfig::DISPLAYS_WAYLAND)
add_library(vela-displays STATIC src/displays.cpp src/displays.h ${DISPLAYS_PROTOCOL_SOURCES})
target_include_directories(vela-displays PUBLIC src PRIVATE ${DISPLAYS_GENERATED_DIR})
target_link_libraries(vela-displays PUBLIC Qt6::Gui PRIVATE PkgConfig::DISPLAYS_WAYLAND)
target_compile_options(vela-displays PRIVATE -Wall -Wextra)

set(SHELL_SRC ${PROJECT_SOURCE_DIR}/shell/src)

# Compile the models and their Qt meta-objects once for the applications and tests.
vela_add_model(vela-power-panel powerpanel vela-power-policy vela-compositor-connection)
target_include_directories(vela-power-panel PRIVATE ${SHELL_SRC})
vela_add_model(vela-default-apps defaultapps vela-apps vela-terminal-lookup)
target_include_directories(vela-default-apps PRIVATE ${SHELL_SRC})
vela_add_model(vela-keyboard-options keyboardoptions Qt6::Core)
vela_add_model(vela-tray-icons trayicons Qt6::DBus)
vela_add_model(vela-preferences preferences vela-keyboard-options vela-controls Qt6::Network)
target_link_libraries(vela-preferences PUBLIC vela-power-policy)
if(VELA_BUILD_SECRETS)
    target_compile_definitions(vela-preferences PRIVATE VELA_SECRETS_EXECUTABLE="${CMAKE_INSTALL_FULL_BINDIR}/vela-secrets")
endif()
vela_add_model(vela-custom-shortcuts customshortcuts vela-shortcuts vela-settings-inhibit Qt6::Gui)
vela_add_model(vela-keyboard-layouts keyboardlayouts vela-keyboard-options PkgConfig::XKBREGISTRY)
vela_add_model(vela-keyboard-preview keyboardpreview Qt6::Gui PkgConfig::XKBCOMMON)
vela_add_model(vela-startup-backends about vela-dates vela-process Qt6::DBus Qt6::Gui)

# Use the compositor's night light and legacy name handling in Settings and its tests.
target_sources(vela-preferences PRIVATE
    ${PROJECT_SOURCE_DIR}/compositor/src/color.c
    ${PROJECT_SOURCE_DIR}/compositor/src/legacy_names.c)
target_include_directories(vela-preferences PRIVATE ${SHELL_SRC} ${PROJECT_SOURCE_DIR}/compositor/src)
target_sources(vela-startup-backends PRIVATE src/datetime.cpp src/datetime.h src/systeminfo.h)
target_include_directories(vela-startup-backends PRIVATE ${SHELL_SRC})
target_compile_definitions(vela-startup-backends PRIVATE VELA_VERSION="${PROJECT_VERSION}")

set(vela_settings_models
    vela-preferences vela-custom-shortcuts vela-keyboard-layouts vela-keyboard-preview
    vela-startup-backends vela-power-panel vela-default-apps)

qt_add_executable(vela-settings
    src/main.cpp
    src/settingspages.h
    ${SHELL_SRC}/audioapps.h
    ${SHELL_SRC}/desktopexec.h)
target_include_directories(vela-settings PRIVATE ${SHELL_SRC} ${PROJECT_SOURCE_DIR}/compositor/src
    ${DISPLAYS_GENERATED_DIR})

set(SETTINGS_QML_FILES
    qml/Main.qml
    qml/SettingsSearch.qml
    qml/NetworkStartup.qml
    qml/NavigationEntry.qml
    qml/Card.qml
    qml/BrightnessCard.qml
    qml/CardGroup.qml
    qml/LinkCard.qml
    qml/TouchChoice.qml
    qml/TouchLink.qml
    qml/TouchOptions.qml
    qml/TouchOutputChoice.qml
    qml/Choice.qml
    qml/RadioButton.qml
    qml/LevelBar.qml
    qml/MoreMenu.qml
    qml/Flyout.qml
    qml/BluetoothDevice.qml
    qml/AddDeviceDialog.qml
    qml/StillVisibleCard.qml
    qml/UpdateStatusCard.qml
    qml/WhatsNew.qml
    qml/UpdateOptions.qml
    qml/PageHeader.qml
    qml/DesktopPreview.qml
    qml/AccentCard.qml
    qml/PictureTile.qml
    qml/ThemeGallery.qml
    qml/StyleGallery.qml
    qml/StyleChooser.qml
    qml/MenuEntriesCard.qml
    qml/StartIconCard.qml
    qml/AccentPicker.qml
    qml/TaskbarAlignmentCard.qml
    qml/ResetThemesCard.qml
    qml/ThemeInUseCard.qml
    qml/OwnThemesCard.qml
    qml/CursorSizeField.qml
    qml/UndoBar.qml
    qml/Page.qml
    qml/pages/HomePage.qml
    qml/pages/SystemPage.qml
    qml/pages/DisplayPage.qml
    qml/pages/SoundPage.qml
    qml/pages/SoundDevicePage.qml
    qml/pages/VolumeMixerPage.qml
    qml/pages/NotificationsPage.qml
    qml/pages/PowerPage.qml
    qml/pages/AboutPage.qml
    qml/pages/UpdatesPage.qml
    qml/pages/BluetoothPage.qml
    qml/pages/NetworkPage.qml
    qml/pages/PersonalizationPage.qml
    qml/pages/BackgroundPage.qml
    qml/pages/LockScreenPage.qml
    qml/pages/ColorsPage.qml
    qml/pages/ContextMenuPage.qml
    qml/pages/ThemesPage.qml
    qml/pages/TaskbarPage.qml
    qml/pages/StartPage.qml
    qml/pages/AppsPage.qml
    qml/pages/InstalledAppsPage.qml
    qml/pages/DefaultAppsPage.qml
    qml/pages/DefaultAppPage.qml
    qml/pages/TimeLanguagePage.qml
    qml/pages/DateTimePage.qml
    qml/pages/KeyboardPage.qml
    qml/pages/KeyboardLayoutsPage.qml
    qml/pages/Graphemes.js
    qml/pages/KeyboardTypingPage.qml
    qml/pages/KeyboardShortcutsPage.qml
    qml/pages/NightLightPage.qml
    qml/pages/AccessibilityPage.qml
    qml/pages/MousePage.qml
    qml/pages/TouchpadPage.qml
    qml/pages/TouchPage.qml
    qml/pages/TouchscreenPage.qml
    qml/pages/ClipboardPage.qml)

foreach(file IN LISTS SETTINGS_QML_FILES)
    get_filename_component(name ${file} NAME)
    set_source_files_properties(${file} PROPERTIES QT_RESOURCE_ALIAS ${name})
endforeach()

qt_add_qml_module(vela-settings
    URI Vela.Settings
    VERSION 1.0
    # Where Vela.Controls and Vela.Bluetooth.Ui are built, for qmllint.
    IMPORT_PATH ${PROJECT_BINARY_DIR}/common ${PROJECT_BINARY_DIR}/common/bluetooth
    QML_FILES ${SETTINGS_QML_FILES})

target_compile_options(vela-settings PRIVATE -Wall -Wextra)

# The shell's default wallpaper, to show it and compute its Mica color.
qt_add_resources(vela-settings "images"
    PREFIX "/vela"
    BASE ${PROJECT_SOURCE_DIR}
    FILES ${PROJECT_SOURCE_DIR}/images/vela_splash_169.svg)
target_link_libraries(vela-settings PRIVATE
    ${vela_settings_models}
    vela-apps vela-system-actions vela-service-menus vela-network
    vela-system-status vela-brightness-model vela-compositor-connection vela-keyboard-options vela-tray-icons
    vela-alloc
    vela-settings-catalog # Settings' pages (common/src/settingscatalog.h)
    vela-touchscreen
    vela-shortcuts # the matcher and Vela's shortcut table (common/shortcuts)
    vela-terminal-lookup # Default apps > Terminal (common/terminal)
    PkgConfig::DISPLAYS_WAYLAND
    vela-displays
    Qt6::DBus
    Qt6::Gui
    Qt6::Network
    Qt6::Qml
    Qt6::Quick
    Qt6::QuickControls2
    Qt6::Svg
    vela-controls # Theme, Button, TextBox, Style (common/)
    vela-controlsplugin
    vela-audio # the sound (common/audio, docs/audio.md)
    vela-bluetooth-client # Bluetooth (common/bluetooth, docs/bluetooth.md)
    vela-bluetooth-uiplugin
    vela-updates-client) # Updates (common/updates, docs/updates.md)

install(TARGETS vela-settings RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES vela-settings.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)

vela_add_translations(vela-settings i18n
    SOURCE_TARGETS vela-settings-catalog vela-settings vela-displays vela-controls vela-bluetooth-client vela-bluetooth-ui vela-updates-client
    vela-apps vela-system-actions vela-service-menus vela-network
    vela-system-status vela-brightness-model vela-keyboard-options vela-tray-icons
    ${vela_settings_models})

# Settings' own pieces (tests/tst_*.qml) under Qt Quick Test, with fake
# Vela.Bluetooth and Vela.Updates, with animation effects on and off.
if(VELA_BUILD_TOOLS)
    find_package(Qt6 6.5 REQUIRED COMPONENTS QuickTest)
    qt_add_executable(vela-settings-test tests/settings_test.cpp)
    target_compile_definitions(vela-settings-test PRIVATE QUICK_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests"
        FAKE_BLUETOOTH="${PROJECT_SOURCE_DIR}/common/bluetooth/tests/FakeBluetooth.qml"
        FAKE_UPDATES="${PROJECT_SOURCE_DIR}/common/updates/tests/FakeUpdates.qml"
        FAKE_PREFS="${CMAKE_CURRENT_SOURCE_DIR}/tests/FakePrefs.qml")
    target_compile_options(vela-settings-test PRIVATE -Wall -Wextra)
    target_include_directories(vela-settings-test PRIVATE ${PROJECT_SOURCE_DIR}/common/tests)
    target_link_libraries(vela-settings-test PRIVATE vela-accessible-probe vela-controls vela-controlsplugin vela-bluetooth-uiplugin Qt6::QuickTest)
    vela_add_qt_test(NAME settings-controls COMMAND vela-settings-test TIMEOUT 60)
    vela_add_qt_test(NAME settings-controls-no-effects COMMAND vela-settings-test TIMEOUT 60
        ENVIRONMENT "VELA_TEST_ANIMATION_EFFECTS=no")
    # Under a theme of expressive controls and motion (common/tests/quicktest.h,
    # VELA_TEST_THEME), on tests/expressive/ only.
    vela_add_qt_test(NAME settings-controls-expressive
        COMMAND vela-settings-test -input ${CMAKE_CURRENT_SOURCE_DIR}/tests/expressive
        TIMEOUT 60 ENVIRONMENT "VELA_TEST_THEME=expressive")
    vela_add_qt_test(NAME settings-controls-expressive-no-effects
        COMMAND vela-settings-test -input ${CMAKE_CURRENT_SOURCE_DIR}/tests/expressive
        TIMEOUT 60 ENVIRONMENT "VELA_TEST_THEME=expressive" "VELA_TEST_ANIMATION_EFFECTS=no")
    # The expressive controls alone.
    vela_add_qt_test(NAME settings-controls-expressive-controls
        COMMAND vela-settings-test -input ${CMAKE_CURRENT_SOURCE_DIR}/tests/expressive
        TIMEOUT 60 ENVIRONMENT "VELA_TEST_THEME=controls")
endif()

# Preferences on a private vela-shell.conf: Personalization's choices.
if(VELA_BUILD_TOOLS)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Test)
    qt_add_executable(vela-preferences-test tests/preferences_test.cpp)
    target_include_directories(vela-preferences-test PRIVATE ${PROJECT_SOURCE_DIR}/common/tests ${PROJECT_SOURCE_DIR}/common/src src ${SHELL_SRC} ${PROJECT_SOURCE_DIR}/compositor/src)
    target_compile_options(vela-preferences-test PRIVATE -Wall -Wextra)
    target_compile_definitions(vela-preferences-test PRIVATE SETTINGS_QML_DIR="${CMAKE_CURRENT_SOURCE_DIR}/qml")
    if(VELA_BUILD_SECRETS)
        target_compile_definitions(vela-preferences-test PRIVATE VELA_BUILD_SECRETS)
    endif()
    target_link_libraries(vela-preferences-test PRIVATE vela-preferences vela-controlsplugin Qt6::Test)
    # KDE's change signals (icons, fonts, cursor) on a bus of its own, never
    # to the apps of the session running the tests.
    # Without dbus-run-session: no bus at all, and the D-Bus parts skipped.
    vela_add_qt_test(NAME settings-preferences COMMAND vela-preferences-test PRIVATE_DBUS TIMEOUT 120)

    # Custom shortcuts: recording, refusals, the file (docs/keyboard.md §9).
    qt_add_executable(vela-customshortcuts-test tests/customshortcuts_test.cpp)
    target_include_directories(vela-customshortcuts-test PRIVATE src)
    target_compile_options(vela-customshortcuts-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-customshortcuts-test PRIVATE vela-custom-shortcuts Qt6::Test)
    vela_add_qt_test(NAME settings-customshortcuts COMMAND vela-customshortcuts-test)
    # Check the recorder independently of Vela.Controls.
    vela_add_qt_import_test(settings-customshortcuts-imports vela-customshortcuts-test)

    # Settings > About's reading of the system files and of lspci.
    qt_add_executable(vela-systeminfo-test tests/systeminfo_test.cpp src/systeminfo.h)
    target_include_directories(vela-systeminfo-test PRIVATE src)
    target_compile_options(vela-systeminfo-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-systeminfo-test PRIVATE Qt6::Core Qt6::Test)
    vela_add_qt_test(NAME settings-systeminfo COMMAND vela-systeminfo-test)

    # Default apps' candidates, on file types and apps of the test's own.
    qt_add_executable(vela-defaultapps-test tests/defaultapps_test.cpp)
    target_include_directories(vela-defaultapps-test PRIVATE src ${SHELL_SRC} ${SHELL_SRC}/../tests)
    target_compile_options(vela-defaultapps-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-defaultapps-test PRIVATE vela-default-apps Qt6::Test)
    vela_add_qt_test(NAME settings-defaultapps COMMAND vela-defaultapps-test)

    # The keyboard layouts and where the layout in use comes from.
    qt_add_executable(vela-keyboardlayouts-test tests/keyboardlayouts_test.cpp)
    target_include_directories(vela-keyboardlayouts-test PRIVATE src)
    target_compile_options(vela-keyboardlayouts-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-keyboardlayouts-test PRIVATE vela-keyboard-layouts Qt6::Test)
    target_compile_definitions(vela-keyboardlayouts-test PRIVATE KEYBOARD_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/keyboard")
    vela_add_qt_test(NAME settings-keyboardlayouts COMMAND vela-keyboardlayouts-test)
    # Keyboard > Typing's keys over the XKB options.
    qt_add_executable(vela-keyboardoptions-test tests/keyboardoptions_test.cpp)
    target_include_directories(vela-keyboardoptions-test PRIVATE src)
    target_compile_options(vela-keyboardoptions-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-keyboardoptions-test PRIVATE vela-keyboard-options Qt6::Test)
    vela_add_qt_test(NAME settings-keyboardoptions COMMAND vela-keyboardoptions-test)
    # Trying a layout: its keymap, drawing and typing (system XKB data).
    qt_add_executable(vela-keyboardpreview-test tests/keyboardpreview_test.cpp)
    target_include_directories(vela-keyboardpreview-test PRIVATE src)
    target_compile_options(vela-keyboardpreview-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-keyboardpreview-test PRIVATE vela-keyboard-preview Qt6::Test)
    vela_add_qt_test(NAME settings-keyboardpreview COMMAND vela-keyboardpreview-test ISOLATE_XDG)

    # The notification area's icons, from a fake watcher on a private bus.
    find_program(DBUS_RUN_SESSION_EXECUTABLE dbus-run-session)
    if(DBUS_RUN_SESSION_EXECUTABLE)
        qt_add_executable(vela-trayicons-test tests/trayicons_test.cpp
            ${PROJECT_SOURCE_DIR}/common/tests/sniproperties.h)
        target_include_directories(vela-trayicons-test PRIVATE src ${PROJECT_SOURCE_DIR}/common/tests)
        target_compile_options(vela-trayicons-test PRIVATE -Wall -Wextra)
        target_link_libraries(vela-trayicons-test PRIVATE vela-tray-icons Qt6::Test)
        vela_add_qt_test(NAME settings-trayicons COMMAND vela-trayicons-test REQUIRE_PRIVATE_DBUS TIMEOUT 30)

        # Startup-sensitive backends: async D-Bus, deferred GPU probe and lazy loading.
        qt_add_executable(vela-startup-backends-test tests/startup_backends_test.cpp src/systeminfo.h src/settingspages.h
            ${SHELL_SRC}/desktopexec.h)
        target_include_directories(vela-startup-backends-test PRIVATE src ${SHELL_SRC})
        target_compile_options(vela-startup-backends-test PRIVATE -Wall -Wextra)
        target_link_libraries(vela-startup-backends-test PRIVATE vela-startup-backends vela-apps vela-tray-icons
            vela-settings-catalog Qt6::Qml Qt6::Test)
        vela_add_qt_test(NAME settings-startup-backends COMMAND vela-startup-backends-test
            REQUIRE_PRIVATE_DBUS TIMEOUT 30)
    endif()
endif()

if(VELA_BUILD_TOOLS AND VELA_BUILD_COMPOSITOR)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Test)
    qt_add_executable(vela-displays-test tests/displays_test.cpp)
    target_include_directories(vela-displays-test PRIVATE ${DISPLAYS_GENERATED_DIR})
    target_link_libraries(vela-displays-test PRIVATE vela-displays Qt6::Test PkgConfig::DISPLAYS_WAYLAND)
    target_compile_options(vela-displays-test PRIVATE -Wall -Wextra)
    target_link_options(vela-displays-test PRIVATE
        -Wl,--wrap=wl_display_flush -Wl,--wrap=wl_display_dispatch -Wl,--wrap=wl_display_disconnect)
    add_dependencies(vela-displays-test vela-display-test-server)
    vela_add_qt_test(NAME settings-displays COMMAND vela-displays-test $<TARGET_FILE:vela-display-test-server> TIMEOUT 60)
endif()
