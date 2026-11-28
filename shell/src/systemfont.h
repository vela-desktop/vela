// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QFont>
#include <QGuiApplication>
#include <QString>
#include <QStringList>

#include "kdeconfig.h"

// The system font's family for Vela's apps (docs/system-appearance.md §4).
namespace vela::fonts {

// The application font's family as the platform gave it, before Vela first
// made the system font its own (Appearance remembers it then).
inline QString& platformFamily()
{
    static QString family;
    return family;
}

// The family without the user's own choice ("System default" in Settings):
// a Global Theme's or the system's [General] font, else the platform's.
inline QString defaultFamily()
{
    QStringList below = vela::kde::configFiles(QStringLiteral("kdeglobals"));
    below.removeFirst();
    const std::optional<QString> value = vela::kde::read(below, QStringLiteral("General"), QStringLiteral("font"));
    QFont font;
    if (value && font.fromString(*value) && !font.family().isEmpty()) {
        return font.family();
    }
    return platformFamily().isEmpty() ? QGuiApplication::font().family() : platformFamily();
}

} // namespace vela::fonts
