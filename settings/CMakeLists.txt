# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# Vela's Settings app: Qt Quick, like the shell, whose pieces it partly reuses
# (installed apps, system programs, system status).
find_package(Qt6 6.5 REQUIRED COMPONENTS DBus Gui Network Qml Quick QuickControls2 Svg)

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

qt_add_executable(vela-settings
    src/main.cpp
    src/about.cpp
    src/about.h
    src/systeminfo.h
    src/datetime.cpp
    src/datetime.h
    src/customshortcuts.cpp
    src/customshortcuts.h
    src/defaultapps.cpp
    src/defaultapps.h
    src/keyboardlayouts.cpp
    src/keyboardlayouts.h
    src/keyboardoptions.cpp
    src/keyboardoptions.h
    src/keyboardpreview.cpp
    src/keyboardpreview.h
    src/preferences.cpp
    src/preferences.h
    src/settingspages.h
    src/trayicons.cpp
    src/trayicons.h
    ${PROJECT_SOURCE_DIR}/compositor/src/color.c # night light's temperature, read as the compositor does
    ${PROJECT_SOURCE_DIR}/compositor/src/color.h
    ${PROJECT_SOURCE_DIR}/compositor/src/legacy_names.c
    ${PROJECT_SOURCE_DIR}/compositor/src/legacy_names.h
    ${SHELL_SRC}/appmodel.cpp
    ${SHELL_SRC}/appmodel.h
    ${SHELL_SRC}/appsearch.cpp
    ${SHELL_SRC}/appsearch.h
    ${SHELL_SRC}/appusage.cpp
    ${SHELL_SRC}/appusage.h
    ${SHELL_SRC}/knownapps.cpp
    ${SHELL_SRC}/knownapps.h
    ${SHELL_SRC}/audioapps.h
    ${SHELL_SRC}/network.cpp
    ${SHELL_SRC}/network.h
    ${SHELL_SRC}/desktopexec.h
    ${SHELL_SRC}/servicemenus.cpp # Personalization > Context menu lists them
    ${SHELL_SRC}/servicemenus.h
    ${SHELL_SRC}/systemactions.cpp
    ${SHELL_SRC}/systemactions.h
    ${SHELL_SRC}/systemstatus.cpp
    ${SHELL_SRC}/systemstatus.h
    ${SHELL_SRC}/brightness.cpp
    ${SHELL_SRC}/brightness.h)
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
    qml/Choice.qml
    qml/RadioButton.qml
    qml/LevelBar.qml
    qml/MoreMenu.qml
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
target_compile_definitions(vela-settings PRIVATE VELA_VERSION="${PROJECT_VERSION}")

# The shell's default wallpaper, to show it and compute its Mica color.
qt_add_resources(vela-settings "images"
    PREFIX "/vela"
    BASE ${PROJECT_SOURCE_DIR}
    FILES ${PROJECT_SOURCE_DIR}/images/vela_splash_169.svg)
target_link_libraries(vela-settings PRIVATE vela-alloc
    vela-settings-catalog # Settings' pages (common/src/settingscatalog.h)
    vela-shortcuts # the matcher and Vela's shortcut table (common/shortcuts)
    vela-terminal-lookup # Default apps > Terminal (common/terminal)
    vela-settings-inhibit # keyboard-shortcuts-inhibit, while recording
    PkgConfig::DISPLAYS_WAYLAND
    PkgConfig::XKBREGISTRY
    PkgConfig::XKBCOMMON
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

# Translations: strings in the code are in English. Each language has its
# i18n/vela-settings_<lang>.ts (it: Italian, pt: Brazilian Portuguese, de: German),
# compiled into the executable as :/i18n/vela-settings_<lang>.qm and loaded by
# common/src/language.h. After changing texts:
#   cmake --build build --target update_translations
find_package(Qt6 6.7 REQUIRED COMPONENTS LinguistTools)
qt_add_translations(TARGETS vela-settings SOURCE_TARGETS vela-settings-catalog vela-settings vela-displays vela-controls vela-bluetooth-client vela-bluetooth-ui vela-updates-client
    TS_FILES i18n/vela-settings_it.ts i18n/vela-settings_pt.ts i18n/vela-settings_de.ts
    RESOURCE_PREFIX /i18n
    LUPDATE_TARGET vela-settings_lupdate
    LRELEASE_TARGET vela-settings_lrelease
    LUPDATE_OPTIONS -source-language en -no-obsolete -locations none)

# Settings' own pieces (tests/tst_*.qml) under Qt Quick Test, with fake
# Vela.Bluetooth and Vela.Updates, with animation effects on and off.
if(VELA_BUILD_TOOLS)
    find_package(Qt6 6.5 REQUIRED COMPONENTS QuickTest)
    qt_add_executable(vela-settings-test tests/settings_test.cpp ${PROJECT_SOURCE_DIR}/common/tests/accessibleprobe.h)
    target_compile_definitions(vela-settings-test PRIVATE QUICK_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests"
        FAKE_BLUETOOTH="${PROJECT_SOURCE_DIR}/common/bluetooth/tests/FakeBluetooth.qml"
        FAKE_UPDATES="${PROJECT_SOURCE_DIR}/common/updates/tests/FakeUpdates.qml"
        FAKE_PREFS="${CMAKE_CURRENT_SOURCE_DIR}/tests/FakePrefs.qml")
    target_compile_options(vela-settings-test PRIVATE -Wall -Wextra)
    target_include_directories(vela-settings-test PRIVATE ${PROJECT_SOURCE_DIR}/common/tests)
    target_link_libraries(vela-settings-test PRIVATE vela-controls vela-controlsplugin vela-bluetooth-uiplugin Qt6::QuickTest)
    add_test(NAME settings-controls COMMAND vela-settings-test)
    add_test(NAME settings-controls-no-effects COMMAND vela-settings-test)
    set_tests_properties(settings-controls-no-effects PROPERTIES ENVIRONMENT "VELA_TEST_ANIMATION_EFFECTS=no")
    set_tests_properties(settings-controls settings-controls-no-effects PROPERTIES TIMEOUT 60)
    # Under a theme of expressive controls and motion (common/tests/quicktest.h,
    # VELA_TEST_THEME), on tests/expressive/ only.
    add_test(NAME settings-controls-expressive COMMAND vela-settings-test -input ${CMAKE_CURRENT_SOURCE_DIR}/tests/expressive)
    add_test(NAME settings-controls-expressive-no-effects COMMAND vela-settings-test -input ${CMAKE_CURRENT_SOURCE_DIR}/tests/expressive)
    set_tests_properties(settings-controls-expressive PROPERTIES ENVIRONMENT "VELA_TEST_THEME=expressive")
    set_tests_properties(settings-controls-expressive-no-effects PROPERTIES
        ENVIRONMENT "VELA_TEST_THEME=expressive;VELA_TEST_ANIMATION_EFFECTS=no")
    set_tests_properties(settings-controls-expressive settings-controls-expressive-no-effects PROPERTIES TIMEOUT 60)
    # The expressive controls alone.
    add_test(NAME settings-controls-expressive-controls COMMAND vela-settings-test -input ${CMAKE_CURRENT_SOURCE_DIR}/tests/expressive)
    set_tests_properties(settings-controls-expressive-controls PROPERTIES TIMEOUT 60 ENVIRONMENT "VELA_TEST_THEME=controls")
endif()

# Preferences on a private vela-shell.conf: Personalization's choices.
if(VELA_BUILD_TOOLS)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Test)
    qt_add_executable(vela-preferences-test tests/preferences_test.cpp
        src/preferences.cpp src/preferences.h src/keyboardoptions.cpp src/keyboardoptions.h
        ${PROJECT_SOURCE_DIR}/compositor/src/color.c
        ${PROJECT_SOURCE_DIR}/compositor/src/legacy_names.c)
    target_include_directories(vela-preferences-test PRIVATE ${PROJECT_SOURCE_DIR}/common/tests ${PROJECT_SOURCE_DIR}/common/src src ${SHELL_SRC} ${PROJECT_SOURCE_DIR}/compositor/src)
    target_compile_options(vela-preferences-test PRIVATE -Wall -Wextra)
    target_compile_definitions(vela-preferences-test PRIVATE SETTINGS_QML_DIR="${CMAKE_CURRENT_SOURCE_DIR}/qml")
    target_link_libraries(vela-preferences-test PRIVATE vela-theme-tokens vela-process vela-controls vela-controlsplugin
        Qt6::DBus Qt6::Gui Qt6::Network Qt6::Quick Qt6::Test)
    # KDE's change signals (icons, fonts, cursor) on a bus of its own, never
    # to the apps of the session running the tests.
    find_program(DBUS_RUN_SESSION_EXECUTABLE dbus-run-session)
    # Without dbus-run-session: no bus at all, and the D-Bus parts skipped.
    if(DBUS_RUN_SESSION_EXECUTABLE)
        add_test(NAME settings-preferences
            COMMAND ${DBUS_RUN_SESSION_EXECUTABLE} -- $<TARGET_FILE:vela-preferences-test>)
        set_tests_properties(settings-preferences PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    else()
        add_test(NAME settings-preferences COMMAND vela-preferences-test)
        set_tests_properties(settings-preferences PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen;DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent")
    endif()

    # Custom shortcuts: recording, refusals, the file (docs/keyboard.md §9).
    qt_add_executable(vela-customshortcuts-test tests/customshortcuts_test.cpp src/customshortcuts.cpp
        src/customshortcuts.h)
    target_include_directories(vela-customshortcuts-test PRIVATE src)
    target_compile_options(vela-customshortcuts-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-customshortcuts-test PRIVATE vela-shortcuts vela-settings-inhibit
        Qt6::Gui Qt6::Test)
    add_test(NAME settings-customshortcuts COMMAND vela-customshortcuts-test)
    # Check the recorder independently while Vela.Controls still needs the window bridge.
    add_test(NAME settings-customshortcuts-imports
        COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/scripts/check-qt-imports.py
            --nm ${CMAKE_NM} $<TARGET_FILE:vela-customshortcuts-test>)

    # Settings > About's reading of the system files and of lspci.
    qt_add_executable(vela-systeminfo-test tests/systeminfo_test.cpp src/systeminfo.h)
    target_include_directories(vela-systeminfo-test PRIVATE src)
    target_compile_options(vela-systeminfo-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-systeminfo-test PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME settings-systeminfo COMMAND vela-systeminfo-test)

    # The keyboard layouts and where the layout in use comes from.
    qt_add_executable(vela-keyboardlayouts-test tests/keyboardlayouts_test.cpp src/keyboardlayouts.cpp src/keyboardlayouts.h
        src/keyboardoptions.cpp src/keyboardoptions.h)
    target_include_directories(vela-keyboardlayouts-test PRIVATE src)
    target_compile_options(vela-keyboardlayouts-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-keyboardlayouts-test PRIVATE Qt6::Core Qt6::Test PkgConfig::XKBREGISTRY)
    target_compile_definitions(vela-keyboardlayouts-test PRIVATE KEYBOARD_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/keyboard")
    add_test(NAME settings-keyboardlayouts COMMAND vela-keyboardlayouts-test)
    # Keyboard > Typing's keys over the XKB options.
    qt_add_executable(vela-keyboardoptions-test tests/keyboardoptions_test.cpp src/keyboardoptions.cpp src/keyboardoptions.h)
    target_include_directories(vela-keyboardoptions-test PRIVATE src)
    target_compile_options(vela-keyboardoptions-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-keyboardoptions-test PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME settings-keyboardoptions COMMAND vela-keyboardoptions-test)
    # Trying a layout: its keymap, drawing and typing (system XKB data).
    qt_add_executable(vela-keyboardpreview-test tests/keyboardpreview_test.cpp src/keyboardpreview.cpp src/keyboardpreview.h)
    target_include_directories(vela-keyboardpreview-test PRIVATE src)
    target_compile_options(vela-keyboardpreview-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-keyboardpreview-test PRIVATE Qt6::Gui Qt6::Test PkgConfig::XKBCOMMON)
    add_test(NAME settings-keyboardpreview COMMAND vela-keyboardpreview-test)
    set_tests_properties(settings-keyboardpreview PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    # The notification area's icons, from a fake watcher on a private bus.
    find_program(DBUS_RUN_SESSION_EXECUTABLE dbus-run-session)
    if(DBUS_RUN_SESSION_EXECUTABLE)
        qt_add_executable(vela-trayicons-test tests/trayicons_test.cpp src/trayicons.cpp src/trayicons.h
            ${PROJECT_SOURCE_DIR}/common/tests/sniproperties.h)
        target_include_directories(vela-trayicons-test PRIVATE src ${PROJECT_SOURCE_DIR}/common/tests)
        target_compile_options(vela-trayicons-test PRIVATE -Wall -Wextra)
        target_link_libraries(vela-trayicons-test PRIVATE Qt6::DBus Qt6::Test)
        add_test(NAME settings-trayicons COMMAND ${DBUS_RUN_SESSION_EXECUTABLE} -- $<TARGET_FILE:vela-trayicons-test>)
        set_tests_properties(settings-trayicons PROPERTIES TIMEOUT 30)

        # Startup-sensitive backends: async D-Bus, deferred GPU probe and lazy loading.
        qt_add_executable(vela-startup-backends-test tests/startup_backends_test.cpp
            src/about.cpp src/about.h src/systeminfo.h
            src/datetime.cpp src/datetime.h
            src/trayicons.cpp src/trayicons.h
            ${SHELL_SRC}/appmodel.cpp ${SHELL_SRC}/appmodel.h
            ${SHELL_SRC}/appsearch.cpp ${SHELL_SRC}/appsearch.h
            ${SHELL_SRC}/appusage.cpp ${SHELL_SRC}/appusage.h
            ${SHELL_SRC}/knownapps.cpp ${SHELL_SRC}/knownapps.h
            ${SHELL_SRC}/desktopexec.h)
        target_include_directories(vela-startup-backends-test PRIVATE src ${SHELL_SRC})
        target_compile_definitions(vela-startup-backends-test PRIVATE VELA_VERSION="${PROJECT_VERSION}")
        target_compile_options(vela-startup-backends-test PRIVATE -Wall -Wextra)
        target_link_libraries(vela-startup-backends-test PRIVATE vela-process Qt6::DBus Qt6::Gui Qt6::Qml Qt6::Test)
        add_test(NAME settings-startup-backends
            COMMAND ${DBUS_RUN_SESSION_EXECUTABLE} -- $<TARGET_FILE:vela-startup-backends-test>)
        set_tests_properties(settings-startup-backends PROPERTIES TIMEOUT 30)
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
    add_test(NAME settings-displays COMMAND vela-displays-test $<TARGET_FILE:vela-display-test-server>)
    set_tests_properties(settings-displays PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
endif()
