// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "config.h"

#include "../../common/shellsnapshot.h"
#include "../../common/startsettings.h"
#include "../../common/taskbarsettings.h"

#include "batterysettings.h"
#include "clockformat.h"
#include "defaults.h"
#include "starticon.h"
#include "startletters.h"
#include "startshortcuts.h"

#include <QDir>
#include <QFileInfo>
#include <QSettings>

Config::Config(QObject* parent)
    : QObject(parent)
    , m_path(QSettings().fileName())
{
    // Whoever writes the file replaces it (QSaveFile): the directory is
    // watched too, and the file is watched again on every change.
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(100);
    connect(&m_debounce, &QTimer::timeout, this, [this] {
        watch();
        reload();
    });
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, [this](const QString& path) {
        m_pictureTouched |= path == m_watchedPicture;
    });
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, &m_debounce, qOverload<>(&QTimer::start));
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, &m_debounce, qOverload<>(&QTimer::start));
    watch();
    reload();
}

void Config::watch()
{
    const QFileInfo info(m_path);
    // On a new profile the directory isn't there yet: made here, so that
    // Settings' first write is seen (QSettings would make it anyway).
    QDir().mkpath(info.absolutePath());
    if (info.exists() && !m_watcher.files().contains(m_path)) {
        m_watcher.addPath(m_path);
    }
    if (info.dir().exists() && !m_watcher.directories().contains(info.absolutePath())) {
        m_watcher.addPath(info.absolutePath());
    }
}

QString Config::timeFormat() const
{
    return vela::clock::timeFormat(m_clock24);
}

QString Config::clockFormat() const
{
    return vela::clock::timeFormat(m_clock24, m_clockSeconds);
}

void Config::refreshStartIcon()
{
    QSettings settings;
    const QString source = vela::start::icon(settings).source;
    if (source != m_startIconSource) {
        m_startIconSource = source;
        emit startChanged();
    }
    watchPicture();
}

void Config::watchPicture()
{
    // Only a picture's file (a logo may be an icon theme's name); watched
    // again after an editor replaced it, which drops it from the watcher.
    const QString picture = m_startIconSource.startsWith(u'/') ? m_startIconSource : QString();
    if (!m_watchedPicture.isEmpty() && m_watchedPicture != picture) {
        m_watcher.removePath(m_watchedPicture);
    }
    m_watchedPicture = picture;
    if (!picture.isEmpty() && !m_watcher.files().contains(picture)) {
        m_watcher.addPath(picture);
    }
}

bool Config::setTaskbarTrayShown(const QStringList& keys)
{
    QStringList cleaned = keys;
    for (QString& key : cleaned) {
        key = key.trimmed();
    }
    cleaned.removeAll(QString());
    cleaned.removeDuplicates();
    if (cleaned == m_taskbarTrayShown) {
        return true;
    }
    QSettings settings;
    settings.setValue(QStringLiteral("taskbar/trayShown"), cleaned);
    settings.sync();
    if (settings.status() != QSettings::NoError) {
        return false;
    }
    // At once, not after the file watcher's debounce: a dragged icon lands
    // where it was dropped.
    m_taskbarTrayShown = cleaned;
    emit taskbarChanged();
    return true;
}

void Config::setOrbitStart(bool orbit)
{
    if (orbit != m_orbitStart) {
        m_orbitStart = orbit;
        reload();
    }
}

bool Config::setStartHidden(const QString& desktopId, bool hidden)
{
    if (desktopId.isEmpty()) {
        return true;
    }
    // Read under the same lock as Settings so showing one app and hiding
    // another cannot undo each other or affect the other layout.
    QSettings settings;
    const QString key = vela::start::hiddenKey(m_orbitStart);
    QStringList list;
    const auto result = vela::ShellSnapshot::save(settings, [&](QSettings& staged) {
        list = vela::start::stagedList(staged, key);
        list.removeAll(QString());
        list.removeDuplicates();
        if (list.contains(desktopId) == hidden) return false;
        if (hidden) {
            list.append(desktopId);
        } else {
            list.removeAll(desktopId);
        }
        vela::start::saveHidden(staged, key, list);
        return true;
    });
    if (result == vela::ShellSnapshot::Result::Failed) return false;
    if (list != m_startHidden) {
        m_startHidden = list;
        emit startHiddenChanged();
    }
    return true;
}

void Config::reload()
{
    QSettings settings;
    settings.sync(); // rereads what other processes wrote

    // VELA_WALLPAPER (for tests) takes precedence over the saved choice.
    QString wallpaper = qEnvironmentVariable("VELA_WALLPAPER");
    if (wallpaper.isEmpty()) {
        wallpaper = settings.value(QStringLiteral("appearance/wallpaper")).toString();
    }
    if (wallpaper.isEmpty() || (!wallpaper.startsWith(u':') && !QFileInfo::exists(wallpaper))) {
        wallpaper = vela::defaults::wallpaper();
    }
    if (wallpaper != m_wallpaper) {
        m_wallpaper = wallpaper;
        emit wallpaperChanged();
    }

    const QString alignment = settings.value(QStringLiteral("taskbar/alignment")).toString() == QLatin1String("left")
        ? QStringLiteral("left")
        : QStringLiteral("center");
    const QString position = vela::taskbar::position(settings);
    const QString orbitPosition = vela::taskbar::orbitPosition(settings);
    const bool orbitCompact = vela::taskbar::orbitCompact(settings);
    const bool endTask = settings.value(QStringLiteral("taskbar/endTask"), true).toBool();
    const bool taskView = settings.value(QStringLiteral("taskbar/taskView"), true).toBool();
    const bool allScreens = settings.value(QStringLiteral("taskbar/allScreens"), true).toBool();
    const bool showDesktopCorner = settings.value(QStringLiteral("taskbar/showDesktopCorner"), true).toBool();
    const QString taskbarWindowsFrom =
        settings.value(QStringLiteral("taskbar/windowsFrom")).toString() == QLatin1String("all")
        ? QStringLiteral("all")
        : QStringLiteral("desktop");
    const QString taskbarAppsOn = settings.value(QStringLiteral("taskbar/appsOn")).toString() == QLatin1String("window")
        ? QStringLiteral("window")
        : QStringLiteral("all");
    const QString taskbarClickActive =
        settings.value(QStringLiteral("taskbar/clickActive")).toString() == QLatin1String("next")
        ? QStringLiteral("next")
        : QStringLiteral("previews");
    QStringList taskbarTrayShown = settings.value(QStringLiteral("taskbar/trayShown")).toStringList();
    for (QString& key : taskbarTrayShown) {
        key = key.trimmed();
    }
    taskbarTrayShown.removeAll(QString());
    taskbarTrayShown.removeDuplicates();
    const bool taskbarAttention = vela::taskbar::enabled(settings, QStringLiteral("taskbar/attention"));
    const bool taskbarBadges = vela::taskbar::enabled(settings, QStringLiteral("taskbar/badges"));
    const bool taskbarProgress = vela::taskbar::enabled(settings, QStringLiteral("taskbar/progress"));
    const bool taskbarNumberHints = vela::taskbar::enabled(settings, QStringLiteral("taskbar/numberHints"));
    if (alignment != m_taskbarAlignment || position != m_taskbarPosition || endTask != m_endTask
        || orbitPosition != m_orbitPosition || orbitCompact != m_orbitCompact || taskView != m_taskView
        || allScreens != m_taskbarAllScreens || showDesktopCorner != m_showDesktopCorner
        || taskbarWindowsFrom != m_taskbarWindowsFrom || taskbarAppsOn != m_taskbarAppsOn
        || taskbarClickActive != m_taskbarClickActive || taskbarTrayShown != m_taskbarTrayShown
        || taskbarAttention != m_taskbarAttention || taskbarBadges != m_taskbarBadges
        || taskbarProgress != m_taskbarProgress || taskbarNumberHints != m_taskbarNumberHints) {
        m_taskbarAlignment = alignment;
        m_taskbarPosition = position;
        m_orbitPosition = orbitPosition;
        m_orbitCompact = orbitCompact;
        m_endTask = endTask;
        m_taskView = taskView;
        m_taskbarAllScreens = allScreens;
        m_showDesktopCorner = showDesktopCorner;
        m_taskbarWindowsFrom = taskbarWindowsFrom;
        m_taskbarAppsOn = taskbarAppsOn;
        m_taskbarClickActive = taskbarClickActive;
        m_taskbarTrayShown = taskbarTrayShown;
        m_taskbarAttention = taskbarAttention;
        m_taskbarBadges = taskbarBadges;
        m_taskbarProgress = taskbarProgress;
        m_taskbarNumberHints = taskbarNumberHints;
        emit taskbarChanged();
    }

    const bool clockDate = settings.value(QStringLiteral("taskbar/showDate"), true).toBool();
    const bool clock24 = vela::clock::hour24(settings);
    const bool clockSeconds = settings.value(QStringLiteral("taskbar/clockSeconds"), false).toBool();
    const bool notificationCount = settings.value(QStringLiteral("taskbar/notificationCount"), true).toBool();
    if (clockDate != m_clockDate || clock24 != m_clock24 || clockSeconds != m_clockSeconds
        || notificationCount != m_notificationCount) {
        m_clockDate = clockDate;
        m_clock24 = clock24;
        m_clockSeconds = clockSeconds;
        m_notificationCount = notificationCount;
        emit clockChanged();
    }

    const bool startPinned = settings.value(vela::start::showPinnedKey(m_orbitStart), true).toBool();
    const QString startIconSource = vela::start::icon(settings).source;
    // The same picture, changed in place: a new image under the same name.
    const bool repainted = m_pictureTouched && !startIconSource.isEmpty() && startIconSource == m_startIconSource;
    m_pictureTouched = false;
    // The shortcuts beside Power, in the fixed order whatever the file says.
    const QStringList chosen =
        settings.value(vela::start::shortcutsKey(m_orbitStart), vela::start::defaultShortcuts()).toStringList();
    QStringList startShortcuts;
    for (const QString& id : vela::start::shortcutIds()) {
        if (chosen.contains(id)) {
            startShortcuts.append(id);
        }
    }
    const QStringList letterChosen =
        settings.value(QStringLiteral("start/letterFilter"), vela::start::defaultLetterFilter()).toStringList();
    QStringList startLetterFilter;
    for (const QString& id : vela::start::letterFilterIds()) {
        if (letterChosen.contains(id)) {
            startLetterFilter.append(id);
        }
    }
    if (startPinned != m_startPinned || startIconSource != m_startIconSource || repainted
        || startShortcuts != m_startShortcuts || startLetterFilter != m_startLetterFilter) {
        m_startShortcuts = startShortcuts;
        m_startLetterFilter = startLetterFilter;
        m_startPinned = startPinned;
        m_startIconSource = startIconSource;
        m_startIconRevision += repainted ? 1 : 0;
        emit startChanged();
    }
    watchPicture();

    const QString primaryOutput = settings.value(QStringLiteral("display/primaryOutput")).toString();
    if (primaryOutput != m_primaryOutput) {
        m_primaryOutput = primaryOutput;
        emit primaryOutputChanged();
    }

    auto mode = [&](const char* key) {
        return settings.value(QLatin1String(key)).toString() == QLatin1String("light") ? QStringLiteral("light")
                                                                                       : QStringLiteral("dark");
    };
    const QString shellTheme = mode("appearance/shellTheme");
    const QString appTheme = mode("appearance/appTheme");
    if (shellTheme != m_shellTheme || appTheme != m_appTheme) {
        m_shellTheme = shellTheme;
        m_appTheme = appTheme;
        emit themeChanged();
    }

    const bool clipboard = settings.value(QStringLiteral("clipboard/history"), false).toBool();
    if (clipboard != m_clipboardHistory) {
        m_clipboardHistory = clipboard;
        emit clipboardChanged();
    }

    QStringList startHidden = settings.value(vela::start::hiddenKey(m_orbitStart)).toStringList();
    startHidden.removeAll(QString());
    startHidden.removeDuplicates();
    if (startHidden != m_startHidden) {
        m_startHidden = startHidden;
        emit startHiddenChanged();
    }

    const bool rememberUsage = settings.value(QStringLiteral("start/rememberUsage"), true).toBool();
    const qint64 usageClearedAt = settings.value(QStringLiteral("start/usageClearedAt"), 0).toLongLong();
    if (rememberUsage != m_rememberAppUsage || usageClearedAt != m_appUsageClearedAt) {
        m_rememberAppUsage = rememberUsage;
        m_appUsageClearedAt = usageClearedAt;
        emit appUsageChanged();
    }

    const bool desktopIcons = settings.value(QStringLiteral("desktop/showIcons"), true).toBool();
    if (desktopIcons != m_showDesktopIcons) {
        m_showDesktopIcons = desktopIcons;
        emit desktopIconsChanged(desktopIcons);
    }

    const bool dnd = settings.value(QStringLiteral("notifications/doNotDisturb"), false).toBool();
    if (dnd != m_doNotDisturb) {
        m_doNotDisturb = dnd;
        emit doNotDisturbChanged(dnd);
    }

    const bool silence = settings.value(QStringLiteral("notifications/silenceWhileSharing"), true).toBool();
    if (silence != m_silenceWhileSharing) {
        m_silenceWhileSharing = silence;
        emit silenceWhileSharingChanged(silence);
    }

    const bool batteryNotify = vela::battery::notify(settings);
    const int batteryLowLevel = vela::battery::lowLevel(settings);
    const bool deviceBatteryNotify = vela::battery::devices(settings);
    if (batteryNotify != m_batteryNotify || batteryLowLevel != m_batteryLowLevel
        || deviceBatteryNotify != m_deviceBatteryNotify) {
        m_batteryNotify = batteryNotify;
        m_batteryLowLevel = batteryLowLevel;
        m_deviceBatteryNotify = deviceBatteryNotify;
        emit batteryChanged();
    }
}

#include "moc_config.cpp"
