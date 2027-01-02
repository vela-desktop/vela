# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

find_package(Qt6 6.5 REQUIRED COMPONENTS DBus Gui Network Qml Quick QuickControls2 Svg WaylandClient)
find_package(LayerShellQt REQUIRED)

qt_standard_project_setup(REQUIRES 6.5)
add_subdirectory(portal)

# The notification body sanitizer and image-data decoder: Qt Core and Gui
# only, linked by the notification server (fuzz/fuzz_notifications.cpp rebuilds it with libFuzzer's flags).
add_library(vela-notification-parse STATIC src/notification_parse.cpp src/notification_parse.h)
target_include_directories(vela-notification-parse PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(vela-notification-parse PRIVATE -Wall -Wextra)
target_link_libraries(vela-notification-parse PUBLIC Qt6::Core Qt6::Gui)

# Compile the models and their Qt meta-objects once for the applications and tests.
add_library(vela-apps STATIC
    src/appmodel.cpp src/appmodel.h
    src/appsearch.cpp src/appsearch.h src/appsearchfields.h
    src/appusage.cpp src/appusage.h
    src/knownapps.cpp src/knownapps.h)
target_compile_options(vela-apps PRIVATE -Wall -Wextra)
target_link_libraries(vela-apps PUBLIC vela-process)
vela_add_model(vela-notifications notifications vela-notification-parse Qt6::DBus Qt6::Quick)
vela_add_model(vela-system-actions systemactions vela-process Qt6::DBus)
vela_add_model(vela-service-menus servicemenus vela-process)
vela_add_model(vela-network network vela-process Qt6::DBus)

add_library(vela-system-status STATIC src/systemstatus.cpp src/systemstatus.h)
target_include_directories(vela-system-status PUBLIC ${PROJECT_SOURCE_DIR}/common/src)
target_compile_options(vela-system-status PRIVATE -Wall -Wextra)
target_link_libraries(vela-system-status PUBLIC vela-bluetooth-client vela-battery)
vela_add_model(vela-compositor-connection compositorconnection Qt6::Network)
vela_add_model(vela-brightness-model brightness vela-compositor-connection)
vela_add_model(vela-thumbnails filethumbnails Qt6::Quick)
vela_add_model(vela-window-previews windowpreviews Qt6::Quick)

add_library(vela-battery STATIC
    src/batteryalerts.cpp src/batteryalerts.h
    src/powerstate.cpp src/powerstate.h
    src/upowerbatteries.cpp src/upowerbatteries.h)
target_compile_options(vela-battery PRIVATE -Wall -Wextra)
target_link_libraries(vela-battery PUBLIC Qt6::DBus)

add_library(vela-shell-config STATIC src/config.cpp src/config.h)
target_compile_options(vela-shell-config PRIVATE -Wall -Wextra)
target_include_directories(vela-shell-config PRIVATE ${PROJECT_SOURCE_DIR}/common/src)
target_link_libraries(vela-shell-config PUBLIC Qt6::Gui)

vela_add_model(vela-calculator calculator Qt6::Core)
vela_add_model(vela-shell-controller shellcontroller vela-color Qt6::Gui Qt6::DBus Qt6::Network LayerShellQt::Interface)
vela_add_model(vela-transfer-monitor transfermonitor Qt6::DBus)
vela_add_model(vela-launcher-entry launcherentry Qt6::DBus)
vela_add_model(vela-taskbar-model taskbarmodel vela-launcher-entry vela-apps vela-shell-config vela-toplevels Qt6::Network)
vela_add_model(vela-tray tray Qt6::DBus Qt6::Quick)
vela_add_model(vela-media-keys mediakeys Qt6::DBus)
vela_add_model(vela-sleep-guard sleepguard Qt6::DBus vela-compositor-connection)
vela_add_model(vela-power-policy powerpolicy Qt6::Core)
vela_add_model(vela-power-controller powercontroller vela-power-policy vela-sleep-guard
    vela-battery vela-sandbox vela-portal-probe)
vela_add_model(vela-file-actions fileactions vela-removal vela-process Qt6::Gui)
vela_add_model(vela-file-properties fileproperties vela-removal vela-dates Qt6::Gui)
vela_add_model(vela-battery-notices batterynotices vela-notifications vela-battery)
vela_add_model(vela-search-results searchresults vela-apps vela-calculator vela-settings-catalog)
vela_add_model(vela-desktop-model desktopmodel vela-apps vela-system-actions vela-removal Qt6::Gui Qt6::Network)
vela_add_model(vela-crash-notices crashnotices vela-notifications)
vela_add_model(vela-screen-sharing screensharing Qt6::Gui vela-compositor-connection)
vela_add_model(vela-accessibility accessibility Qt6::DBus Qt6::Gui Qt6::Network)
vela_add_model(vela-sound-keys soundkeys vela-audio)
vela_add_model(vela-bluetooth-prompts bluetoothprompts vela-notifications vela-bluetooth-client)
vela_add_model(vela-update-notices updatenotices vela-notifications vela-updates-client)
target_include_directories(vela-shell-controller PRIVATE ${PROJECT_SOURCE_DIR}/common/src)
target_sources(vela-taskbar-model PRIVATE src/workspaces.cpp src/workspaces.h)
target_sources(vela-notifications PRIVATE src/notificationstack.cpp src/notificationstack.h)

set(vela_shell_models
    vela-shell-controller vela-transfer-monitor vela-launcher-entry vela-taskbar-model
    vela-tray vela-media-keys vela-sleep-guard vela-battery-notices vela-search-results
    vela-power-controller vela-portal-probe vela-file-actions vela-file-properties
    vela-desktop-model vela-crash-notices vela-screen-sharing vela-accessibility
    vela-sound-keys vela-bluetooth-prompts vela-update-notices)

qt_add_executable(vela-shell
    src/main.cpp
    src/audioapps.h
    src/batterysettings.h
    src/desktopexec.h
    src/mimeapps.h
    src/compositorsocket.h
    src/snip.cpp
    src/snip.h
    src/shortcutrunner.cpp
    src/shortcutrunner.h
    src/jumplists.cpp
    src/jumplists.h
    src/links.h
    src/listdiff.h
    src/asyncprocess.h
    src/velatool.h
    src/wallpaperprovider.h
    src/wallpapercolor.h
    src/screenwindows.cpp
    src/screenwindows.h
    src/windowcapture.cpp
    src/windowcapture.h)

# The default wallpaper, inside the executable:
# ":/vela/images/vela_splash_169.svg".
qt_add_resources(vela-shell "images"
    PREFIX "/vela"
    BASE ${PROJECT_SOURCE_DIR}
    FILES ${PROJECT_SOURCE_DIR}/images/vela_splash_169.svg)

# The shell and its fixtures share protocol bindings. Neither fixture
# needs to wait for the full shell to link.
add_library(vela-toplevels STATIC src/foreigntoplevels.cpp src/foreigntoplevels.h)
target_compile_options(vela-toplevels PRIVATE -Wall -Wextra)
target_include_directories(vela-toplevels PUBLIC ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(vela-toplevels PUBLIC Qt6::WaylandClient vela-surface-discovery)
if(Qt6_VERSION VERSION_GREATER_EQUAL 6.12)
    set(protocol_visibility PUBLIC_CODE) # Preserve the pre-QTP0006 scanner mode.
endif()
qt_generate_wayland_protocol_client_sources(vela-toplevels ${protocol_visibility}
    FILES ${PROJECT_SOURCE_DIR}/protocols/wlr-foreign-toplevel-management-unstable-v1.xml
          ${PROJECT_SOURCE_DIR}/protocols/vela-toplevel-identifier-v1.xml)

vela_add_model(vela-window-icons windowicons Qt6::WaylandClient Qt6::Quick vela-kdeconfig)
target_include_directories(vela-window-icons PUBLIC ${CMAKE_CURRENT_BINARY_DIR} ${PROJECT_SOURCE_DIR}/common/src)
qt_generate_wayland_protocol_client_sources(vela-window-icons ${protocol_visibility}
    FILES ${PROJECT_SOURCE_DIR}/protocols/vela-toplevel-icon-v1.xml)

# The clipboard uses ext-data-control directly on Qt's Wayland connection.
find_package(PkgConfig REQUIRED)
pkg_check_modules(SHELL_WAYLAND_PROTOCOLS REQUIRED wayland-protocols>=1.37)
pkg_get_variable(SHELL_WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)

# A clicked notification's app comes to the front (src/notificationactivation.h).
vela_add_model(vela-notification-activation notificationactivation
    Qt6::WaylandClient PRIVATE Qt6::DBus Qt6::Network vela-surface-discovery)
target_include_directories(vela-notification-activation PUBLIC ${CMAKE_CURRENT_BINARY_DIR})
qt_generate_wayland_protocol_client_sources(vela-notification-activation ${protocol_visibility}
    FILES ${SHELL_WAYLAND_PROTOCOLS_DIR}/staging/xdg-activation/xdg-activation-v1.xml)

pkg_check_modules(SHELL_WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
find_program(WAYLAND_SCANNER NAMES wayland-scanner REQUIRED)
vela_add_model(vela-clipboard clipboard Qt6::Quick PRIVATE Qt6::DBus PkgConfig::SHELL_WAYLAND_CLIENT)
set(SHELL_GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/protocols)
file(MAKE_DIRECTORY ${SHELL_GENERATED_DIR})
foreach(name
        ext-data-control/ext-data-control-v1)
    get_filename_component(base ${name} NAME)
    set(xml ${SHELL_WAYLAND_PROTOCOLS_DIR}/staging/${name}.xml)
    set(header ${SHELL_GENERATED_DIR}/${base}-client-protocol.h)
    set(code ${SHELL_GENERATED_DIR}/${base}-protocol.c)
    add_custom_command(
        OUTPUT ${header} ${code}
        COMMAND ${WAYLAND_SCANNER} client-header ${xml} ${header}
        COMMAND ${WAYLAND_SCANNER} private-code ${xml} ${code}
        DEPENDS ${xml}
        COMMENT "Generating the ${base} client")
    target_sources(vela-clipboard PRIVATE ${header} ${code})
endforeach()
target_include_directories(vela-clipboard PRIVATE ${SHELL_GENERATED_DIR})

set(VELA_QML_FILES
    qml/WindowIcon.qml
    qml/WindowPreviews.qml
    qml/WindowThumbnail.qml
    qml/Taskbar.qml
    qml/TaskbarArea.qml
    qml/TaskbarButton.qml
    qml/TaskbarApps.qml
    qml/StartMenu.qml
    qml/StartFooter.qml
    qml/GlassEdge.qml
    qml/startkeys.js
    qml/AppTile.qml
    qml/ResultRow.qml
    qml/AppRow.qml
    qml/Alphabet.qml
    qml/Switcher.qml
    qml/Wallpaper.qml
    qml/NotificationPopups.qml
    qml/NotificationToast.qml
    qml/Menus.qml
    qml/Styles.qml
    qml/ContextMenu.qml
    qml/MenuTextField.qml
    qml/MenuTextBox.qml
    qml/TextMenu.qml
    qml/ConfirmDialog.qml
    qml/BluetoothDialog.qml
    qml/BluetoothDevices.qml
    qml/SourceChooser.qml
    qml/DialogWindow.qml
    qml/PropertiesWindow.qml
    qml/PropertiesDialog.qml
    qml/CheckBox.qml
    qml/QuickSettings.qml
    qml/WifiDraft.qml
    qml/WifiKey.qml
    qml/QuickToggle.qml
    qml/QsTile.qml
    qml/QuickSettingsTile.qml
    qml/NotificationCenter.qml
    qml/SmallButton.qml
    qml/NotificationList.qml
    qml/FullPanel.qml
    qml/TaskView.qml
    qml/DesktopActions.qml
    qml/CapsLockOsd.qml
    qml/DesktopOsd.qml
    qml/VolumeOsd.qml
    qml/SnapLayouts.qml
    qml/SnapAssist.qml
    qml/TaskbarPreview.qml
    qml/TrayIcon.qml
    qml/TrayOverflow.qml
    qml/TaskbarTooltip.qml
    qml/FileDialogsWindow.qml
    qml/FileDialogs.qml
    qml/ClipboardPanel.qml
    qml/ClipboardList.qml
    qml/SnipOverlay.qml
    qml/ShadowRoom.qml)

# The files are in qml/ for tidiness, but in the module they must be at the
# root: so they see each other without imports.
foreach(file IN LISTS VELA_QML_FILES)
    get_filename_component(name ${file} NAME)
    set_source_files_properties(${file} PROPERTIES QT_RESOURCE_ALIAS ${name})
endforeach()
set_source_files_properties(qml/Menus.qml qml/Styles.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)

qt_add_qml_module(vela-shell
    URI Vela.Shell
    VERSION 1.0
    # Where Vela.Controls and Vela.Bluetooth.Ui are built, for qmllint.
    IMPORT_PATH ${PROJECT_BINARY_DIR}/common ${PROJECT_BINARY_DIR}/common/bluetooth
    QML_FILES ${VELA_QML_FILES})

target_compile_options(vela-shell PRIVATE -Wall -Wextra)
target_link_libraries(vela-shell PRIVATE
    vela-window-icons vela-window-previews
    ${vela_shell_models}
    vela-apps vela-notifications vela-system-actions vela-service-menus
    vela-network vela-system-status vela-brightness-model vela-thumbnails
    vela-battery vela-shell-config vela-calculator vela-toplevels vela-clipboard vela-power-policy vela-sandbox
    vela-notification-activation vela-alloc
    vela-settings-catalog # Settings' pages (common/src/settingscatalog.h)
    vela-touchscreen
    vela-shortcuts # custom shortcuts' file (common/shortcuts/custom.h)
    Qt6::DBus
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    Qt6::Svg
    Qt6::WaylandClient
    PkgConfig::SHELL_WAYLAND_CLIENT
    vela-surface-discovery # the taskbar's wl_surface (see foreigntoplevels.cpp)
    LayerShellQt::Interface
    vela-controls # Theme, Button, Style, Effects (common/)
    vela-controlsplugin
    vela-capture
    vela-audio # the sound (common/audio, docs/audio.md)
    vela-bluetooth-client # Bluetooth (common/bluetooth, docs/bluetooth.md)
    vela-bluetooth-uiplugin
    vela-updates-client) # update notifications (common/updates, docs/updates.md)

install(TARGETS vela-shell RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
configure_file(vela-shell.desktop.in vela-shell.desktop @ONLY)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/vela-shell.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)

# The tests (ctest): the Exec key of .desktop files, default apps, the
# volume's steps and the animation effects switch Style reads.
if(VELA_BUILD_TOOLS)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Test)
    qt_add_executable(vela-shell-controller-test tests/shellcontroller_test.cpp)
    target_include_directories(vela-shell-controller-test PRIVATE src ${PROJECT_SOURCE_DIR}/common/src)
    target_compile_options(vela-shell-controller-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-shell-controller-test PRIVATE vela-shell-controller Qt6::Test)
    vela_add_qt_test(NAME shell-controller COMMAND vela-shell-controller-test PRIVATE_DBUS TIMEOUT 15)
    qt_add_executable(vela-transfer-monitor-test
        tests/transfers.cpp)
    target_include_directories(vela-transfer-monitor-test PRIVATE src)
    target_compile_options(vela-transfer-monitor-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-transfer-monitor-test PRIVATE vela-transfer-monitor Qt6::Test)
    vela_add_qt_test(NAME shell-transfers COMMAND vela-transfer-monitor-test PRIVATE_DBUS)

    find_program(DBUS_RUN_SESSION_EXECUTABLE dbus-run-session)
    if(DBUS_RUN_SESSION_EXECUTABLE)
        qt_add_executable(vela-launcherentry-test tests/launcherentry_test.cpp)
        target_include_directories(vela-launcherentry-test PRIVATE src)
        target_compile_options(vela-launcherentry-test PRIVATE -Wall -Wextra)
        target_link_libraries(vela-launcherentry-test PRIVATE vela-launcher-entry Qt6::Test)
        vela_add_qt_test(NAME shell-launcherentry COMMAND vela-launcherentry-test REQUIRE_PRIVATE_DBUS)

        # The notification area: the shell's watcher and fake apps' icons.
        qt_add_executable(vela-tray-test tests/tray_test.cpp
            ${PROJECT_SOURCE_DIR}/common/tests/sniproperties.h)
        target_include_directories(vela-tray-test PRIVATE src ${PROJECT_SOURCE_DIR}/common/tests)
        target_compile_options(vela-tray-test PRIVATE -Wall -Wextra)
        target_link_libraries(vela-tray-test PRIVATE vela-tray Qt6::Test)
        vela_add_qt_test(NAME shell-tray COMMAND vela-tray-test REQUIRE_PRIVATE_DBUS ISOLATE_XDG TIMEOUT 30)

        # The media keys and fake players.
        qt_add_executable(vela-media-keys-test tests/mediakeys_test.cpp)
        target_include_directories(vela-media-keys-test PRIVATE src)
        target_compile_options(vela-media-keys-test PRIVATE -Wall -Wextra)
        target_link_libraries(vela-media-keys-test PRIVATE vela-media-keys Qt6::Test)
        vela_add_qt_test(NAME shell-media-keys COMMAND vela-media-keys-test REQUIRE_PRIVATE_DBUS TIMEOUT 30)

        # Lock before sleep (docs/start-menu.md §7.1), a fake logind on the
        # private bus and a fake compositor socket.
        qt_add_executable(vela-sleepguard-test tests/sleepguard_test.cpp
            src/compositorsocket.h)
        target_include_directories(vela-sleepguard-test PRIVATE src)
        target_compile_options(vela-sleepguard-test PRIVATE -Wall -Wextra)
        target_link_libraries(vela-sleepguard-test PRIVATE vela-sleep-guard Qt6::Test)
        vela_add_qt_test(NAME shell-sleepguard COMMAND vela-sleepguard-test REQUIRE_PRIVATE_DBUS TIMEOUT 60)
    endif()

    qt_add_executable(vela-power-controller-test tests/powercontroller_test.cpp)
    target_include_directories(vela-power-controller-test PRIVATE src)
    target_link_libraries(vela-power-controller-test PRIVATE vela-power-controller Qt6::Test)
    vela_add_qt_test(NAME shell-power-controller COMMAND vela-power-controller-test REQUIRE_PRIVATE_DBUS
        ISOLATE_XDG TIMEOUT 60 ENVIRONMENT "WAYLAND_DISPLAY=wayland-update-test")

    qt_add_executable(vela-power-policy-test tests/powerpolicy_test.cpp)
    target_include_directories(vela-power-policy-test PRIVATE src ../settings/src)
    target_link_libraries(vela-power-policy-test PRIVATE vela-power-panel Qt6::Test)
    vela_add_qt_test(NAME shell-power-policy COMMAND vela-power-policy-test ISOLATE_XDG)

    # Battery notifications (docs/battery-notifications.md §9): the policy
    # and UPower's properties read into it, with no D-Bus...
    qt_add_executable(vela-battery-alerts-test tests/batteryalerts.cpp)
    target_include_directories(vela-battery-alerts-test PRIVATE src)
    target_compile_options(vela-battery-alerts-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-battery-alerts-test PRIVATE vela-battery Qt6::Test)
    vela_add_qt_test(NAME shell-battery-alerts COMMAND vela-battery-alerts-test)
    # ...and all of it against a fake UPower on a private bus, down to the
    # notifications shown.
    qt_add_executable(vela-battery-notices-test tests/batterynotices.cpp)
    target_include_directories(vela-battery-notices-test PRIVATE src)
    target_compile_options(vela-battery-notices-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-battery-notices-test PRIVATE vela-battery-notices Qt6::Test)
    vela_add_qt_test(NAME shell-battery-notices COMMAND vela-battery-notices-test ISOLATE_XDG TIMEOUT 120)

    # Run the same ELF/AppImage classification used by desktop and Vela Files.
    qt_add_executable(vela-executable-file-test tests/executablefile.cpp ${PROJECT_SOURCE_DIR}/common/executablefile.h)
    target_compile_options(vela-executable-file-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-executable-file-test PRIVATE Qt6::Core Qt6::Test)
    vela_add_qt_test(NAME shell-executable-file COMMAND vela-executable-file-test)

    qt_add_executable(vela-appsearch-test tests/appsearch.cpp src/desktopexec.h)
    target_include_directories(vela-appsearch-test PRIVATE src ${PROJECT_SOURCE_DIR}/common/tests)
    target_compile_options(vela-appsearch-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-appsearch-test PRIVATE vela-apps Qt6::Test)
    vela_add_qt_test(NAME shell-appsearch COMMAND vela-appsearch-test)

    qt_add_executable(vela-appusage-test tests/appusage.cpp)
    target_include_directories(vela-appusage-test PRIVATE src)
    target_compile_options(vela-appusage-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-appusage-test PRIVATE vela-apps Qt6::Test)
    vela_add_qt_test(NAME shell-appusage COMMAND vela-appusage-test)

    qt_add_executable(vela-knownapps-test tests/knownapps.cpp)
    target_include_directories(vela-knownapps-test PRIVATE src)
    target_compile_options(vela-knownapps-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-knownapps-test PRIVATE vela-apps Qt6::Test)
    vela_add_qt_test(NAME shell-knownapps COMMAND vela-knownapps-test)

    qt_add_executable(vela-searchresults-test tests/searchresults.cpp
        src/desktopexec.h src/listdiff.h src/mimeapps.h)
    target_include_directories(vela-searchresults-test PRIVATE src)
    target_compile_options(vela-searchresults-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-searchresults-test PRIVATE vela-search-results Qt6::Test)
    # QProcess::startDetached forks a helper that exits with the test's live
    # Qt connections. Check the owning process after its destructors run.
    vela_add_qt_test(NAME shell-searchresults COMMAND vela-searchresults-test
        ENVIRONMENT_MODIFICATION "VALGRIND_OPTS=string_append: --child-silent-after-fork=yes")

    qt_add_executable(vela-calculator-test tests/calculator.cpp)
    target_include_directories(vela-calculator-test PRIVATE src)
    target_compile_options(vela-calculator-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-calculator-test PRIVATE vela-calculator Qt6::Test)
    vela_add_qt_test(NAME shell-calculator COMMAND vela-calculator-test)

    qt_add_executable(vela-appmodel-start-test tests/appmodel_start.cpp
        src/desktopexec.h src/listdiff.h src/mimeapps.h)
    target_include_directories(vela-appmodel-start-test PRIVATE src)
    target_compile_options(vela-appmodel-start-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-appmodel-start-test PRIVATE vela-apps Qt6::Test)
    vela_add_qt_test(NAME shell-appmodel-start COMMAND vela-appmodel-start-test)

    # "Open with", on file types and apps of the test's own.
    qt_add_executable(vela-open-with-test tests/open_with.cpp
        src/desktopexec.h src/listdiff.h src/mimeapps.h)
    target_include_directories(vela-open-with-test PRIVATE src)
    target_compile_options(vela-open-with-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-open-with-test PRIVATE vela-apps Qt6::Test)
    vela_add_qt_test(NAME shell-open-with COMMAND vela-open-with-test)

    qt_add_executable(vela-window-previews-test tests/windowpreviews_test.cpp)
    target_include_directories(vela-window-previews-test PRIVATE src)
    target_compile_definitions(vela-window-previews-test PRIVATE PREVIEW_QML_DIR="${CMAKE_CURRENT_SOURCE_DIR}/qml")
    target_compile_options(vela-window-previews-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-window-previews-test PRIVATE vela-window-previews Qt6::Test)
    vela_add_qt_test(NAME shell-window-previews COMMAND vela-window-previews-test)

    qt_add_executable(vela-listdiff-test tests/listdiff.cpp src/listdiff.h)
    target_include_directories(vela-listdiff-test PRIVATE src)
    target_compile_options(vela-listdiff-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-listdiff-test PRIVATE Qt6::Core Qt6::Test)
    vela_add_qt_test(NAME shell-listdiff COMMAND vela-listdiff-test)

    qt_add_executable(vela-desktopexec-test tests/desktopexec.cpp src/desktopexec.h)
    target_include_directories(vela-desktopexec-test PRIVATE src)
    target_compile_options(vela-desktopexec-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-desktopexec-test PRIVATE Qt6::Core Qt6::Test)
    vela_add_qt_test(NAME shell-exec-desktop COMMAND vela-desktopexec-test)

    qt_add_executable(vela-servicemenus-test tests/servicemenus.cpp)
    target_include_directories(vela-servicemenus-test PRIVATE src)
    target_compile_options(vela-servicemenus-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-servicemenus-test PRIVATE vela-service-menus Qt6::Test)
    vela_add_qt_test(NAME shell-service-menus COMMAND vela-servicemenus-test TIMEOUT 15)

    qt_add_executable(vela-desktop-clipboard-test tests/desktopclipboard.cpp)
    target_include_directories(vela-desktop-clipboard-test PRIVATE src)
    target_compile_options(vela-desktop-clipboard-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-desktop-clipboard-test PRIVATE vela-desktop-model vela-file-properties Qt6::Test)
    target_link_options(vela-desktop-clipboard-test PRIVATE "LINKER:--wrap=statx" "LINKER:--wrap=chmod")
    add_test(NAME shell-desktop-clipboard COMMAND vela-desktop-clipboard-test)
    set_tests_properties(shell-desktop-clipboard PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 15)

    qt_add_executable(vela-mimeapps-test tests/mimeapps.cpp src/mimeapps.h)
    target_include_directories(vela-mimeapps-test PRIVATE src)
    target_compile_options(vela-mimeapps-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-mimeapps-test PRIVATE Qt6::Core Qt6::Test)
    vela_add_qt_test(NAME shell-mimeapps COMMAND vela-mimeapps-test)

    qt_add_executable(vela-uninstall-test tests/uninstall.cpp)
    target_include_directories(vela-uninstall-test PRIVATE src)
    target_compile_options(vela-uninstall-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-uninstall-test PRIVATE vela-system-actions Qt6::Test)
    vela_add_qt_test(NAME shell-uninstall COMMAND vela-uninstall-test ISOLATE_XDG)

    qt_add_executable(vela-themefile-test tests/themefile.cpp)
    target_include_directories(vela-themefile-test PRIVATE src ${PROJECT_SOURCE_DIR}/common/src)
    target_compile_definitions(vela-themefile-test PRIVATE
        THEMES_DIR="${PROJECT_SOURCE_DIR}/themes"
        THEME_QML="${PROJECT_SOURCE_DIR}/common/controls/Theme.qml"
        STYLES_QML="${PROJECT_SOURCE_DIR}/shell/qml/Styles.qml"
        WINDOW_MATERIAL_H="${PROJECT_SOURCE_DIR}/common/src/windowmaterial.h"
        THEMEFILE_CPP="${PROJECT_SOURCE_DIR}/common/src/themefile.cpp")
    target_compile_options(vela-themefile-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-themefile-test PRIVATE vela-themefile vela-theme-tokens Qt6::Core Qt6::Gui Qt6::Test)
    vela_add_qt_test(NAME shell-themefile COMMAND vela-themefile-test)

    # The shell's own pieces (tests/tst_*.qml) under Qt Quick Test, with fakes
    # of what its windows find in their context (Vela.Bluetooth, Shell,
    # BluetoothPrompts), with animation effects on and off.
    find_package(Qt6 6.5 REQUIRED COMPONENTS QuickTest)
    qt_add_executable(vela-shell-test tests/shell_test.cpp)
    target_compile_definitions(vela-shell-test PRIVATE QUICK_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests"
        FAKE_BLUETOOTH="${PROJECT_SOURCE_DIR}/common/bluetooth/tests/FakeBluetooth.qml")
    target_compile_options(vela-shell-test PRIVATE -Wall -Wextra)
    target_include_directories(vela-shell-test PRIVATE ${PROJECT_SOURCE_DIR}/common/tests)
    target_link_libraries(vela-shell-test PRIVATE vela-accessible-probe vela-controls vela-controlsplugin vela-bluetooth-uiplugin Qt6::QuickTest)
    # This suite waits for real animations and press-and-hold gestures.
    # It already took 58 s under ASan before the extra dialog cases.
    vela_add_qt_test(NAME shell-controls COMMAND vela-shell-test TIMEOUT 90)
    vela_add_qt_test(NAME shell-controls-no-effects COMMAND vela-shell-test TIMEOUT 60
        ENVIRONMENT "VELA_TEST_ANIMATION_EFFECTS=no")
    # Under a theme of expressive controls and motion (common/tests/quicktest.h,
    # VELA_TEST_THEME), on tests/expressive/ only.
    vela_add_qt_test(NAME shell-controls-expressive
        COMMAND vela-shell-test -input ${CMAKE_CURRENT_SOURCE_DIR}/tests/expressive
        TIMEOUT 60 ENVIRONMENT "VELA_TEST_THEME=expressive")
    vela_add_qt_test(NAME shell-controls-expressive-no-effects
        COMMAND vela-shell-test -input ${CMAKE_CURRENT_SOURCE_DIR}/tests/expressive
        TIMEOUT 60 ENVIRONMENT "VELA_TEST_THEME=expressive" "VELA_TEST_ANIMATION_EFFECTS=no")
    # Each expressive piece alone inside the default theme (VELA_TEST_THEME=
    # shell, controls): the mixed combinations; motion and color alone are
    # the controls suite's (common/CMakeLists.txt).
    foreach(piece shell controls)
        vela_add_qt_test(NAME shell-controls-expressive-${piece}
            COMMAND vela-shell-test -input ${CMAKE_CURRENT_SOURCE_DIR}/tests/expressive
            TIMEOUT 60 ENVIRONMENT "VELA_TEST_THEME=${piece}")
    endforeach()

    # Exercise the real taskbar layout and pointer targets with private services.
    qt_add_executable(vela-taskbar-test tests/taskbar_test.cpp)
    target_compile_definitions(vela-taskbar-test PRIVATE QUICK_TEST_SOURCE_DIR="${PROJECT_SOURCE_DIR}/tests/taskbar"
        SHELL_STYLE_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/qml/Styles.qml")
    target_compile_options(vela-taskbar-test PRIVATE -Wall -Wextra)
    target_include_directories(vela-taskbar-test PRIVATE ${PROJECT_SOURCE_DIR}/common/tests src)
    target_link_libraries(vela-taskbar-test PRIVATE vela-accessible-probe vela-shell-config vela-controls vela-controlsplugin
        vela-window-icons vela-tray Qt6::QuickTest)
    # Compile the production pieces unchanged, with private Styles and Menus
    # singletons in their module (directory imports cannot resolve singletons).
    set(taskbar_fakes ${PROJECT_SOURCE_DIR}/tests/taskbar/Styles.qml ${PROJECT_SOURCE_DIR}/tests/taskbar/Menus.qml)
    foreach(file IN LISTS taskbar_fakes)
        get_filename_component(name ${file} NAME)
        set_source_files_properties(${file} PROPERTIES QT_RESOURCE_ALIAS ${name} QT_QML_SINGLETON_TYPE TRUE)
    endforeach()
    qt_add_qml_module(vela-taskbar-test URI Vela.Taskbar.Test VERSION 1.0
        IMPORT_PATH ${PROJECT_BINARY_DIR}/common
        QML_FILES qml/Taskbar.qml qml/TaskbarArea.qml qml/TaskbarApps.qml qml/TaskbarButton.qml
        qml/TrayIcon.qml qml/TrayOverflow.qml
        qml/TaskbarTooltip.qml qml/NotificationCenter.qml qml/NotificationList.qml qml/SmallButton.qml qml/ShadowRoom.qml
        qml/FullPanel.qml qml/SnapAssist.qml qml/WindowIcon.qml qml/WindowPreviews.qml qml/WindowThumbnail.qml ${taskbar_fakes})
    vela_add_qt_test(NAME shell-taskbar COMMAND vela-taskbar-test TIMEOUT 60)
    vela_add_qt_test(NAME shell-taskbar-no-effects COMMAND vela-taskbar-test TIMEOUT 60
        ENVIRONMENT "VELA_TEST_ANIMATION_EFFECTS=no")

    # The production taskbar and notification timestamps after real atomic
    # settings writes, independent of acrylic composition and the GPU driver.
    vela_add_qt_test(NAME shell-clock-formats
        COMMAND vela-taskbar-test -input ${PROJECT_SOURCE_DIR}/tests/clock
        TIMEOUT 60 ENVIRONMENT "VELA_TEST_SHELL_CONFIG=real")

    # The taskbar's buttons from windows no compositor backs (ForeignToplevel
    # with no handle), apps in a private home and badges on a private bus.
    if(DBUS_RUN_SESSION_EXECUTABLE)
        qt_add_executable(vela-taskbarmodel-test tests/taskbarmodel_test.cpp
            src/desktopexec.h src/mimeapps.h
            src/batterysettings.h src/clockformat.h src/starticon.h ${PROJECT_SOURCE_DIR}/common/src/defaults.h
            ${PROJECT_SOURCE_DIR}/common/tests/privatehome.h)
        target_include_directories(vela-taskbarmodel-test PRIVATE ${PROJECT_SOURCE_DIR}/common/tests src)
        target_compile_options(vela-taskbarmodel-test PRIVATE -Wall -Wextra)
        target_link_libraries(vela-taskbarmodel-test PRIVATE vela-taskbar-model Qt6::Test)
        vela_add_qt_test(NAME shell-taskbarmodel COMMAND vela-taskbarmodel-test REQUIRE_PRIVATE_DBUS TIMEOUT 60)
    endif()

    # Config on a private vela-shell.conf, rewritten as Settings does.
    qt_add_executable(vela-config-test tests/config_test.cpp
        src/batterysettings.h src/clockformat.h src/starticon.h ${PROJECT_SOURCE_DIR}/common/src/defaults.h)
    target_include_directories(vela-config-test PRIVATE ${PROJECT_SOURCE_DIR}/common/tests ${PROJECT_SOURCE_DIR}/common/src src)
    target_compile_options(vela-config-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-config-test PRIVATE vela-shell-config Qt6::Test)
    vela_add_qt_test(NAME shell-config COMMAND vela-config-test)

    # Clipboard history in a private home, offscreen: no compositor, so the
    # list, its images and the pinned files alone.
    qt_add_executable(vela-clipboard-test tests/clipboard_test.cpp
        ${PROJECT_SOURCE_DIR}/common/tests/privatehome.h)
    target_include_directories(vela-clipboard-test PRIVATE ${PROJECT_SOURCE_DIR}/common/tests src)
    target_compile_options(vela-clipboard-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-clipboard-test PRIVATE vela-clipboard Qt6::DBus Qt6::Test)
    vela_add_qt_test(NAME shell-clipboard COMMAND vela-clipboard-test)

    qt_add_executable(vela-start-icon-test tests/starticon.cpp src/starticon.h)
    target_include_directories(vela-start-icon-test PRIVATE src)
    target_compile_options(vela-start-icon-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-start-icon-test PRIVATE Qt6::Gui Qt6::Test)
    vela_add_qt_test(NAME shell-start-icon COMMAND vela-start-icon-test)

    qt_add_executable(vela-icon-provider-test tests/iconprovider.cpp
        ${PROJECT_SOURCE_DIR}/common/src/breezeicons.h ${PROJECT_SOURCE_DIR}/common/src/iconprovider.h)
    target_include_directories(vela-icon-provider-test PRIVATE src ${PROJECT_SOURCE_DIR}/common/src)
    target_compile_options(vela-icon-provider-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-icon-provider-test PRIVATE vela-window-icons vela-kdeconfig Qt6::Quick Qt6::DBus Qt6::Test)
    vela_add_qt_test(NAME shell-icon-provider COMMAND vela-icon-provider-test)

    qt_add_executable(vela-tool-path-test tests/velatool.cpp src/velatool.h)
    target_include_directories(vela-tool-path-test PRIVATE src)
    target_compile_options(vela-tool-path-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-tool-path-test PRIVATE Qt6::Core Qt6::Test)
    vela_add_qt_test(NAME shell-tool-path COMMAND vela-tool-path-test)

    qt_add_executable(vela-appmodel-watch-test
        tests/appmodel_watch.cpp
        src/desktopexec.h src/mimeapps.h)
    target_include_directories(vela-appmodel-watch-test PRIVATE src)
    target_compile_options(vela-appmodel-watch-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-appmodel-watch-test PRIVATE vela-apps Qt6::Test)
    # Swap the export directory while its first launcher is open.
    target_link_options(vela-appmodel-watch-test PRIVATE "LINKER:--wrap=fstat" "LINKER:--wrap=fstat64")
    vela_add_qt_test(NAME shell-appmodel-watch COMMAND vela-appmodel-watch-test)

    qt_add_executable(vela-private-files-test tests/privatefiles.cpp)
    target_compile_options(vela-private-files-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-private-files-test PRIVATE Qt6::Core Qt6::Test)
    vela_add_qt_test(NAME shell-private-files COMMAND vela-private-files-test)

    qt_add_executable(vela-snipcrop-test tests/snipcrop.cpp src/snipcrop.h)
    target_include_directories(vela-snipcrop-test PRIVATE src)
    target_compile_options(vela-snipcrop-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-snipcrop-test PRIVATE Qt6::Gui Qt6::Test)
    vela_add_qt_test(NAME shell-snipcrop COMMAND vela-snipcrop-test)

    qt_add_executable(vela-volumesteps-test tests/volumesteps.cpp ${PROJECT_SOURCE_DIR}/common/audio/volumesteps.h)
    target_include_directories(vela-volumesteps-test PRIVATE ${PROJECT_SOURCE_DIR}/common/audio)
    target_compile_options(vela-volumesteps-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-volumesteps-test PRIVATE Qt6::Core Qt6::Test)
    vela_add_qt_test(NAME shell-volumesteps COMMAND vela-volumesteps-test)

    qt_add_executable(vela-service-models-test
        tests/service_models.cpp
        src/asyncprocess.h)
    target_include_directories(vela-service-models-test PRIVATE src)
    target_compile_options(vela-service-models-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-service-models-test PRIVATE vela-network vela-file-actions Qt6::Test)
    vela_add_qt_test(NAME shell-service-models COMMAND vela-service-models-test TIMEOUT 90)

    # Switches backed by NetworkManager move at once and come back if the
    # service fails (common/src/requested.h), against a fake on a private bus.
    qt_add_executable(vela-requested-switches-test
        tests/requested_switches.cpp
        ${PROJECT_SOURCE_DIR}/common/src/requested.h)
    target_include_directories(vela-requested-switches-test PRIVATE src ${PROJECT_SOURCE_DIR}/common/src)
    target_compile_options(vela-requested-switches-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-requested-switches-test PRIVATE vela-system-status Qt6::Test)
    vela_add_qt_test(NAME shell-requested-switches COMMAND vela-requested-switches-test TIMEOUT 60)

    # Do not disturb by itself while the screen is shared (docs/screen-sharing.md §7).
    qt_add_executable(vela-notification-silence-test tests/notification_silence.cpp)
    target_include_directories(vela-notification-silence-test PRIVATE ${PROJECT_SOURCE_DIR}/common/tests src)
    target_compile_options(vela-notification-silence-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-notification-silence-test PRIVATE vela-notifications Qt6::Test)
    vela_add_qt_test(NAME shell-notification-silence COMMAND vela-notification-silence-test)

    # Tiles on their way out (src/notificationstack.h).
    qt_add_executable(vela-notification-stack-test tests/notification_stack.cpp)
    target_include_directories(vela-notification-stack-test PRIVATE ${PROJECT_SOURCE_DIR}/common/tests src)
    target_compile_options(vela-notification-stack-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-notification-stack-test PRIVATE vela-notifications Qt6::Test)
    vela_add_qt_test(NAME shell-notification-stack COMMAND vela-notification-stack-test)

    # What a clicked notification's app hears, and in which order.
    qt_add_executable(vela-notification-activation-test tests/notification_activation.cpp)
    target_include_directories(vela-notification-activation-test PRIVATE src)
    target_compile_options(vela-notification-activation-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-notification-activation-test PRIVATE
        vela-notifications vela-notification-activation Qt6::Network Qt6::Test)
    vela_add_qt_test(NAME shell-notification-activation COMMAND vela-notification-activation-test PRIVATE_DBUS
        ENVIRONMENT "QT_NO_XDG_DESKTOP_PORTAL=1") # a portal started on the private bus would outlive the test

    # What a client on the bus can make the shell show and keep.
    qt_add_executable(vela-notification-limits-test tests/notification_limits.cpp)
    target_include_directories(vela-notification-limits-test PRIVATE ${PROJECT_SOURCE_DIR}/common/tests src)
    target_compile_options(vela-notification-limits-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-notification-limits-test PRIVATE vela-notifications Qt6::Test)
    vela_add_qt_test(NAME shell-notification-limits COMMAND vela-notification-limits-test
        ENVIRONMENT "QT_QUICK_BACKEND=software")

    # After a failure Vela recovered from: a report offered once, unlocked
    # (docs/post-crash-notification.md).
    qt_add_executable(vela-crash-notices-test tests/crashnotices.cpp)
    target_include_directories(vela-crash-notices-test PRIVATE ${PROJECT_SOURCE_DIR}/common/tests src)
    target_compile_options(vela-crash-notices-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-crash-notices-test PRIVATE vela-crash-notices Qt6::Test)
    vela_add_qt_test(NAME shell-crash-notices COMMAND vela-crash-notices-test)

    # Vela Report's window that can't open is said (the build's launcher,
    # report/vela-report, beside this one's directory).
    qt_add_executable(vela-report-launch-test tests/reportlaunch.cpp
        src/velatool.h)
    target_include_directories(vela-report-launch-test PRIVATE src)
    target_compile_options(vela-report-launch-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-report-launch-test PRIVATE vela-system-actions Qt6::Test)
    vela_add_qt_test(NAME shell-report-launch COMMAND vela-report-launch-test TIMEOUT 60)

    # "image-data" from the bus: refused when it doesn't hold its own rows.
    qt_add_executable(vela-notification-image-test tests/notification_image.cpp)
    target_include_directories(vela-notification-image-test PRIVATE src)
    target_compile_options(vela-notification-image-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-notification-image-test PRIVATE vela-notifications Qt6::Test)
    vela_add_qt_test(NAME shell-notification-image COMMAND vela-notification-image-test PRIVATE_DBUS)

    # The lasting connection to the compositor that the models below share.
    qt_add_executable(vela-compositor-connection-test tests/compositorconnection_test.cpp)
    target_include_directories(vela-compositor-connection-test PRIVATE src)
    target_compile_options(vela-compositor-connection-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-compositor-connection-test PRIVATE vela-compositor-connection Qt6::Test)
    vela_add_qt_test(NAME shell-compositor-connection COMMAND vela-compositor-connection-test TIMEOUT 60)

    # Who shares the screen, named, against a fake compositor (docs/screen-sharing.md §5).
    qt_add_executable(vela-screen-sharing-test tests/screensharing.cpp)
    target_include_directories(vela-screen-sharing-test PRIVATE src)
    target_compile_options(vela-screen-sharing-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-screen-sharing-test PRIVATE vela-screen-sharing Qt6::Test)
    vela_add_qt_test(NAME shell-screen-sharing COMMAND vela-screen-sharing-test)

    # The brightness model against a fake compositor socket (docs/brightness.md §9).
    qt_add_executable(vela-brightness-model-test tests/brightness_model.cpp)
    target_include_directories(vela-brightness-model-test PRIVATE src)
    target_compile_options(vela-brightness-model-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-brightness-model-test PRIVATE vela-brightness-model Qt6::Test)
    vela_add_qt_test(NAME shell-brightness-model COMMAND vela-brightness-model-test TIMEOUT 60)

    # Accessibility and caffeine against a fake compositor socket.
    qt_add_executable(vela-accessibility-test tests/accessibility_test.cpp
        src/compositorsocket.h)
    target_include_directories(vela-accessibility-test PRIVATE src)
    target_compile_options(vela-accessibility-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-accessibility-test PRIVATE vela-accessibility Qt6::Test)
    vela_add_qt_test(NAME shell-accessibility COMMAND vela-accessibility-test TIMEOUT 60)

    qt_add_executable(vela-primary-output-test tests/primaryoutput.cpp ${PROJECT_SOURCE_DIR}/common/primaryoutput.h)
    target_compile_options(vela-primary-output-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-primary-output-test PRIVATE Qt6::Gui Qt6::Test)
    vela_add_qt_test(NAME shell-primary-output COMMAND vela-primary-output-test)
    qt_add_executable(vela-appearance-effects-test tests/appearance_effects.cpp)
    target_include_directories(vela-appearance-effects-test PRIVATE src)
    target_compile_options(vela-appearance-effects-test PRIVATE -Wall -Wextra)
    target_link_libraries(vela-appearance-effects-test PRIVATE vela-controls vela-apps Qt6::Gui Qt6::Qml Qt6::Quick Qt6::Test)
    vela_add_qt_test(NAME shell-appearance-effects COMMAND vela-appearance-effects-test)
endif()

vela_add_translations(vela-shell i18n
    SOURCE_TARGETS vela-settings-catalog vela-shell vela-controls vela-bluetooth-client vela-bluetooth-ui
    vela-apps vela-notifications vela-system-actions vela-service-menus
    vela-network vela-system-status vela-brightness-model vela-thumbnails
    vela-battery vela-shell-config vela-calculator vela-toplevels vela-clipboard
    vela-notification-activation vela-window-icons ${vela_shell_models})
