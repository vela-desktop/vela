// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QSettings>

namespace vela::taskbar {

// taskbar/position: the edge the taskbar sits on (docs/taskbar.md §11);
// anything else is the default, the bottom.
inline QString position(const QSettings& settings)
{
    const QString value = settings.value(QStringLiteral("taskbar/position")).toString().trimmed().toLower();
    return value == QLatin1String("top") || value == QLatin1String("left") || value == QLatin1String("right")
        ? value
        : QStringLiteral("bottom");
}

inline bool enabled(const QSettings& settings, const QString& key)
{
    const QString value = settings.value(key).toString().trimmed().toLower();
    return value != QLatin1String("false") && value != QLatin1String("0");
}

inline QStringList trayKeys(QStringList keys)
{
    for (QString& key : keys) {
        key = key.trimmed();
    }
    keys.removeAll(QString());
    keys.removeDuplicates();
    return keys;
}

struct Settings {
    QString alignment;
    QString position = QStringLiteral("bottom");
    bool endTask = true;
    bool taskView = true;
    bool allScreens = true;
    bool showDesktopCorner = true;
    QString windowsFrom = QStringLiteral("desktop");
    QString appsOn = QStringLiteral("all");
    QString clickActive = QStringLiteral("previews");
    QStringList trayShown;
    bool attention = true;
    bool badges = true;
    bool progress = true;
    bool numberHints = true;

    Settings() = default;
    explicit Settings(const QSettings& settings)
    {
        alignment = settings.value(QStringLiteral("taskbar/alignment")).toString() == QLatin1String("left")
            ? QStringLiteral("left")
            : QStringLiteral("center");
        position = vela::taskbar::position(settings);
        endTask = settings.value(QStringLiteral("taskbar/endTask"), true).toBool();
        taskView = settings.value(QStringLiteral("taskbar/taskView"), true).toBool();
        allScreens = settings.value(QStringLiteral("taskbar/allScreens"), true).toBool();
        showDesktopCorner = settings.value(QStringLiteral("taskbar/showDesktopCorner"), true).toBool();
        windowsFrom = settings.value(QStringLiteral("taskbar/windowsFrom")).toString() == QLatin1String("all")
            ? QStringLiteral("all")
            : QStringLiteral("desktop");
        appsOn = settings.value(QStringLiteral("taskbar/appsOn")).toString() == QLatin1String("window")
            ? QStringLiteral("window")
            : QStringLiteral("all");
        clickActive = settings.value(QStringLiteral("taskbar/clickActive")).toString() == QLatin1String("next")
            ? QStringLiteral("next")
            : QStringLiteral("previews");
        trayShown = trayKeys(settings.value(QStringLiteral("taskbar/trayShown")).toStringList());
        attention = vela::taskbar::enabled(settings, QStringLiteral("taskbar/attention"));
        badges = vela::taskbar::enabled(settings, QStringLiteral("taskbar/badges"));
        progress = vela::taskbar::enabled(settings, QStringLiteral("taskbar/progress"));
        numberHints = vela::taskbar::enabled(settings, QStringLiteral("taskbar/numberHints"));
    }
    bool operator==(const Settings&) const = default;
};

} // namespace vela::taskbar
