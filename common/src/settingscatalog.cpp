// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "settingscatalog.h"

#include <QCoreApplication>

namespace SettingsCatalog {

namespace {

// Use one translation context for both navigation and search.
class Labels {
    Q_DECLARE_TR_FUNCTIONS(SettingsCatalog)
public:
    // The pages, in the order Settings lists them.
    static constexpr Page pageList[] {
        { "home", QT_TR_NOOP("Home"), "", "HomePage.qml", "go-home", true },
        { "system", QT_TR_NOOP("System"), "", "SystemPage.qml", "computer", true },
        { "display", QT_TR_NOOP("Display"), "system", "DisplayPage.qml", "video-display", true },
        { "sound", QT_TR_NOOP("Sound"), "system", "SoundPage.qml", "audio-speakers", true },
        { "sound-device", QT_TR_NOOP("Properties"), "sound", "SoundDevicePage.qml", "audio-card", false },
        { "volume-mixer", QT_TR_NOOP("Volume mixer"), "sound", "VolumeMixerPage.qml", "view-media-equalizer", true },
        { "notifications", QT_TR_NOOP("Notifications"), "system", "NotificationsPage.qml",
            "preferences-desktop-notification", true },
        { "power", QT_TR_NOOP("Power"), "system", "PowerPage.qml", "preferences-system-power-management", true },
        { "about", QT_TR_NOOP("About"), "system", "AboutPage.qml", "help-about", true },
        { "updates", QT_TR_NOOP("Updates"), "system", "UpdatesPage.qml", "system-software-update", true },
        { "bluetooth", QT_TR_NOOP("Bluetooth & devices"), "", "BluetoothPage.qml", "preferences-system-bluetooth",
            true },
        { "network", QT_TR_NOOP("Network & internet"), "", "NetworkPage.qml", "preferences-system-network", true },
        { "personalization", QT_TR_NOOP("Personalization"), "", "PersonalizationPage.qml", "preferences-desktop-theme",
            true },
        { "background", QT_TR_NOOP("Background"), "personalization", "BackgroundPage.qml",
            "preferences-desktop-wallpaper", true },
        { "lock-screen", QT_TR_NOOP("Lock screen"), "personalization", "LockScreenPage.qml", "system-lock-screen",
            true },
        { "colors", QT_TR_NOOP("Colors"), "personalization", "ColorsPage.qml", "preferences-desktop-color", true },
        { "themes", QT_TR_NOOP("Themes"), "personalization", "ThemesPage.qml", "preferences-desktop-theme", true },
        { "taskbar", QT_TR_NOOP("Taskbar"), "personalization", "TaskbarPage.qml", "preferences-system-windows", true },
        // Breeze has no plain start-here, only its KDE logo (firstThemeIcon()).
        { "start", QT_TR_NOOP("Start"), "personalization", "StartPage.qml", "start-here|start-here-kde", true },
        { "context-menu", QT_TR_NOOP("Context menu"), "personalization", "ContextMenuPage.qml", "application-menu",
            true },
        { "apps", QT_TR_NOOP("Apps"), "", "AppsPage.qml", "preferences-desktop-default-applications", true },
        { "installed-apps", QT_TR_NOOP("Installed apps"), "apps", "InstalledAppsPage.qml", "view-list-details", true },
        { "default-apps", QT_TR_NOOP("Default apps"), "apps", "DefaultAppsPage.qml",
            "preferences-desktop-default-applications", true },
        { "default-app", QT_TR_NOOP("Apps"), "default-apps", "DefaultAppPage.qml",
            "preferences-desktop-default-applications", false },
        { "time-language", QT_TR_NOOP("Time & language"), "", "TimeLanguagePage.qml", "preferences-system-time", true },
        { "datetime", QT_TR_NOOP("Date & time"), "time-language", "DateTimePage.qml", "preferences-system-time", true },
        { "keyboard", QT_TR_NOOP("Keyboard"), "", "KeyboardPage.qml", "input-keyboard", true },
        { "keyboard-layouts", QT_TR_NOOP("Layouts"), "keyboard", "KeyboardLayoutsPage.qml", "input-keyboard", true },
        { "keyboard-typing", QT_TR_NOOP("Typing"), "keyboard", "KeyboardTypingPage.qml", "edit-entry", true },
        { "keyboard-shortcuts", QT_TR_NOOP("Custom shortcuts"), "keyboard", "KeyboardShortcutsPage.qml",
            "preferences-desktop-keyboard-shortcuts", true },
        { "mouse", QT_TR_NOOP("Mouse"), "bluetooth", "MousePage.qml", "input-mouse", true },
        { "touchpad", QT_TR_NOOP("Touchpad"), "bluetooth", "TouchpadPage.qml", "input-touchpad", true },
        { "touchscreen", QT_TR_NOOP("Touchscreen"), "bluetooth", "TouchscreenPage.qml", "input-touchscreen-symbolic",
            true, true },
        { "clipboard", QT_TR_NOOP("Clipboard"), "system", "ClipboardPage.qml", "edit-paste", true },
        { "night-light", QT_TR_NOOP("Night light"), "display", "NightLightPage.qml", "redshift-status-on", true },
        { "accessibility", QT_TR_NOOP("Accessibility"), "", "AccessibilityPage.qml",
            "preferences-desktop-accessibility", true },
        { "touch", QT_TR_NOOP("Touch"), "accessibility", "TouchPage.qml", "input-touchscreen-symbolic", true, true },
    };

    // What the search boxes find: a page by its name, or a setting on it.
    static constexpr Entry entryList[] {
        { "system", "", QT_TR_NOOP("System"), QT_TR_NOOP("system computer pc device") },
        { "display", "", QT_TR_NOOP("Display"),
            QT_TR_NOOP("resolution scale refresh rate hz orientation monitor multiple displays arrangement") },
        { "display", "", QT_TR_NOOP("Change the screen resolution"), QT_TR_NOOP("resolution") },
        { "display", "", QT_TR_NOOP("Change the scale"), QT_TR_NOOP("scale size text dpi zoom") },
        { "display", "", QT_TR_NOOP("Refresh rate"), QT_TR_NOOP("hz refresh rate frequency") },
        { "display", "", QT_TR_NOOP("Change the brightness"),
            QT_TR_NOOP("brightness backlight dim bright monitor ddc") },
        { "sound", "", QT_TR_NOOP("Sound"), QT_TR_NOOP("volume speakers headphones microphone output input sound") },
        { "sound", "", QT_TR_NOOP("Choose your output device"), QT_TR_NOOP("output speakers headphones") },
        { "sound", "", QT_TR_NOOP("Microphone"), QT_TR_NOOP("input recording level test") },
        { "volume-mixer", "", QT_TR_NOOP("Volume mixer"),
            QT_TR_NOOP("app volume apps sound output input per app mixer reset") },
        { "sound", "", QT_TR_NOOP("Sample rate"),
            QT_TR_NOOP("sample rate hz khz format bit depth quality resampling bit-perfect") },
        { "sound", "", QT_TR_NOOP("Restart audio"),
            QT_TR_NOOP("restart audio sound stuck pipewire wireplumber reset") },
        { "notifications", "", QT_TR_NOOP("Notifications"), QT_TR_NOOP("do not disturb alerts") },
        { "notifications", "", QT_TR_NOOP("Do not disturb"), QT_TR_NOOP("silent notifications") },
        { "notifications", "", QT_TR_NOOP("Do not disturb while my screen is shared"),
            QT_TR_NOOP(
                "screen sharing share record recording presentation call meeting notifications silent do not disturb "
                "automatic") },
        { "notifications", "", QT_TR_NOOP("Show the number of notifications"),
            QT_TR_NOOP("notifications count number badge unread taskbar clock") },
        { "power", "", QT_TR_NOOP("Power"), QT_TR_NOOP("screen off sleep idle battery energy saver lock") },
        { "power", "", QT_TR_NOOP("Turn off the screen after"), QT_TR_NOOP("idle timeout") },
        { "power", "", QT_TR_NOOP("Suspend after"), QT_TR_NOOP("suspend sleep standby idle timeout battery laptop") },
        { "power", "", QT_TR_NOOP("Power mode"), QT_TR_NOOP("profile performance balanced") },
        { "about", "", QT_TR_NOOP("About"),
            QT_TR_NOOP("specifications processor ram memory pc name rename version kernel graphics card") },
        { "about", "", QT_TR_NOOP("Rename this PC"), QT_TR_NOOP("device name hostname") },
        { "about", "", QT_TR_NOOP("Report a problem"),
            QT_TR_NOOP("bug crash freeze report problem diagnostic issue support help logs") },
        { "updates", "", QT_TR_NOOP("Updates"),
            QT_TR_NOOP("update upgrade new version install check release channel beta experimental") },
#ifndef VELA_UPDATES_MANAGED_BY_SYSTEM
        { "updates", "", QT_TR_NOOP("Check for updates"), QT_TR_NOOP("update check new version") },
        { "updates", "", QT_TR_NOOP("Update channel"),
            QT_TR_NOOP("beta experimental channel branch commit development") },
#endif
        { "bluetooth", "", QT_TR_NOOP("Bluetooth"), QT_TR_NOOP("devices headphones mouse keyboard pair add") },
        { "bluetooth", "", QT_TR_NOOP("Add device"), QT_TR_NOOP("pair bluetooth new") },
        { "network", "", QT_TR_NOOP("Network & internet"), QT_TR_NOOP("wifi wi-fi ethernet cable ip dns connection") },
        { "network", "", QT_TR_NOOP("Wi-Fi"), QT_TR_NOOP("wireless network password") },
        { "personalization", "", QT_TR_NOOP("Personalization"), QT_TR_NOOP("theme appearance") },
        { "background", "", QT_TR_NOOP("Background"), QT_TR_NOOP("picture desktop photo wallpaper") },
        { "background", "", QT_TR_NOOP("Show desktop icons"), QT_TR_NOOP("desktop icons files folders show hide") },
        { "lock-screen", "", QT_TR_NOOP("Lock screen"),
            QT_TR_NOOP("lock screen background picture wallpaper media controls playback music") },
        { "colors", "", QT_TR_NOOP("Colors"), QT_TR_NOOP("accent color theme dark light mode") },
        { "colors", "", QT_TR_NOOP("Custom color"), QT_TR_NOOP("accent custom color picker hex code rgb") },
        { "colors", "", QT_TR_NOOP("Choose your mode"), QT_TR_NOOP("dark light theme apps mode") },
        { "themes", "", QT_TR_NOOP("Themes"),
            QT_TR_NOOP(
                "theme palette colors corners radius rounded reset system font fonts cursor pointer size icon icons") },
        { "taskbar", "", QT_TR_NOOP("Taskbar"), QT_TR_NOOP("taskbar alignment left center end task") },
        { "taskbar", "", QT_TR_NOOP("Show seconds"), QT_TR_NOOP("taskbar clock seconds time") },
        { "taskbar", "", QT_TR_NOOP("Show the date"), QT_TR_NOOP("taskbar clock date day show hide") },
        { "taskbar", "taskbar", QT_TR_NOOP("Taskbar style"), QT_TR_NOOP("taskbar style look pill floating dock") },
        { "taskbar", "notifications", QT_TR_NOOP("Quick settings style"),
            QT_TR_NOOP("quick settings notification center style look") },
        { "start", "", QT_TR_NOOP("Start menu style"), QT_TR_NOOP("start menu style look size corners") },
        { "start", "", QT_TR_NOOP("Start button icon"),
            QT_TR_NOOP("start button icon logo distribution picture image sail") },
        { "start", "", QT_TR_NOOP("Show pinned apps"), QT_TR_NOOP("start menu pinned apps pins show hide") },
        { "start", "", QT_TR_NOOP("Shortcuts beside Power"),
            QT_TR_NOOP("start menu shortcuts folders documents downloads files settings power") },
        { "start", "", QT_TR_NOOP("Letters of All apps"),
            QT_TR_NOOP("start menu all apps letter alphabet filter wheel swipe keyboard") },
        { "start", "", QT_TR_NOOP("Hidden apps"), QT_TR_NOOP("start menu hide hidden apps show again") },
        { "start", "", QT_TR_NOOP("Remember which apps I use"),
            QT_TR_NOOP("start menu search history usage recent frequent clear") },
        { "context-menu", "", QT_TR_NOOP("Context menu"),
            QT_TR_NOOP("right click right-click menu entries items hide show service menus") },
        { "apps", "", QT_TR_NOOP("Apps"), QT_TR_NOOP("programs applications") },
        { "installed-apps", "", QT_TR_NOOP("Installed apps"), QT_TR_NOOP("uninstall remove programs") },
        { "default-apps", "", QT_TR_NOOP("Default apps"), QT_TR_NOOP("browser mail player open with default") },
        { "default-apps", "", QT_TR_NOOP("Choose the app for a file type"),
            QT_TR_NOOP("pdf mp3 video music photos images extension file type link mailto archives zip documents") },
        { "default-apps", "", QT_TR_NOOP("Default browser"), QT_TR_NOOP("web browser firefox chrome brave internet") },
        { "datetime", "", QT_TR_NOOP("Date & time"), QT_TR_NOOP("clock time zone sync ntp") },
        { "datetime", "", QT_TR_NOOP("Time format"), QT_TR_NOOP("clock 24-hour 12-hour am pm time format hours") },
        { "datetime", "", QT_TR_NOOP("Date format"),
            QT_TR_NOOP("calendar day month year order american european iso region") },
        { "time-language", "", QT_TR_NOOP("Language"),
            QT_TR_NOOP("language english italian italiano inglese translation") },
        { "keyboard", "", QT_TR_NOOP("Keyboard"), QT_TR_NOOP("keyboard keys typing") },
        { "keyboard-layouts", "", QT_TR_NOOP("Keyboard layout"),
            QT_TR_NOOP("layout language input keyboard add win+space switch") },
        { "keyboard-typing", "", QT_TR_NOOP("Key repeat"), QT_TR_NOOP("key repeat delay rate typing hold") },
        { "keyboard-typing", "", QT_TR_NOOP("Caps Lock key"),
            QT_TR_NOOP("caps lock ctrl escape esc backspace disable remap") },
        { "keyboard-typing", "", QT_TR_NOOP("Compose key"),
            QT_TR_NOOP("compose accents special characters right alt menu") },
        { "keyboard-typing", "", QT_TR_NOOP("Swap Ctrl, Alt and Win"),
            QT_TR_NOOP("swap ctrl alt win mac keyboard command option modifiers") },
        { "keyboard-typing", "", QT_TR_NOOP("Numeric keypad"), QT_TR_NOOP("numeric keypad numpad digits num lock") },
        { "keyboard-typing", "", QT_TR_NOOP("Num Lock at startup"),
            QT_TR_NOOP("num lock numlock numpad startup login on off") },
        { "keyboard-typing", "", QT_TR_NOOP("Show Caps Lock on screen"),
            QT_TR_NOOP("caps lock on screen display osd indicator notification") },
        { "keyboard-shortcuts", "", QT_TR_NOOP("Custom shortcuts"),
            QT_TR_NOOP("custom shortcuts keyboard combination hotkey launch app command link file") },
        { "mouse", "", QT_TR_NOOP("Mouse"),
            QT_TR_NOOP("pointer speed primary button left-handed wheel scrolling lines acceleration precision") },
        { "touchpad", "", QT_TR_NOOP("Touchpad"), QT_TR_NOOP("tap click gestures fingers scrolling laptop trackpad") },
        { "touchpad", "", QT_TR_NOOP("Touchpad gestures"),
            QT_TR_NOOP("three fingers four fingers switch desktops apps") },
        { "touchscreen", "", QT_TR_NOOP("Touchscreen"), QT_TR_NOOP("touch screen pen display monitor input") },
        { "touchscreen", "", QT_TR_NOOP("Touchscreen gestures"),
            QT_TR_NOOP("swipe edges fullscreen three fingers four fingers") },
        { "clipboard", "", QT_TR_NOOP("Clipboard"), QT_TR_NOOP("clipboard history win+v copy paste") },
        { "clipboard", "", QT_TR_NOOP("Snipping Tool"), QT_TR_NOOP("screenshot capture print screen snip") },
        { "night-light", "", QT_TR_NOOP("Night light"), QT_TR_NOOP("night warm colors blue evening schedule sunset") },
        { "display", "", QT_TR_NOOP("Tearing in games"), QT_TR_NOOP("games tearing latency full screen vsync") },
        { "display", "", QT_TR_NOOP("Direct scanout"),
            QT_TR_NOOP("direct scanout black screen glitch game full screen flicker") },
        { "accessibility", "", QT_TR_NOOP("Accessibility"), QT_TR_NOOP("low vision color blindness") },
        { "touch", "", QT_TR_NOOP("Touch"),
            QT_TR_NOOP("touchscreen press and hold double tap time tolerance indicator") },
        { "accessibility", "", QT_TR_NOOP("Magnifier"), QT_TR_NOOP("zoom magnify magnifier") },
        { "accessibility", "", QT_TR_NOOP("Color filters"),
            QT_TR_NOOP("grayscale color blindness deuteranopia protanopia tritanopia") },
        { "accessibility", "", QT_TR_NOOP("Sticky keys"), QT_TR_NOOP("sticky keys shift ctrl alt keyboard") },
        { "accessibility", "", QT_TR_NOOP("Animation effects"),
            QT_TR_NOOP("animations motion reduce movement visual effects") },
        { "accessibility", "", QT_TR_NOOP("Animation duration"), QT_TR_NOOP("animations speed slow fast duration") },
    };
};

} // namespace

std::span<const Page> pages()
{
    return Labels::pageList;
}

std::span<const Entry> entries()
{
    return Labels::entryList;
}

const Page* page(QAnyStringView id)
{
    for (const Page& p : Labels::pageList) {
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
    for (std::size_t steps = 0; p && *p->parent && steps < pages().size(); ++steps) {
        p = page(QLatin1StringView(p->parent));
        if (p) {
            out = out.isEmpty() ? translate(p->title) : translate(p->title) + QStringLiteral(" › ") + out;
        }
    }
    return out;
}

} // namespace SettingsCatalog
