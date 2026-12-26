// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QString>

#include <algorithm>

// The theme icon for a battery's charge (issue #331): icon themes name their
// levels in different ways, so this is a list of names for the icon provider
// ("a|b|c", common/src/iconprovider.h), which draws the first one the theme
// has. The shell's and Settings' battery (SystemStatus) and the headsets
// (vela-audio's outputs) use it.
namespace vela::battery {

// `percent` 0–100, drawn to the nearest ten (the percentage written beside
// it says the rest); `charging` covers a full battery on its charger too.
inline QString iconName(int percent, bool charging)
{
    const int charge = std::clamp(percent, 0, 100);
    const int level = (charge + 5) / 10 * 10;
    const QString suffix = charging ? QStringLiteral("-charging") : QString();
    // Breeze: battery-000 … battery-100, by tens.
    const QString tens = QStringLiteral("battery-%1").arg(level, 3, 10, QLatin1Char('0')) + suffix;
    // Adwaita: battery-level-0 … 100-symbolic; full and charging is
    // "-charged" (it has no battery-level-100-charging).
    const QString levels = charging && level == 100
        ? QStringLiteral("battery-level-100-charged-symbolic")
        : QStringLiteral("battery-level-%1").arg(level) + suffix + QStringLiteral("-symbolic");
    // Every other theme: the freedesktop names, at UPower's thresholds.
    const QString named = charge < 10 ? QStringLiteral("battery-caution")
        : charge < 30                 ? QStringLiteral("battery-low")
        : charge < 60                 ? QStringLiteral("battery-good")
                                      : QStringLiteral("battery-full");
    return tens + u'|' + levels + u'|' + named + suffix;
}

} // namespace vela::battery
