// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "settingscatalog.h"

#include <QCoreApplication>

#include <array>

namespace SettingsCatalog {

namespace {

// The pages, in the order Settings lists them.
constexpr std::array pageList {
    Page { "home", QT_TRANSLATE_NOOP("SettingsCatalog", "Home"), "", "HomePage.qml", "go-home", true },
    Page { "system", QT_TRANSLATE_NOOP("SettingsCatalog", "System"), "", "SystemPage.qml", "computer", true },
    Page { "display", QT_TRANSLATE_NOOP("SettingsCatalog", "Display"), "system", "DisplayPage.qml", "video-display",
        true },
    Page { "sound", QT_TRANSLATE_NOOP("SettingsCatalog", "Sound"), "system", "SoundPage.qml", "audio-speakers", true },
    Page { "sound-device", QT_TRANSLATE_NOOP("SettingsCatalog", "Properties"), "sound", "SoundDevicePage.qml",
        "audio-card", false },
    Page { "volume-mixer", QT_TRANSLATE_NOOP("SettingsCatalog", "Volume mixer"), "sound", "VolumeMixerPage.qml",
        "view-media-equalizer", true },
    Page { "notifications", QT_TRANSLATE_NOOP("SettingsCatalog", "Notifications"), "system", "NotificationsPage.qml",
        "preferences-desktop-notification", true },
    Page { "power", QT_TRANSLATE_NOOP("SettingsCatalog", "Power"), "system", "PowerPage.qml",
        "preferences-system-power-management", true },
    Page { "about", QT_TRANSLATE_NOOP("SettingsCatalog", "About"), "system", "AboutPage.qml", "help-about", true },
    Page { "updates", QT_TRANSLATE_NOOP("SettingsCatalog", "Updates"), "system", "UpdatesPage.qml",
        "system-software-update", true },
    Page { "bluetooth", QT_TRANSLATE_NOOP("SettingsCatalog", "Bluetooth & devices"), "", "BluetoothPage.qml",
        "preferences-system-bluetooth", true },
    Page { "network", QT_TRANSLATE_NOOP("SettingsCatalog", "Network & internet"), "", "NetworkPage.qml",
        "preferences-system-network", true },
    Page { "personalization", QT_TRANSLATE_NOOP("SettingsCatalog", "Personalization"), "", "PersonalizationPage.qml",
        "preferences-desktop-theme", true },
    Page { "background", QT_TRANSLATE_NOOP("SettingsCatalog", "Background"), "personalization", "BackgroundPage.qml",
        "preferences-desktop-wallpaper", true },
    Page { "lock-screen", QT_TRANSLATE_NOOP("SettingsCatalog", "Lock screen"), "personalization", "LockScreenPage.qml",
        "system-lock-screen", true },
    Page { "colors", QT_TRANSLATE_NOOP("SettingsCatalog", "Colors"), "personalization", "ColorsPage.qml",
        "preferences-desktop-color", true },
    Page { "themes", QT_TRANSLATE_NOOP("SettingsCatalog", "Themes"), "personalization", "ThemesPage.qml",
        "preferences-desktop-theme", true },
    Page { "taskbar", QT_TRANSLATE_NOOP("SettingsCatalog", "Taskbar"), "personalization", "TaskbarPage.qml",
        "preferences-system-windows", true },
    // Breeze has no plain start-here, only its KDE logo (firstThemeIcon()).
    Page { "start", QT_TRANSLATE_NOOP("SettingsCatalog", "Start"), "personalization", "StartPage.qml",
        "start-here|start-here-kde", true },
    Page { "context-menu", QT_TRANSLATE_NOOP("SettingsCatalog", "Context menu"), "personalization",
        "ContextMenuPage.qml", "application-menu", true },
    Page { "apps", QT_TRANSLATE_NOOP("SettingsCatalog", "Apps"), "", "AppsPage.qml",
        "preferences-desktop-default-applications", true },
    Page { "installed-apps", QT_TRANSLATE_NOOP("SettingsCatalog", "Installed apps"), "apps", "InstalledAppsPage.qml",
        "view-list-details", true },
    Page { "default-apps", QT_TRANSLATE_NOOP("SettingsCatalog", "Default apps"), "apps", "DefaultAppsPage.qml",
        "preferences-desktop-default-applications", true },
    Page { "default-app", QT_TRANSLATE_NOOP("SettingsCatalog", "Apps"), "default-apps", "DefaultAppPage.qml",
        "preferences-desktop-default-applications", false },
    Page { "time-language", QT_TRANSLATE_NOOP("SettingsCatalog", "Time & language"), "", "TimeLanguagePage.qml",
        "preferences-system-time", true },
    Page { "datetime", QT_TRANSLATE_NOOP("SettingsCatalog", "Date & time"), "time-language", "DateTimePage.qml",
        "preferences-system-time", true },
    Page {
        "keyboard", QT_TRANSLATE_NOOP("SettingsCatalog", "Keyboard"), "", "KeyboardPage.qml", "input-keyboard", true },
    Page { "keyboard-layouts", QT_TRANSLATE_NOOP("SettingsCatalog", "Layouts"), "keyboard", "KeyboardLayoutsPage.qml",
        "input-keyboard", true },
    Page { "keyboard-typing", QT_TRANSLATE_NOOP("SettingsCatalog", "Typing"), "keyboard", "KeyboardTypingPage.qml",
        "edit-entry", true },
    Page { "keyboard-shortcuts", QT_TRANSLATE_NOOP("SettingsCatalog", "Custom shortcuts"), "keyboard",
        "KeyboardShortcutsPage.qml", "preferences-desktop-keyboard-shortcuts", true },
    Page { "mouse", QT_TRANSLATE_NOOP("SettingsCatalog", "Mouse"), "bluetooth", "MousePage.qml", "input-mouse", true },
    Page { "touchpad", QT_TRANSLATE_NOOP("SettingsCatalog", "Touchpad"), "bluetooth", "TouchpadPage.qml",
        "input-touchpad", true },
    Page { "touchscreen", QT_TRANSLATE_NOOP("SettingsCatalog", "Touchscreen"), "bluetooth", "TouchscreenPage.qml",
        "input-touchscreen-symbolic", true, true },
    Page { "clipboard", QT_TRANSLATE_NOOP("SettingsCatalog", "Clipboard"), "system", "ClipboardPage.qml", "edit-paste",
        true },
    Page { "night-light", QT_TRANSLATE_NOOP("SettingsCatalog", "Night light"), "display", "NightLightPage.qml",
        "redshift-status-on", true },
    Page { "accessibility", QT_TRANSLATE_NOOP("SettingsCatalog", "Accessibility"), "", "AccessibilityPage.qml",
        "preferences-desktop-accessibility", true },
    Page { "touch", QT_TRANSLATE_NOOP("SettingsCatalog", "Touch"), "accessibility", "TouchPage.qml",
        "input-touchscreen-symbolic", true, true },
};

// What the search boxes find: a page by its name, or a setting on it.
constexpr std::array entryList {
    Entry { "system", "", QT_TRANSLATE_NOOP("SettingsCatalog", "System"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "system computer pc device") },
    Entry { "display", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Display"),
        QT_TRANSLATE_NOOP(
            "SettingsCatalog", "resolution scale refresh rate hz orientation monitor multiple displays arrangement") },
    Entry { "display", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Change the screen resolution"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "resolution") },
    Entry { "display", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Change the scale"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "scale size text dpi zoom") },
    Entry { "display", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Refresh rate"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "hz refresh rate frequency") },
    Entry { "display", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Change the brightness"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "brightness backlight dim bright monitor ddc") },
    Entry { "sound", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Sound"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "volume speakers headphones microphone output input sound") },
    Entry { "sound", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Choose your output device"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "output speakers headphones") },
    Entry { "sound", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Microphone"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "input recording level test") },
    Entry { "volume-mixer", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Volume mixer"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "app volume apps sound output input per app mixer reset") },
    Entry { "sound", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Sample rate"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "sample rate hz khz format bit depth quality resampling bit-perfect") },
    Entry { "sound", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Restart audio"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "restart audio sound stuck pipewire wireplumber reset") },
    Entry { "notifications", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Notifications"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "do not disturb alerts") },
    Entry { "notifications", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Do not disturb"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "silent notifications") },
    Entry { "notifications", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Do not disturb while my screen is shared"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
            "screen sharing share record recording presentation call meeting notifications silent do not disturb "
            "automatic") },
    Entry { "notifications", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Show the number of notifications"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "notifications count number badge unread taskbar clock") },
    Entry { "power", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Power"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "screen off sleep idle battery energy saver lock") },
    Entry { "power", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Turn off the screen after"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "idle timeout") },
    Entry { "power", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Suspend after"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "suspend sleep standby idle timeout battery laptop") },
    Entry { "power", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Power mode"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "profile performance balanced") },
    Entry { "about", "", QT_TRANSLATE_NOOP("SettingsCatalog", "About"),
        QT_TRANSLATE_NOOP(
            "SettingsCatalog", "specifications processor ram memory pc name rename version kernel graphics card") },
    Entry { "about", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Rename this PC"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "device name hostname") },
    Entry { "about", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Report a problem"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "bug crash freeze report problem diagnostic issue support help logs") },
    Entry { "updates", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Updates"),
        QT_TRANSLATE_NOOP(
            "SettingsCatalog", "update upgrade new version install check release channel beta experimental") },
#ifndef VELA_UPDATES_MANAGED_BY_SYSTEM
    Entry { "updates", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Check for updates"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "update check new version") },
    Entry { "updates", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Update channel"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "beta experimental channel branch commit development") },
#endif
    Entry { "bluetooth", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Bluetooth"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "devices headphones mouse keyboard pair add") },
    Entry { "bluetooth", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Add device"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "pair bluetooth new") },
    Entry { "network", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Network & internet"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "wifi wi-fi ethernet cable ip dns connection") },
    Entry { "network", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Wi-Fi"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "wireless network password") },
    Entry { "personalization", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Personalization"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "theme appearance") },
    Entry { "background", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Background"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "picture desktop photo wallpaper") },
    Entry { "background", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Show desktop icons"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "desktop icons files folders show hide") },
    Entry { "lock-screen", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Lock screen"),
        QT_TRANSLATE_NOOP(
            "SettingsCatalog", "lock screen background picture wallpaper media controls playback music") },
    Entry { "colors", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Colors"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "accent color theme dark light mode") },
    Entry { "colors", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Custom color"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "accent custom color picker hex code rgb") },
    Entry { "colors", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Choose your mode"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "dark light theme apps mode") },
    Entry { "themes", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Themes"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
            "theme palette colors corners radius rounded reset system font fonts cursor pointer size icon icons") },
    Entry { "taskbar", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Taskbar"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "taskbar alignment left center end task") },
    Entry { "taskbar", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Show seconds"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "taskbar clock seconds time") },
    Entry { "taskbar", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Show the date"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "taskbar clock date day show hide") },
    Entry { "taskbar", "taskbar", QT_TRANSLATE_NOOP("SettingsCatalog", "Taskbar style"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "taskbar style look pill floating dock") },
    Entry { "taskbar", "notifications", QT_TRANSLATE_NOOP("SettingsCatalog", "Quick settings style"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "quick settings notification center style look") },
    Entry { "start", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Start menu style"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "start menu style look size corners") },
    Entry { "start", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Start button icon"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "start button icon logo distribution picture image sail") },
    Entry { "start", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Show pinned apps"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "start menu pinned apps pins show hide") },
    Entry { "start", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Shortcuts beside Power"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "start menu shortcuts folders documents downloads files settings power") },
    Entry { "start", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Letters of All apps"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "start menu all apps letter alphabet filter wheel swipe keyboard") },
    Entry { "start", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Hidden apps"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "start menu hide hidden apps show again") },
    Entry { "start", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Remember which apps I use"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "start menu search history usage recent frequent clear") },
    Entry { "context-menu", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Context menu"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "right click right-click menu entries items hide show service menus") },
    Entry { "apps", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Apps"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "programs applications") },
    Entry { "apps", "", QT_TRANSLATE_NOOP("SettingsCatalog", "App menus in the title bar"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "menu bar menubar global menu file edit window titlebar") },
    Entry { "installed-apps", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Installed apps"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "uninstall remove programs") },
    Entry { "default-apps", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Default apps"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "browser mail player open with default") },
    Entry { "default-apps", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Choose the app for a file type"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
            "pdf mp3 video music photos images extension file type link mailto archives zip documents") },
    Entry { "default-apps", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Default browser"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "web browser firefox chrome brave internet") },
    Entry { "datetime", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Date & time"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "clock time zone sync ntp") },
    Entry { "datetime", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Time format"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "clock 24-hour 12-hour am pm time format hours") },
    Entry { "datetime", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Date format"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "calendar day month year order american european iso region") },
    Entry { "time-language", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Language"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "language english italian italiano inglese translation") },
    Entry { "keyboard", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Keyboard"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "keyboard keys typing") },
    Entry { "keyboard-layouts", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Keyboard layout"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "layout language input keyboard add win+space switch") },
    Entry { "keyboard-typing", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Key repeat"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "key repeat delay rate typing hold") },
    Entry { "keyboard-typing", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Caps Lock key"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "caps lock ctrl escape esc backspace disable remap") },
    Entry { "keyboard-typing", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Compose key"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "compose accents special characters right alt menu") },
    Entry { "keyboard-typing", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Swap Ctrl, Alt and Win"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "swap ctrl alt win mac keyboard command option modifiers") },
    Entry { "keyboard-typing", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Numeric keypad"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "numeric keypad numpad digits num lock") },
    Entry { "keyboard-typing", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Num Lock at startup"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "num lock numlock numpad startup login on off") },
    Entry { "keyboard-typing", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Show Caps Lock on screen"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "caps lock on screen display osd indicator notification") },
    Entry { "keyboard-shortcuts", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Custom shortcuts"),
        QT_TRANSLATE_NOOP(
            "SettingsCatalog", "custom shortcuts keyboard combination hotkey launch app command link file") },
    Entry { "mouse", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Mouse"),
        QT_TRANSLATE_NOOP("SettingsCatalog",
            "pointer speed primary button left-handed wheel scrolling lines acceleration precision") },
    Entry { "touchpad", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Touchpad"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "tap click gestures fingers scrolling laptop trackpad") },
    Entry { "touchpad", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Touchpad gestures"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "three fingers four fingers switch desktops apps") },
    Entry { "touchscreen", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Touchscreen"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "touch screen pen display monitor input") },
    Entry { "touchscreen", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Touchscreen gestures"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "swipe edges fullscreen three fingers four fingers") },
    Entry { "clipboard", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Clipboard"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "clipboard history win+v copy paste") },
    Entry { "clipboard", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Snipping Tool"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "screenshot capture print screen snip") },
    Entry { "night-light", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Night light"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "night warm colors blue evening schedule sunset") },
    Entry { "display", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Tearing in games"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "games tearing latency full screen vsync") },
    Entry { "display", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Direct scanout"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "direct scanout black screen glitch game full screen flicker") },
    Entry { "accessibility", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Accessibility"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "low vision color blindness") },
    Entry { "touch", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Touch"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "touchscreen press and hold double tap time tolerance indicator") },
    Entry { "accessibility", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Magnifier"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "zoom magnify magnifier") },
    Entry { "accessibility", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Color filters"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "grayscale color blindness deuteranopia protanopia tritanopia") },
    Entry { "accessibility", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Sticky keys"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "sticky keys shift ctrl alt keyboard") },
    Entry { "accessibility", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Animation effects"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "animations motion reduce movement visual effects") },
    Entry { "accessibility", "", QT_TRANSLATE_NOOP("SettingsCatalog", "Animation duration"),
        QT_TRANSLATE_NOOP("SettingsCatalog", "animations speed slow fast duration") },
};

} // namespace

std::span<const Page> pages()
{
    return pageList;
}

std::span<const Entry> entries()
{
    return entryList;
}

const Page* page(QAnyStringView id)
{
    for (const Page& p : pageList) {
        if (QAnyStringView::equal(id, QLatin1StringView(p.id))) {
            return &p;
        }
    }
    return nullptr;
}

QString translate(const char* text)
{
    return QCoreApplication::translate(context, text);
}

QString location(QAnyStringView pageId)
{
    const Page* p = page(pageId);
    QString out;
    // At most as many steps as there are pages, should a parent ever loop.
    for (std::size_t steps = 0; p && *p->parent && steps < pageList.size(); ++steps) {
        p = page(QLatin1StringView(p->parent));
        if (p) {
            out = out.isEmpty() ? translate(p->title) : translate(p->title) + QStringLiteral(" › ") + out;
        }
    }
    return out;
}

} // namespace SettingsCatalog
