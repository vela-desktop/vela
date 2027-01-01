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

// Orbit keeps its own horizontal edge, including when a different style
// has a vertical bar. Only a deliberate choice moves the islands down.
inline QString orbitPosition(const QSettings& settings)
{
    const QString value = settings.value(QStringLiteral("taskbar/orbitPosition")).toString().trimmed().toLower();
    return value == QLatin1String("bottom") ? value : QStringLiteral("top");
}

inline bool orbitCompact(const QSettings& settings)
{
    const QString value = settings.value(QStringLiteral("taskbar/orbitCompact")).toString().trimmed().toLower();
    return value == QLatin1String("true") || value == QLatin1String("1");
}

inline bool enabled(const QSettings& settings, const QString& key)
{
    const QString value = settings.value(key).toString().trimmed().toLower();
    return value != QLatin1String("false") && value != QLatin1String("0");
}

}
