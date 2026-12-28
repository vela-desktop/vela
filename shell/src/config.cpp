// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "config.h"

#include "batterysettings.h"
#include "defaults.h"
#include "starticon.h"
#include "startshortcuts.h"

#include <QDir>
#include <QFileInfo>
#include <QSettings>

#include <type_traits>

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
    return vela::clock::timeFormat(m_clock.use24);
}

QString Config::clockFormat() const
{
    return vela::clock::timeFormat(m_clock.use24, m_clock.showSeconds);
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
    const QStringList cleaned = vela::taskbar::trayKeys(keys);
    if (cleaned == m_taskbar.trayShown) {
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
    m_taskbar.trayShown = cleaned;
    emit taskbarChanged();
    return true;
}

static QStringList hiddenApps(const QSettings& settings)
{
    QStringList list = settings.value(QStringLiteral("start/hidden")).toStringList();
    list.removeAll(QString());
    list.removeDuplicates();
    return list;
}

bool Config::setStartHidden(const QString& desktopId, bool hidden)
{
    if (desktopId.isEmpty()) {
        return true;
    }
    // From the file, not m_startHidden: Settings may have shown an app
    // again since the last reload, and that must not come back.
    QSettings settings;
    settings.sync();
    QStringList list = hiddenApps(settings);
    if (list.contains(desktopId) == hidden) {
        if (list != m_startHidden) {
            m_startHidden = list;
            emit startHiddenChanged();
        }
        return true;
    }
    if (hidden) {
        list.append(desktopId);
    } else {
        list.removeAll(desktopId);
    }
    if (list.isEmpty()) {
        settings.remove(QStringLiteral("start/hidden")); // not an @Invalid() empty list
    } else {
        settings.setValue(QStringLiteral("start/hidden"), list);
    }
    settings.sync();
    if (settings.status() != QSettings::NoError) {
        return false;
    }
    // At once: the app leaves Start while it is open.
    m_startHidden = list;
    emit startHiddenChanged();
    return true;
}

void Config::reload()
{
    QSettings settings;
    settings.sync(); // rereads what other processes wrote

    // Publish a single value at once. Groups sharing a signal below must
    // finish updating every member before notifying observers.
    const auto update = [this](auto& current, const auto& value, auto changed) {
        if (current == value) {
            return;
        }
        current = value;
        if constexpr (std::is_invocable_v<decltype(changed), Config*>) {
            (this->*changed)();
        } else {
            (this->*changed)(value);
        }
    };
    const auto flag = [&](const char* key, bool fallback) {
        return settings.value(QLatin1String(key), fallback).toBool();
    };

    // VELA_WALLPAPER (for tests) takes precedence over the saved choice.
    QString wallpaper = qEnvironmentVariable("VELA_WALLPAPER");
    if (wallpaper.isEmpty()) {
        wallpaper = settings.value(QStringLiteral("appearance/wallpaper")).toString();
    }
    if (wallpaper.isEmpty() || (!wallpaper.startsWith(u':') && !QFileInfo::exists(wallpaper))) {
        wallpaper = vela::defaults::wallpaper();
    }
    update(m_wallpaper, wallpaper, &Config::wallpaperChanged);
    update(m_taskbar, vela::taskbar::Settings(settings), &Config::taskbarChanged);
    update(m_clock, vela::clock::Settings(settings), &Config::clockChanged);

    const bool startPinned = flag("start/showPinned", true);
    const QString startIconSource = vela::start::icon(settings).source;
    // The same picture, changed in place: a new image under the same name.
    const bool repainted = m_pictureTouched && !startIconSource.isEmpty() && startIconSource == m_startIconSource;
    m_pictureTouched = false;
    const QStringList startShortcuts = vela::start::shortcuts(settings);
    const QStringList startLetterFilter = vela::start::letterFilter(settings);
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

    update(m_primaryOutput, settings.value(QStringLiteral("display/primaryOutput")).toString(),
        &Config::primaryOutputChanged);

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

    update(m_clipboardHistory, flag("clipboard/history", false), &Config::clipboardChanged);
    update(m_startHidden, hiddenApps(settings), &Config::startHiddenChanged);

    const bool rememberUsage = flag("start/rememberUsage", true);
    const qint64 usageClearedAt = settings.value(QStringLiteral("start/usageClearedAt"), 0).toLongLong();
    if (rememberUsage != m_rememberAppUsage || usageClearedAt != m_appUsageClearedAt) {
        m_rememberAppUsage = rememberUsage;
        m_appUsageClearedAt = usageClearedAt;
        emit appUsageChanged();
    }

    update(m_showDesktopIcons, flag("desktop/showIcons", true), &Config::desktopIconsChanged);
    update(m_doNotDisturb, flag("notifications/doNotDisturb", false), &Config::doNotDisturbChanged);
    update(m_silenceWhileSharing, flag("notifications/silenceWhileSharing", true), &Config::silenceWhileSharingChanged);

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
