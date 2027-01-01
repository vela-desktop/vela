// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QFileSystemWatcher>
#include <QObject>
#include <QTimer>

// The user's choices the shell follows live: they're in
// ~/.config/Vela/vela-shell.conf, written by the Settings app (or the shell
// itself) and reread here as soon as the file changes. From QML:
// Config.wallpaper, Config.taskbarAlignment... (light or dark, accent and
// icons reach QML through Vela.Controls' Style.)
class Config : public QObject {
    Q_OBJECT
    // The wallpaper: a chosen image, otherwise Vela's.
    Q_PROPERTY(QString wallpaper READ wallpaper NOTIFY wallpaperChanged)
    // "center" or "left", like "Taskbar alignment".
    Q_PROPERTY(QString taskbarAlignment READ taskbarAlignment NOTIFY taskbarChanged)
    // The edge it sits on: "bottom", "top", "left" or "right" (§11 of
    // docs/taskbar.md).
    Q_PROPERTY(QString taskbarPosition READ taskbarPosition NOTIFY taskbarChanged)
    Q_PROPERTY(bool orbitCompact READ orbitCompact NOTIFY taskbarChanged)
    // "End task" in the taskbar buttons' menu.
    Q_PROPERTY(bool endTask READ endTask NOTIFY taskbarChanged)
    // The Task View button on the taskbar.
    Q_PROPERTY(bool taskView READ taskView NOTIFY taskbarChanged)
    // The taskbar on all outputs (like Windows) or only on the main one.
    Q_PROPERTY(QString taskbarWindowsFrom READ taskbarWindowsFrom NOTIFY taskbarChanged)
    Q_PROPERTY(QString taskbarAppsOn READ taskbarAppsOn NOTIFY taskbarChanged)
    Q_PROPERTY(QString taskbarClickActive READ taskbarClickActive NOTIFY taskbarChanged)
    // The notification area's icons on the taskbar, in order, by their
    // StatusNotifierItem key (Tray's `key`); the others are in the drawer
    // (docs/taskbar.md §8).
    Q_PROPERTY(QStringList taskbarTrayShown READ taskbarTrayShown NOTIFY taskbarChanged)
    Q_PROPERTY(bool taskbarAttention READ taskbarAttention NOTIFY taskbarChanged)
    Q_PROPERTY(bool taskbarBadges READ taskbarBadges NOTIFY taskbarChanged)
    Q_PROPERTY(bool taskbarProgress READ taskbarProgress NOTIFY taskbarChanged)
    Q_PROPERTY(bool taskbarNumberHints READ taskbarNumberHints NOTIFY taskbarChanged)
    Q_PROPERTY(bool taskbarAllScreens READ taskbarAllScreens NOTIFY taskbarChanged)
    Q_PROPERTY(QString primaryOutput READ primaryOutput NOTIFY primaryOutputChanged)
    // Clickable right-hand taskbar corner that toggles the desktop.
    Q_PROPERTY(bool showDesktopCorner READ showDesktopCorner NOTIFY taskbarChanged)
    // The taskbar clock's second line, the date (taskbar/showDate).
    Q_PROPERTY(bool clockDate READ clockDate NOTIFY clockChanged)
    // 24-hour or 12-hour (clock/hours), and the seconds in the taskbar's
    // clock (taskbar/clockSeconds): Qt.formatTime() formats for the times
    // Vela shows (timeFormat) and for the taskbar's clock (clockFormat).
    Q_PROPERTY(QString timeFormat READ timeFormat NOTIFY clockChanged)
    Q_PROPERTY(QString clockFormat READ clockFormat NOTIFY clockChanged)
    Q_PROPERTY(bool clockSeconds READ clockSeconds NOTIFY clockChanged)
    // The number of notifications next to the clock
    // (taskbar/notificationCount); "Do not disturb"'s bell shows anyway.
    Q_PROPERTY(bool notificationCount READ notificationCount NOTIFY clockChanged)
    // What the Start button draws (shell/src/starticon.h): the
    // distribution's logo or a picture, "" for Vela's sail.
    Q_PROPERTY(QString startIconSource READ startIconSource NOTIFY startChanged)
    // Goes up when the picture chosen changes in place (edited, replaced):
    // the same source, a new image to load.
    Q_PROPERTY(int startIconRevision READ startIconRevision NOTIFY startChanged)
    // Whether Start shows the pins above all apps in this layout.
    Q_PROPERTY(bool startPinned READ startPinned NOTIFY startChanged)
    // The apps "Hide from Start" took out of the selected layout
    // (docs/start-menu.md §5.4), by desktop id.
    Q_PROPERTY(QStringList startHidden READ startHidden NOTIFY startHiddenChanged)
    // The buttons beside Power (§7.2), in their fixed order.
    Q_PROPERTY(QStringList startShortcuts READ startShortcuts NOTIFY startChanged)
    // start/letterFilter: how a letter of All apps is chosen and let go
    // (startletters.h), in their fixed order.
    Q_PROPERTY(QStringList startLetterFilter READ startLetterFilter NOTIFY startChanged)
    // Clipboard history (Win+V).
    Q_PROPERTY(bool clipboardHistory READ clipboardHistory NOTIFY clipboardChanged)
    // "Choose your mode": "dark" or "light", for the shell (taskbar, menus,
    // panels) and for apps (their windows and title bars).
    Q_PROPERTY(QString shellTheme READ shellTheme NOTIFY themeChanged)
    Q_PROPERTY(QString appTheme READ appTheme NOTIFY themeChanged)

public:
    explicit Config(QObject* parent = nullptr);

    QString wallpaper() const { return m_wallpaper; }
    QString taskbarAlignment() const { return m_taskbarAlignment; }
    QString taskbarPosition() const { return m_orbitTaskbar ? m_orbitPosition : m_taskbarPosition; }
    bool orbitCompact() const { return m_orbitCompact; }
    bool orbitTaskbar() const { return m_orbitTaskbar; }
    void setOrbitTaskbar(bool orbit)
    {
        if (m_orbitTaskbar != orbit) {
            m_orbitTaskbar = orbit;
            Q_EMIT taskbarChanged();
        }
    }
    bool endTask() const { return m_endTask; }
    bool taskView() const { return m_taskView; }
    QString taskbarWindowsFrom() const { return m_taskbarWindowsFrom; }
    QString taskbarAppsOn() const { return m_taskbarAppsOn; }
    QString taskbarClickActive() const { return m_taskbarClickActive; }
    QStringList taskbarTrayShown() const { return m_taskbarTrayShown; }
    // Saves taskbar/trayShown; taskbarChanged follows once written.
    Q_INVOKABLE bool setTaskbarTrayShown(const QStringList& keys);
    void setOrbitStart(bool orbit);
    // Hides an app from Start, or shows it again; false if it couldn't be
    // saved.
    Q_INVOKABLE bool setStartHidden(const QString& desktopId, bool hidden);
    bool taskbarAttention() const { return m_taskbarAttention; }
    bool taskbarBadges() const { return m_taskbarBadges; }
    bool taskbarProgress() const { return m_taskbarProgress; }
    bool taskbarNumberHints() const { return m_taskbarNumberHints; }
    bool taskbarAllScreens() const { return m_taskbarAllScreens; }
    QString primaryOutput() const { return m_primaryOutput; }
    bool showDesktopCorner() const { return m_showDesktopCorner; }
    bool clipboardHistory() const { return m_clipboardHistory; }
    // Start's usage ranking (docs/start-menu.md §4.2): on, and the time
    // "Clear" was last pressed (seconds since the epoch, 0 never).
    bool rememberAppUsage() const { return m_rememberAppUsage; }
    qint64 appUsageClearedAt() const { return m_appUsageClearedAt; }
    bool startPinned() const { return m_startPinned; }
    QStringList startHidden() const { return m_startHidden; }
    QStringList startShortcuts() const { return m_startShortcuts; }
    QStringList startLetterFilter() const { return m_startLetterFilter; }
    QString startIconSource() const { return m_startIconSource; }
    int startIconRevision() const { return m_startIconRevision; }
    bool clockDate() const { return m_clockDate; }
    bool clockSeconds() const { return m_clockSeconds; }
    bool notificationCount() const { return m_notificationCount; }
    QString timeFormat() const;
    QString clockFormat() const;
    bool doNotDisturb() const { return m_doNotDisturb; }
    // Do not disturb by itself while the screen is shared
    // (notifications/silenceWhileSharing, docs/screen-sharing.md §7).
    bool silenceWhileSharing() const { return m_silenceWhileSharing; }
    // The battery notifications (batterysettings.h,
    // docs/battery-notifications.md §6): the PC's battery and its low
    // level in percent, the peripherals'.
    bool batteryNotify() const { return m_batteryNotify; }
    int batteryLowLevel() const { return m_batteryLowLevel; }
    bool deviceBatteryNotify() const { return m_deviceBatteryNotify; }
    QString shellTheme() const { return m_shellTheme; }
    QString appTheme() const { return m_appTheme; }
    // Desktop icons shown (desktop/showIcons): the desktop's own menu writes
    // it too (DesktopModel), Settings > Background here. Only for C++:
    // QML asks Desktop.showIcons.
    bool showDesktopIcons() const { return m_showDesktopIcons; }
    // The Start icon found again (starticon.h): call once the icon theme is
    // set (Vela.Controls) and whenever it changes, a logo may be only there.
    void refreshStartIcon();

signals:
    void wallpaperChanged();
    void taskbarChanged();
    void primaryOutputChanged();
    void doNotDisturbChanged(bool on);
    void silenceWhileSharingChanged(bool on);
    void batteryChanged();
    void themeChanged();
    void clipboardChanged();
    void appUsageChanged();
    void startHiddenChanged();
    void startChanged();
    void clockChanged();
    void desktopIconsChanged(bool shown);

private:
    void reload();
    void watch();

    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    QString m_path;
    QString m_wallpaper;
    QString m_taskbarAlignment;
    QString m_taskbarPosition = QStringLiteral("bottom");
    bool m_orbitTaskbar = false;
    QString m_orbitPosition = QStringLiteral("top");
    bool m_orbitCompact = false;
    QString m_primaryOutput;
    bool m_endTask = true;
    bool m_taskView = true;
    QString m_taskbarWindowsFrom = QStringLiteral("desktop");
    QString m_taskbarAppsOn = QStringLiteral("all");
    QString m_taskbarClickActive = QStringLiteral("previews");
    QStringList m_taskbarTrayShown;
    bool m_taskbarAttention = true;
    bool m_taskbarBadges = true;
    bool m_taskbarProgress = true;
    bool m_taskbarNumberHints = true;
    bool m_taskbarAllScreens = true;
    bool m_showDesktopCorner = true;
    bool m_clipboardHistory = false;
    bool m_rememberAppUsage = true;
    qint64 m_appUsageClearedAt = 0;
    bool m_orbitStart = false;
    bool m_startPinned = true;
    QStringList m_startHidden;
    QStringList m_startShortcuts; // set by reload()
    QStringList m_startLetterFilter; // set by reload()
    QString m_startIconSource;
    int m_startIconRevision = 0;
    // The picture chosen for Start, watched: deleted, the sail; changed, reloaded.
    QString m_watchedPicture;
    bool m_pictureTouched = false;
    void watchPicture();
    bool m_clockDate = true;
    bool m_clock24 = true;
    bool m_clockSeconds = false;
    bool m_notificationCount = true;
    bool m_doNotDisturb = false;
    bool m_silenceWhileSharing = true;
    bool m_batteryNotify = true;
    int m_batteryLowLevel = 20;
    bool m_deviceBatteryNotify = true;
    bool m_showDesktopIcons = true;
    QString m_shellTheme = QStringLiteral("dark");
    QString m_appTheme = QStringLiteral("dark");
};
