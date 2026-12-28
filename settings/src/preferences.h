// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "clockformat.h"
#include "../../common/taskbarsettings.h"

#include "defaults.h"
#include "kdeconfig.h"
#include "keyboardoptions.h"
#include "starticon.h"
#include "startletters.h"
#include "startshortcuts.h"

#include <QColor>
#include <QFileSystemWatcher>
#include <QHash>
#include <QTimer>
#include <QObject>
#include <QStringList>
#include <QUrl>
#include <QVariantList>

#include <functional>
#include <initializer_list>
#include <type_traits>

class QSettings;

// The user's choices, in the two files holding them:
// ~/.config/Vela/vela-shell.conf for the shell (wallpaper, accent, mode,
// taskbar, notifications), which the shell rereads as soon as it changes;
// ~/.config/vela/vela.conf for the compositor (inactivity, keyboard, night
// light, accessibility, tearing), which rereads it on the "reload-config"
// command. The compositor writes vela.conf too (quick settings turn on night
// light, filters and sticky keys): only the changed keys are rewritten, on the
// file just reread, and it's watched. Also, the apps' light or dark mode goes
// to KDE (colors, icons) and GTK (gsettings).
class Preferences : public QObject {
    Q_OBJECT

    using KeyControl = vela::keyboardoptions::Control;
    using Changed = void (Preferences::*)();
    template <typename T> using Argument = std::conditional_t<std::is_same_v<T, QString>, const QString&, T>;

    // Keep Qt's property, its C++ accessors and the key together for direct
    // writes. Validation and multi-key edits have their own setters below.
#define VELA_SHELL_SETTING(Type, name, setter, changed, member, key)                                                   \
    Q_PROPERTY(Type name READ name WRITE setter NOTIFY changed)                                                        \
    Type name() const { return member; }                                                                               \
    void setter(Argument<Type> value) { setShellValue(member, value, QStringLiteral(key), &Preferences::changed); }

#define VELA_COMPOSITOR_SETTING(Type, name, setter, changed, key)                                                      \
private:                                                                                                               \
    static QString name##Key() { return QStringLiteral(key); }                                                         \
                                                                                                                       \
public:                                                                                                                \
    Q_PROPERTY(Type name READ name WRITE setter NOTIFY changed)                                                        \
    Type name() const { return m_##name; }                                                                             \
    void setter(Argument<Type> value)                                                                                  \
    {                                                                                                                  \
        setCompositorValue(m_##name, value, name##Key(), asText(value), &Preferences::changed);                        \
    }

public:
    // --- Personalization ---
    Q_PROPERTY(QString wallpaper READ wallpaper NOTIFY wallpaperChanged)
    Q_PROPERTY(QStringList recentWallpapers READ recentWallpapers NOTIFY wallpaperChanged)
    Q_PROPERTY(QStringList systemWallpapers READ systemWallpapers CONSTANT)
    Q_PROPERTY(QString defaultWallpaper READ defaultWallpaper CONSTANT) // Vela's
    // An empty lock wallpaper follows the desktop.
    Q_PROPERTY(QString lockWallpaper READ lockWallpaper NOTIFY lockScreenChanged)
    Q_PROPERTY(bool lockWallpaperPending READ lockWallpaperPending NOTIFY lockWallpaperStateChanged)
    Q_PROPERTY(bool lockWallpaperInvalid READ lockWallpaperInvalid NOTIFY lockWallpaperStateChanged)
    VELA_SHELL_SETTING(
        bool, lockMediaControls, setLockMediaControls, lockScreenChanged, m_lockMediaControls, "lock/mediaControls")
    Q_PROPERTY(QColor accent READ accent WRITE setAccent NOTIFY accentChanged)
    // Where the accent comes from (appearance/accentSource, common/src/accentsource.h):
    // "theme" (the theme decides: its own accent, the wallpaper's color or
    // the one chosen), "wallpaper" or "chosen".
    Q_PROPERTY(QString accentSource READ accentSource WRITE setAccentSource NOTIFY accentChanged)
    Q_PROPERTY(QString appTheme READ appTheme WRITE setAppTheme NOTIFY appThemeChanged)
    // Vela's mode (taskbar, menus, panels): "dark" or "light".
    Q_PROPERTY(QString shellTheme READ shellTheme WRITE setShellTheme NOTIFY appThemeChanged)
    // Settings itself is light (it follows the apps' mode).
    Q_PROPERTY(bool light READ light NOTIFY appThemeChanged)
    // The system font's family in use, the user's own choice ("": the
    // system's default, which removes it), its name, and the families.
    Q_PROPERTY(QString systemFont READ systemFont NOTIFY desktopThemesChanged)
    Q_PROPERTY(QString systemFontChoice READ systemFontChoice WRITE setSystemFont NOTIFY desktopThemesChanged)
    Q_PROPERTY(QString defaultSystemFont READ defaultSystemFont NOTIFY desktopThemesChanged)
    Q_PROPERTY(QStringList systemFonts READ systemFonts NOTIFY desktopThemesChanged)
    // The icon and cursor themes in use (a Global Theme's or the system's
    // when the user chose none), the user's own choice ("": the system's
    // default, which removes it), and the list to choose from: { text, value }
    // entries, "System default (…)" first, each theme by its name.
    Q_PROPERTY(QString iconTheme READ iconTheme NOTIFY desktopThemesChanged)
    Q_PROPERTY(QString iconThemeChoice READ iconThemeChoice WRITE setIconTheme NOTIFY desktopThemesChanged)
    Q_PROPERTY(QVariantList iconThemeChoices READ iconThemeChoices NOTIFY desktopThemesChanged)
    Q_PROPERTY(QString cursorTheme READ cursorTheme NOTIFY desktopThemesChanged)
    Q_PROPERTY(QString cursorThemeChoice READ cursorThemeChoice WRITE setCursorTheme NOTIFY desktopThemesChanged)
    Q_PROPERTY(QVariantList cursorThemeChoices READ cursorThemeChoices NOTIFY desktopThemesChanged)
    // [Mouse] cursorSize in kcminputrc, logical pixels; the sizes the theme
    // is drawn at (empty when they can't be read). Written sizes are always
    // one of them (nearestCursorSize()).
    Q_PROPERTY(int cursorSize READ cursorSize WRITE setCursorSize NOTIFY desktopThemesChanged)
    Q_PROPERTY(QList<int> cursorSizes READ cursorSizes NOTIFY desktopThemesChanged)
    // Whether the size is the user's own ([Mouse] cursorSize in their
    // kcminputrc): resetCursorSize() removes it, for the system's default.
    Q_PROPERTY(bool cursorSizeChosen READ cursorSizeChosen NOTIFY desktopThemesChanged)
    VELA_SHELL_SETTING(
        QString, taskbarAlignment, setTaskbarAlignment, taskbarChanged, m_taskbar.alignment, "taskbar/alignment")
    Q_PROPERTY(QString taskbarPosition READ taskbarPosition WRITE setTaskbarPosition NOTIFY taskbarChanged)
    VELA_SHELL_SETTING(bool, endTask, setEndTask, taskbarChanged, m_taskbar.endTask, "taskbar/endTask")
    VELA_SHELL_SETTING(bool, taskView, setTaskView, taskbarChanged, m_taskbar.taskView, "taskbar/taskView")
    Q_PROPERTY(QString taskbarWindowsFrom READ taskbarWindowsFrom WRITE setTaskbarWindowsFrom NOTIFY taskbarChanged)
    Q_PROPERTY(QString taskbarAppsOn READ taskbarAppsOn WRITE setTaskbarAppsOn NOTIFY taskbarChanged)
    Q_PROPERTY(QString taskbarClickActive READ taskbarClickActive WRITE setTaskbarClickActive NOTIFY taskbarChanged)
    // The notification area icons on the taskbar, by key (docs/taskbar.md §8).
    Q_PROPERTY(QStringList taskbarTrayShown READ taskbarTrayShown NOTIFY taskbarChanged)
    VELA_SHELL_SETTING(
        bool, taskbarAttention, setTaskbarAttention, taskbarChanged, m_taskbar.attention, "taskbar/attention")
    VELA_SHELL_SETTING(bool, taskbarBadges, setTaskbarBadges, taskbarChanged, m_taskbar.badges, "taskbar/badges")
    VELA_SHELL_SETTING(
        bool, taskbarProgress, setTaskbarProgress, taskbarChanged, m_taskbar.progress, "taskbar/progress")
    Q_PROPERTY(QString superNumberKeys READ superNumberKeys WRITE setSuperNumberKeys NOTIFY taskbarChanged)
    VELA_SHELL_SETTING(
        bool, taskbarNumberHints, setTaskbarNumberHints, taskbarChanged, m_taskbar.numberHints, "taskbar/numberHints")
    VELA_SHELL_SETTING(
        bool, taskbarAllScreens, setTaskbarAllScreens, taskbarChanged, m_taskbar.allScreens, "taskbar/allScreens")
    VELA_SHELL_SETTING(bool, showDesktopCorner, setShowDesktopCorner, taskbarChanged, m_taskbar.showDesktopCorner,
        "taskbar/showDesktopCorner")
    // The taskbar clock: its date (taskbar/showDate).
    VELA_SHELL_SETTING(bool, clockDate, setClockDate, clockChanged, m_clock.showDate, "taskbar/showDate")
    // 24-hour or 12-hour everywhere Vela shows the time (clock/hours), the
    // seconds in the taskbar's clock (taskbar/clockSeconds); timeFormat is
    // the Qt.formatTime() format for the first (shell/src/clockformat.h).
    Q_PROPERTY(bool clock24 READ clock24 WRITE setClock24 NOTIFY clockChanged)
    // The order of a date's day, month and year everywhere (clock/date):
    // "" for the language's, or "dmy", "mdy" or "ymd" (common/src/dates.h).
    Q_PROPERTY(QString dateOrder READ dateOrder WRITE setDateOrder NOTIFY clockChanged)
    VELA_SHELL_SETTING(bool, clockSeconds, setClockSeconds, clockChanged, m_clock.showSeconds, "taskbar/clockSeconds")
    Q_PROPERTY(QString timeFormat READ timeFormat NOTIFY clockChanged)
    // The number of notifications next to the taskbar's clock
    // (taskbar/notificationCount).
    VELA_SHELL_SETTING(bool, notificationCount, setNotificationCount, clockChanged, m_clock.notificationCount,
        "taskbar/notificationCount")
    // The Start button's icon (shell/src/starticon.h): "vela", "distribution"
    // or "picture" as the taskbar shows it (a choice it can't show is
    // "vela"), and its source for StartIcon ("" for the sail). The
    // distribution's name and logo ("" if the system has none), from
    // os-release.
    Q_PROPERTY(QString startIcon READ startIcon NOTIFY startChanged)
    Q_PROPERTY(QString startIconSource READ startIconSource NOTIFY startChanged)
    Q_PROPERTY(QString distributionName READ distributionName NOTIFY startChanged)
    Q_PROPERTY(QString distributionLogo READ distributionLogo NOTIFY startChanged)
    // start/showPinned: the apps pinned to Start above all apps.
    VELA_SHELL_SETTING(bool, startPinned, setStartPinned, startChanged, m_startPinned, "start/showPinned")
    // start/shortcuts: the buttons beside Start's Power (docs/start-menu.md
    // §7.2), in their fixed order.
    Q_PROPERTY(QStringList startShortcuts READ startShortcuts NOTIFY startChanged)
    // start/letterFilter: how a letter of Start's All apps is chosen and let
    // go (shell/src/startletters.h), in their fixed order.
    Q_PROPERTY(QStringList startLetterFilter READ startLetterFilter NOTIFY startChanged)
    // start/hidden: the apps "Hide from Start" took out of Start (§5.4).
    Q_PROPERTY(QStringList startHidden READ startHidden NOTIFY startChanged)
    // start/rememberUsage: Start orders its matches by use (§4.2).
    VELA_SHELL_SETTING(
        bool, rememberAppUsage, setRememberAppUsage, startChanged, m_rememberAppUsage, "start/rememberUsage")
    // desktop/showIcons, which the desktop's own menu sets too.
    VELA_SHELL_SETTING(bool, desktopIcons, setDesktopIcons, desktopChanged, m_desktopIcons, "desktop/showIcons")
    // menus/hidden: the keys of the context menu entries the user hid
    // (Personalization > Context menu, docs/renderer.md §14.12).
    Q_PROPERTY(QStringList hiddenMenuEntries READ hiddenMenuEntries NOTIFY menusChanged)
    // --- Notifications ---
    VELA_SHELL_SETTING(
        bool, doNotDisturb, setDoNotDisturb, doNotDisturbChanged, m_doNotDisturb, "notifications/doNotDisturb")
    // notifications/silenceWhileSharing: Do not disturb by itself while the
    // screen is shared (docs/screen-sharing.md §7).
    VELA_SHELL_SETTING(bool, silenceWhileSharing, setSilenceWhileSharing, doNotDisturbChanged, m_silenceWhileSharing,
        "notifications/silenceWhileSharing")
    // --- Battery notifications (vela-shell.conf [battery],
    // shell/src/batterysettings.h) ---
    // The PC's battery (battery/notify) and its low level in percent
    // (battery/lowLevel); lowLevels are the choices offered, the current
    // one among them even if the file holds another.
    Q_PROPERTY(bool batteryNotify READ batteryNotify WRITE setBatteryNotify NOTIFY batteryChanged)
    Q_PROPERTY(int batteryLowLevel READ batteryLowLevel WRITE setBatteryLowLevel NOTIFY batteryChanged)
    Q_PROPERTY(QVariantList batteryLowLevels READ batteryLowLevels NOTIFY batteryChanged)
    // The peripherals' (battery/devices).
    Q_PROPERTY(bool deviceBatteryNotify READ deviceBatteryNotify WRITE setDeviceBatteryNotify NOTIFY batteryChanged)
    // --- Power ---
    Q_PROPERTY(int screenOffMinutes READ screenOffMinutes WRITE setScreenOffMinutes NOTIFY idleChanged)
    VELA_COMPOSITOR_SETTING(bool, lockOnIdle, setLockOnIdle, idleChanged, "lock-on-idle")
    // A built catalog suffix, or empty to follow the system.
    Q_PROPERTY(QVariantList languages READ languages CONSTANT)
    VELA_COMPOSITOR_SETTING(QString, language, setLanguage, languageChanged, "language")
    // TEMPORARY until Vela Secrets: selected at the next graphical login.
    Q_PROPERTY(QString secretBackend READ secretBackend WRITE setSecretBackend NOTIFY secretBackendChanged)
    Q_PROPERTY(bool secretBackendConfigured READ secretBackendConfigured NOTIFY secretBackendChanged)
    Q_PROPERTY(bool anySecretBackendInstalled READ anySecretBackendInstalled NOTIFY secretBackendChanged)
    Q_PROPERTY(bool secretBackendInstalled READ secretBackendInstalled NOTIFY secretBackendChanged)
    // No saved choice while both KWallet and GNOME's provider are installed:
    // the session's backend is provisional until the user chooses.
    Q_PROPERTY(bool secretBackendChoiceNeeded READ secretBackendChoiceNeeded NOTIFY secretBackendChanged)
    Q_PROPERTY(QString credentialStatus READ credentialStatus NOTIFY secretBackendChanged)
    Q_PROPERTY(QString activeSecretBackend READ activeSecretBackend CONSTANT)
    // theme= in vela.conf: a theme's file name without .conf (themes/,
    // common/src/themefile.h); "vela", Vela Official, when it names none.
    Q_PROPERTY(QString visualTheme READ visualTheme WRITE setVisualTheme NOTIFY visualThemeChanged)
    // taskbar-style=, startmenu-style=, notifications-style= in vela.conf: each
    // surface's own style over the theme (themes/<surface>/), by surface
    // ("taskbar", "startmenu", "notifications"); "" for none.
    Q_PROPERTY(QVariantMap surfaceStyles READ surfaceStyles NOTIFY visualThemeChanged)
    // Goes up when a theme or style file is added, removed or edited: what
    // lists or resolves them depends on it.
    Q_PROPERTY(int themesRevision READ themesRevision NOTIFY themesChanged)
    // --- Keyboard ---
    // [{layout, variant}] in the chosen order; the first is the starting one.
    Q_PROPERTY(QVariantList keyboardLayouts READ keyboardLayouts NOTIFY keyboardChanged)
    Q_PROPERTY(int repeatDelay READ repeatDelay WRITE setRepeatDelay NOTIFY keyboardChanged)
    Q_PROPERTY(int repeatRate READ repeatRate WRITE setRepeatRate NOTIFY keyboardChanged)
    // Keyboard > Typing's keys (docs/keyboard.md §6): each a value of
    // keyboardoptions.h's controls, or "custom" for an option of vela.conf
    // they don't offer. keyboardOptions: all the XKB options, as the
    // compositor gets them.
#define VELA_KEY_OPTION(name, setter, control)                                                                         \
    Q_PROPERTY(QString name READ name WRITE setter NOTIFY keyboardChanged)                                             \
    QString name() const { return vela::keyboardoptions::value(m_keyboardOptions, KeyControl::control); }              \
    void setter(const QString& value) { setKeyChoice(KeyControl::control, value); }

    VELA_KEY_OPTION(capsKey, setCapsKey, Caps)
    VELA_KEY_OPTION(composeKey, setComposeKey, Compose)
    VELA_KEY_OPTION(cornerKeys, setCornerKeys, Corner)
    VELA_KEY_OPTION(numpadKeys, setNumpadKeys, Numpad)

#undef VELA_KEY_OPTION
    Q_PROPERTY(QString keyboardOptions READ keyboardOptions NOTIFY keyboardChanged)
    // Num Lock when Vela starts: "off", "on" or "last" (docs/keyboard.md §7).
    Q_PROPERTY(QString numLock READ numLock WRITE setNumLock NOTIFY keyboardChanged)
    // caps-lock-osd=: the Caps Lock display on every toggle (docs/keyboard.md §8.3).
    VELA_COMPOSITOR_SETTING(bool, capsLockOsd, setCapsLockOsd, keyboardChanged, "caps-lock-osd")
    // super-opens-start=: the Win key alone opens Start (docs/keyboard.md §10).
    VELA_COMPOSITOR_SETTING(bool, superOpensStart, setSuperOpensStart, keyboardChanged, "super-opens-start")
    // --- Display: night light and games ---
    VELA_COMPOSITOR_SETTING(bool, nightLight, setNightLight, nightLightChanged, "night-light")
    // Kelvin, 1700-6500 (night-light-temperature; the older strength without it).
    Q_PROPERTY(int nightTemperature READ nightTemperature WRITE setNightTemperature NOTIFY nightLightChanged)
    // Whether Night Light uses Vulkan tinting instead of the DRM gamma LUT.
    VELA_COMPOSITOR_SETTING(bool, nightNvidiaFix, setNightNvidiaFix, nightLightChanged, "night-light-nvidia-fix")
    // "no", "sunset" (from sunset to sunrise) or "hours"
    VELA_COMPOSITOR_SETTING(QString, nightSchedule, setNightSchedule, nightLightChanged, "night-light-schedule")
    Q_PROPERTY(QString nightFrom READ nightFrom WRITE setNightFrom NOTIFY nightLightChanged) // "21:00"
    Q_PROPERTY(QString nightTo READ nightTo WRITE setNightTo NOTIFY nightLightChanged)
    // Today's sun times (computed by the compositor), empty if unknown.
    Q_PROPERTY(QString sunset READ sunset NOTIFY nightLightChanged)
    Q_PROPERTY(QString sunrise READ sunrise NOTIFY nightLightChanged)
    VELA_COMPOSITOR_SETTING(bool, tearing, setTearing, accessibilityChanged, "tearing")
    // Variable refresh rate: "no", "games" (fullscreen apps), "always".
    VELA_COMPOSITOR_SETTING(QString, vrr, setVrr, accessibilityChanged, "variable-refresh")
    Q_PROPERTY(QString directScanout READ directScanout WRITE setDirectScanout NOTIFY accessibilityChanged)
    Q_PROPERTY(bool scanoutOverridden READ scanoutOverridden NOTIFY accessibilityChanged)
    // --- Mouse and touchpad (vela.conf) ---
    Q_PROPERTY(int mouseSpeed READ mouseSpeed WRITE setMouseSpeed NOTIFY inputChanged) // 1-20
    VELA_COMPOSITOR_SETTING(bool, mousePrecision, setMousePrecision, inputChanged, "mouse-precision")
    Q_PROPERTY(bool mouseLeftHanded READ mouseLeftHanded WRITE setMouseLeftHanded NOTIFY inputChanged)
    Q_PROPERTY(int wheelLines READ wheelLines WRITE setWheelLines NOTIFY inputChanged)
    Q_PROPERTY(bool hasTouchpad READ hasTouchpad NOTIFY inputChanged) // the compositor says so
    VELA_COMPOSITOR_SETTING(bool, touchpad, setTouchpad, inputChanged, "touchpad")
    VELA_COMPOSITOR_SETTING(bool, touchpadWithMouse, setTouchpadWithMouse, inputChanged, "touchpad-with-mouse")
    Q_PROPERTY(int touchpadSpeed READ touchpadSpeed WRITE setTouchpadSpeed NOTIFY inputChanged)
    VELA_COMPOSITOR_SETTING(bool, touchpadTap, setTouchpadTap, inputChanged, "touchpad-tap")
    VELA_COMPOSITOR_SETTING(bool, touchpadNatural, setTouchpadNatural, inputChanged, "touchpad-natural-scroll")
    // "app", "desktop" or "no"
    VELA_COMPOSITOR_SETTING(QString, threeFingers, setThreeFingers, inputChanged, "touchpad-three-fingers")
    VELA_COMPOSITOR_SETTING(QString, fourFingers, setFourFingers, inputChanged, "touchpad-four-fingers")
    // --- Touchscreens and pens (vela.conf) ---
    VELA_COMPOSITOR_SETTING(bool, touchscreen, setTouchscreen, inputChanged, "touchscreen")
    Q_PROPERTY(QString touchscreenOutput READ touchscreenOutput WRITE setTouchscreenOutput NOTIFY inputChanged)
    VELA_COMPOSITOR_SETTING(bool, touchHold, setTouchHold, inputChanged, "touch-hold")
    Q_PROPERTY(int touchHoldTime READ touchHoldTime WRITE setTouchHoldTime NOTIFY inputChanged)
    Q_PROPERTY(int touchDoubleTapTime READ touchDoubleTapTime WRITE setTouchDoubleTapTime NOTIFY inputChanged)
    Q_PROPERTY(int touchTolerance READ touchTolerance WRITE setTouchTolerance NOTIFY inputChanged)
    VELA_COMPOSITOR_SETTING(bool, touchIndicator, setTouchIndicator, inputChanged, "touch-indicator")
    Q_PROPERTY(QVariantMap touchLimits READ touchLimits CONSTANT)
    Q_PROPERTY(QVariantMap touchGestures READ touchGestures NOTIFY inputChanged)

    // --- Clipboard (vela-shell.conf) ---
    VELA_SHELL_SETTING(
        bool, clipboardHistory, setClipboardHistory, clipboardChanged, m_clipboardHistory, "clipboard/history")
    // --- Accessibility ---
    Q_PROPERTY(bool magnifier READ magnifier WRITE setMagnifier NOTIFY accessibilityChanged)
    VELA_COMPOSITOR_SETTING(int, magnifierStep, setMagnifierStep, accessibilityChanged, "magnifier-step")
    VELA_COMPOSITOR_SETTING(bool, colorFilter, setColorFilter, accessibilityChanged, "color-filters")
    // grayscale, deuteranopia, protanopia, tritanopia
    VELA_COMPOSITOR_SETTING(QString, colorFilterKind, setColorFilterKind, accessibilityChanged, "color-filter")
    VELA_COMPOSITOR_SETTING(
        bool, colorFilterShortcut, setColorFilterShortcut, accessibilityChanged, "color-filters-shortcut")
    VELA_COMPOSITOR_SETTING(bool, stickyKeys, setStickyKeys, accessibilityChanged, "sticky-keys")
    VELA_COMPOSITOR_SETTING(bool, animationEffects, setAnimationEffects, accessibilityChanged, "animation-effects")
    // Percent of Vela's animation durations (100: Vela's).
    Q_PROPERTY(int animationDuration READ animationDuration WRITE setAnimationDuration NOTIFY accessibilityChanged)

#undef VELA_SHELL_SETTING
#undef VELA_COMPOSITOR_SETTING

    enum class WatchMode {
        Eager,
        Deferred,
    };

    explicit Preferences(QObject* parent = nullptr, WatchMode watchMode = WatchMode::Eager);
    void startWatching();

    QString wallpaper() const { return m_wallpaper; }
    QString defaultWallpaper() const { return vela::defaults::wallpaper(); }
    QStringList recentWallpapers() const { return m_recentWallpapers; }
    QStringList systemWallpapers() const;
    Q_INVOKABLE void setWallpaper(const QString& pathOrUrl);
    QString lockWallpaper() const { return m_lockWallpaper; }
    bool lockWallpaperPending() const { return m_lockWallpaperState == LockWallpaperState::Pending; }
    bool lockWallpaperInvalid() const { return m_lockWallpaperState == LockWallpaperState::Invalid; }
    Q_INVOKABLE void setLockWallpaper(const QUrl& file);

    QColor accent() const { return m_accent; }
    void setAccent(const QColor& color);
    QString accentSource() const { return m_accentSource; }
    void setAccentSource(const QString& source);

    QString appTheme() const { return m_appTheme; }
    void setAppTheme(const QString& theme);
    QString shellTheme() const { return m_shellTheme; }
    void setShellTheme(const QString& theme);
    bool light() const { return m_appTheme == QLatin1String("light"); }
    QString systemFont() const;
    QString systemFontChoice() const;
    QString defaultSystemFont() const;
    QStringList systemFonts() const;
    void setSystemFont(const QString& family);
    QString iconTheme() const;
    QString iconThemeChoice() const;
    QVariantList iconThemeChoices() const;
    // The themes offered (their directory names), without "".
    QStringList iconThemes() const;
    // "" goes back to the system's default.
    void setIconTheme(const QString& theme);
    QString cursorTheme() const;
    QString cursorThemeChoice() const;
    QVariantList cursorThemeChoices() const;
    QStringList cursorThemes() const;
    int cursorSize() const;
    QList<int> cursorSizes() const;
    bool cursorSizeChosen() const;
    Q_INVOKABLE void resetCursorSize();
    void setCursorSize(int size);
    // The theme's size nearest to `size` (8-256 when its sizes are unknown),
    // and the next one up or down from `from`: the size field's steps.
    Q_INVOKABLE int nearestCursorSize(int size) const;
    Q_INVOKABLE int steppedCursorSize(int from, int direction) const;
    // "" goes back to the system's default. The size moves to the new
    // theme's nearest when the theme isn't drawn at it.
    void setCursorTheme(const QString& theme);
    // The installed fonts and themes looked for again (the Themes page asks
    // when it opens): they are read once, not at every look.
    Q_INVOKABLE void refreshDesktopThemes();

    QString taskbarPosition() const { return m_taskbar.position; }
    void setTaskbarPosition(const QString& position);
    QString taskbarWindowsFrom() const { return m_taskbar.windowsFrom; }
    void setTaskbarWindowsFrom(const QString& value);
    QString taskbarAppsOn() const { return m_taskbar.appsOn; }
    void setTaskbarAppsOn(const QString& value);
    QString taskbarClickActive() const { return m_taskbar.clickActive; }
    void setTaskbarClickActive(const QString& value);
    QStringList taskbarTrayShown() const { return m_taskbar.trayShown; }
    // On the taskbar (at its end) or in the drawer.
    Q_INVOKABLE void setTrayIconShown(const QString& key, bool shown);
    QString superNumberKeys() const { return m_superNumberKeys; }
    void setSuperNumberKeys(const QString& mode);
    bool clock24() const { return m_clock.use24; }
    void setClock24(bool on);
    QString dateOrder() const { return m_dateOrder; }
    void setDateOrder(const QString& order);
    QString timeFormat() const;
    QString startIcon() const { return m_startIcon; }
    QString startIconSource() const { return m_startIconSource; }
    QString distributionName() const { return m_distribution.name; }
    QString distributionLogo() const { return m_distribution.logo; }
    // kind: "vela", "distribution" or "picture"; for "picture", the file
    // (a path or a file:// URL; without one, the picture chosen before).
    Q_INVOKABLE void setStartIcon(const QString& kind, const QString& picture = QString());
    // The logo and the Start icon found again: once the icon theme is set
    // (Vela.Controls) and whenever it changes, a logo may be only there.
    void refreshStartIcon();
    QStringList startShortcuts() const { return m_startShortcuts; }
    QStringList startLetterFilter() const { return m_startLetterFilter; }
    Q_INVOKABLE void setStartShortcut(const QString& id, bool on);
    Q_INVOKABLE void setStartLetterOption(const QString& id, bool on);
    QStringList startHidden() const { return m_startHidden; }
    // "Show": the app back in Start.
    Q_INVOKABLE void showInStart(const QString& desktopId);
    // "Clear": Start forgets the launches made until now (start/usageClearedAt).
    Q_INVOKABLE void clearAppUsage();
    QStringList hiddenMenuEntries() const { return m_hiddenMenuEntries; }
    // Hides or shows again one entry, or several at once (a group's).
    Q_INVOKABLE void setMenuEntriesHidden(const QStringList& keys, bool hidden);
    // Every entry back.
    Q_INVOKABLE void showAllMenuEntries();

    bool batteryNotify() const { return m_batteryNotify; }
    void setBatteryNotify(bool on);
    int batteryLowLevel() const { return m_batteryLowLevel; }
    void setBatteryLowLevel(int percent);
    QVariantList batteryLowLevels() const;
    bool deviceBatteryNotify() const { return m_deviceBatteryNotify; }
    void setDeviceBatteryNotify(bool on);

    int screenOffMinutes() const { return m_screenOffMinutes; }
    void setScreenOffMinutes(int minutes);
    QVariantList languages() const;
    QString secretBackend() const { return m_secretBackend; }
    bool secretBackendConfigured() const { return m_secretBackendConfigured; }
    bool anySecretBackendInstalled() const;
    bool secretBackendInstalled() const;
    bool secretBackendChoiceNeeded() const;
    // Check both choices separately before presenting first-login options.
    Q_INVOKABLE bool isSecretBackendInstalled(const QString& backend) const;
    QString credentialStatus() const;
    QString activeSecretBackend() const;
    void setSecretBackend(const QString& backend);
    QString visualTheme() const { return m_visualTheme; }
    int themesRevision() const { return m_themesRevision; }
    void setVisualTheme(const QString& theme);
    // A theme as the shell would use it, with the surfaces' chosen styles
    // over it, without choosing it (the preview): { installed, tokens,
    // problems: [{ kind, file, line, key, value }] (the theme's problems),
    // layoutFromStyle: the taskbar style chosen sets the bar's layout in
    // Vela's mode }.
    Q_INVOKABLE QVariantMap resolveTheme(const QString& name) const;
    QVariantMap surfaceStyles() const { return m_surfaceStyles; }
    // surface: "taskbar", "startmenu" or "notifications"; style "" for none.
    Q_INVOKABLE void setSurfaceStyle(const QString& surface, const QString& style);
    // A surface's styles with their pictures: { name, text, author, images };
    // the themes with theirs for surface "".
    Q_INVOKABLE QVariantList styleGallery(const QString& surface) const;
    // A surface as a theme draws it, without styles: { images: its pictures'
    // URLs, from: the theme they show, the theme's or one it builds on }.
    Q_INVOKABLE QVariantMap themeSurfacePictures(const QString& theme, const QString& surface) const;
    // Vela Official and no styles: Vela's own look.
    Q_INVOKABLE void resetThemes();
    // What a theme ("") or a surface's style is called, "" if not installed.
    Q_INVOKABLE QString displayName(const QString& surface, const QString& name) const;
    // Opens where your own themes ("") or a surface's styles go in the file
    // manager, made first if it isn't there.
    Q_INVOKABLE void openThemesFolder(const QString& surface);
    // A theme and each surface's style ({ taskbar, startmenu, notifications },
    // "" for none) in one write of vela.conf: Reset's Undo.
    Q_INVOKABLE void setThemeAndStyles(const QString& theme, const QVariantMap& styles);

    QVariantList keyboardLayouts() const { return m_layouts; }
    Q_INVOKABLE void addKeyboardLayout(const QString& layout, const QString& variant);
    Q_INVOKABLE void removeKeyboardLayout(int index);
    Q_INVOKABLE void moveKeyboardLayoutUp(int index);
    int repeatDelay() const { return m_repeatDelay; }
    QString keyboardOptions() const { return m_keyboardOptions.join(u','); }
    QString numLock() const { return m_numLock; }
    void setNumLock(const QString& mode);
    void setRepeatDelay(int ms);
    int repeatRate() const { return m_repeatRate; }
    void setRepeatRate(int perSecond);

    int nightTemperature() const { return m_nightTemperature; }
    void setNightTemperature(int kelvin);
    QString nightFrom() const { return m_nightFrom; }
    void setNightFrom(const QString& time);
    QString nightTo() const { return m_nightTo; }
    void setNightTo(const QString& time);
    QString sunset() const { return m_sunset; }
    QString sunrise() const { return m_sunrise; }
    QString directScanout() const { return m_directScanout; }
    void setDirectScanout(const QString& mode);
    bool scanoutOverridden() const { return m_scanoutOverridden; }

    bool magnifier() const { return m_magnifier; }
    void setMagnifier(bool on);
    int animationDuration() const { return m_animationDuration; }
    void setAnimationDuration(int percent);

    int mouseSpeed() const { return m_mouseSpeed; }
    void setMouseSpeed(int value);
    bool mouseLeftHanded() const { return m_mouseLeftHanded; }
    void setMouseLeftHanded(bool on);
    int wheelLines() const { return m_wheelLines; }
    void setWheelLines(int lines);
    bool hasTouchpad() const { return m_hasTouchpad; }
    int touchpadSpeed() const { return m_touchpadSpeed; }
    void setTouchpadSpeed(int value);

    QString touchscreenOutput() const { return m_touchscreenOutput; }
    void setTouchscreenOutput(const QString& value);
    int touchHoldTime() const { return m_touchHoldTime; }
    void setTouchHoldTime(int value);
    int touchDoubleTapTime() const { return m_touchDoubleTapTime; }
    void setTouchDoubleTapTime(int value);
    int touchTolerance() const { return m_touchTolerance; }
    void setTouchTolerance(int value);
    QVariantMap touchLimits() const;
    QVariantMap touchGestures() const { return m_touchGestures; }
    Q_INVOKABLE void setTouchGesture(const QString& key, const QString& action);

    // "Clear clipboard data": the history (except pinned items), in the shell.
    Q_INVOKABLE void clearClipboard();

    // Set when a shell or compositor write fails. Shown values stay saved values.
    Q_PROPERTY(QString saveError READ saveError NOTIFY saveErrorChanged)
    QString saveError() const { return m_saveError; }

    // Rereads everything (the shell or another program may have changed
    // something).
    Q_INVOKABLE void reload();

signals:
    void wallpaperChanged();
    void lockScreenChanged();
    void lockWallpaperStateChanged();
    // Only the latest selection reports its result. Write failures use saveError.
    void lockWallpaperChecked(bool readable);
    void accentChanged();
    void appThemeChanged();
    void desktopThemesChanged();
    void taskbarChanged();
    void desktopChanged();
    void menusChanged();
    void startChanged();
    void clockChanged();
    void doNotDisturbChanged();
    void batteryChanged();
    void idleChanged();
    void languageChanged();
    void secretBackendChanged();
    void visualThemeChanged();
    void themesChanged();
    void keyboardChanged();
    void nightLightChanged();
    void inputChanged();
    void clipboardChanged();
    void accessibilityChanged();
    void saveErrorChanged();

private:
    static QString asText(bool on) { return on ? QStringLiteral("yes") : QStringLiteral("no"); }
    static QString asText(int value) { return QString::number(value); }
    static const QString& asText(const QString& value) { return value; }

    // Notify the bindings even on a failed write, so they show the restored value.
    template <typename T> void setShellValue(T& slot, const T& value, const QString& key, Changed notify)
    {
        if (slot != value) {
            if (setShell(key, value)) {
                slot = value;
            }
            (this->*notify)();
        }
    }

    template <typename T>
    void setCompositorValue(
        T& slot, const T& value, const QString& key, const QString& text, Changed notify = &Preferences::inputChanged)
    {
        if (slot != value) {
            const auto previous = slot;
            slot = value;
            keepOrRestore(saveCompositor({ { key, text } }), slot, previous);
            (this->*notify)();
        }
    }
    void setShellChoice(QString& slot, const QString& value, const QString& key, Changed notify,
        std::initializer_list<const char*> choices);
    bool setShell(const QString& key, const QVariant& value);
    bool saveShell(const QList<QPair<QString, QVariant>>& changes);
    // The same write, the changes made by `edit` on the file as read under
    // its lock (a list another writer may have changed meanwhile).
    // A superseded edit can decline the locked snapshot without writing
    // or changing the last save error.
    bool saveShell(
        const std::function<void(QSettings&)>& edit, const std::function<bool(const QSettings&)>& applies = {});
    // Writes the user's KDE file ("kdeglobals", "kcminputrc"), tells KDE
    // apps, and shows a save error on failure.
    bool saveKde(const QString& file, const QList<vela::kde::Entry>& entries);
    // A new cursor theme or size written: the compositor, KDE apps and the
    // session's other apps told.
    void cursorChanged();
    void loadShell(const QSettings& settings);
    void setStartOption(QStringList& current, const QStringList& known, const QString& key, const QString& id, bool on,
        const QStringList& empty = {});
    // vela.conf: reread, only these keys changed, then "reload-config".
    // False when the file could not be opened, written or committed.
    bool saveCompositor(const QList<QPair<QString, QString>>& changes);
    void setClampedNumber(int& slot, int requested, int value, const QString& key, Changed notify);
    bool markPowerDefaults();
    void noteSaveFailure();
    void publishSaveError();
    void clearSaveError();
    template<typename T>
    void keepOrRestore(bool saved, T& slot, const T& previous)
    {
        if (!saved && !m_restoredFromFile) {
            slot = previous;
        }
        m_restoredFromFile = false;
    }
    QStringList currentKeyboardOptions() const;
    void reloadCompositor(); // vela.conf and the compositor's state
    void readTouchSettings();

    void queryCompositor(); // night light, magnifier...: the current state
    void watchConfig();
    void attachExternalWatchers();
    void watchThemes();
    bool saveLayouts();
    QString m_saveError;
    bool m_shellSaveFailed = false;
    bool m_compositorSaveFailed = false;
    QString m_kdeSaveFailed; // kdeglobals or kcminputrc, when its last write failed
    // The installed fonts and themes, read once (refreshDesktopThemes()).
    struct InstalledTheme {
        QString dir; // the directory's name: what is written
        QString name; // index.theme's Name, else the directory's
        bool hidden = false; // Hidden=true: a fallback, not offered unless chosen
    };
    static QList<InstalledTheme> scanThemes(const std::function<bool(const QString&)>& accept);
    const QList<InstalledTheme>& installedIconThemes() const;
    const QList<InstalledTheme>& installedCursorThemes() const;
    QList<int> cursorSizesOf(const QString& theme) const;
    mutable std::optional<QList<InstalledTheme>> m_iconThemeCache;
    mutable std::optional<QList<InstalledTheme>> m_cursorThemeCache;
    mutable std::optional<QStringList> m_fontCache;
    mutable QHash<QString, QList<int>> m_cursorSizeCache;
    // KDE's files changed elsewhere (KDE's settings, another Settings):
    // desktopThemesChanged only when what the page shows did.
    QStringList desktopSnapshot() const;
    void announceDesktopThemes();
    void checkDesktopThemes();
    void watchKde();
    QFileSystemWatcher m_kdeWatcher;
    QTimer m_kdeDebounce;
    QStringList m_desktopSnapshot;
    bool m_watchingExternal = false;
    bool m_restoredFromFile = false;
    bool m_reportingSaveFailure = false;

    QString m_wallpaper;
    QString m_lockWallpaper;
    // Validation survives navigation away from the lock screen page.
    enum class LockWallpaperState { Idle, Pending, Invalid };
    void setLockWallpaperState(LockWallpaperState state);
    void finishLockWallpaper(quint64 request, const QString& path, const QVariant& previous, bool readable);
    LockWallpaperState m_lockWallpaperState = LockWallpaperState::Idle;
    quint64 m_lockWallpaperRequest = 0;
    bool m_lockMediaControls = false;
    QStringList m_recentWallpapers;
    QColor m_accent;
    QString m_accentSource = QStringLiteral("theme");
    QString m_appTheme;
    QString m_shellTheme;
    vela::taskbar::Settings m_taskbar;
    QString m_superNumberKeys = QStringLiteral("apps");
    bool m_desktopIcons = true;
    QStringList m_hiddenMenuEntries;
    bool m_startPinned = true;
    QStringList m_startShortcuts;
    QStringList m_startLetterFilter;
    QStringList m_startHidden;
    bool m_rememberAppUsage = true;
    QString m_startIcon = QStringLiteral("vela");
    QString m_startIconSource;
    vela::start::Distribution m_distribution;
    vela::clock::Settings m_clock;
    QString m_dateOrder;
    bool m_doNotDisturb = false;
    bool m_silenceWhileSharing = true;
    bool m_batteryNotify = true;
    int m_batteryLowLevel = 20;
    bool m_deviceBatteryNotify = true;
    int m_screenOffMinutes = 10;
    bool m_lockOnIdle = true;
    QString m_language;
    QString m_secretBackend = QStringLiteral("kwallet");
    bool m_secretBackendConfigured = false;
    QString m_visualTheme;
    QVariantMap m_surfaceStyles;
    QVariantList m_layouts;
    int m_repeatDelay = 400;
    // vela.conf's keyboard-options, or the system's while it has none.
    QStringList m_keyboardOptions;
    QString m_numLock = QStringLiteral("off");
    bool m_capsLockOsd = true;
    bool m_superOpensStart = true;
    void setKeyChoice(KeyControl control, const QString& value);
    int m_repeatRate = 30;
    bool m_nightLight = false;
    int m_nightTemperature = 4200;
    bool m_nightNvidiaFix = false;
    QString m_nightSchedule = QStringLiteral("no");
    QString m_nightFrom = QStringLiteral("21:00");
    QString m_nightTo = QStringLiteral("07:00");
    QString m_sunset;
    QString m_sunrise;
    bool m_tearing = true;
    QString m_vrr = QStringLiteral("games");
    QString m_directScanout = QStringLiteral("auto");
    bool m_scanoutOverridden = false;
    bool m_magnifier = false;
    int m_magnifierStep = 100;
    bool m_colorFilter = false;
    QString m_colorFilterKind = QStringLiteral("grayscale");
    bool m_colorFilterShortcut = false;
    bool m_stickyKeys = false;
    bool m_animationEffects = true;
    int m_animationDuration = 100;
    int m_mouseSpeed = 10;
    bool m_mousePrecision = true;
    bool m_mouseLeftHanded = false;
    int m_wheelLines = 3;
    bool m_hasTouchpad = false;
    bool m_touchpad = true;
    bool m_touchpadWithMouse = true;
    int m_touchpadSpeed = 10;
    bool m_touchpadTap = true;
    bool m_touchpadNatural = true;
    QString m_threeFingers = QStringLiteral("app");
    QString m_fourFingers = QStringLiteral("desktop");
    bool m_touchscreen = true;
    QString m_touchscreenOutput;
    bool m_touchHold = true;
    int m_touchHoldTime = 0;
    int m_touchDoubleTapTime = 0;
    int m_touchTolerance = 0;
    bool m_touchIndicator = false;
    QVariantMap m_touchGestures;

    bool m_clipboardHistory = false;
    QHash<QString, QString> m_compositor;
    QFileSystemWatcher m_watcher;
    QFileSystemWatcher m_themesWatcher; // themes/ (watchThemes())
    QTimer m_themesDebounce;
    int m_themesRevision = 0;
    QTimer m_debounce;
};

// Sends a command to the compositor (vela-<display>.sock).
void sendToCompositor(const QByteArray& command);
