// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "startletters.h"

#include <QSettings>
#include <QString>
#include <QStringList>

namespace vela::start {

// The shortcuts that can sit beside Start's Power button, in the order they
// always take (docs/start-menu.md §7.2): start/shortcuts in vela-shell.conf
// says which are on; Settings and Files by default.
inline const QStringList& shortcutIds()
{
    static const QStringList ids { QStringLiteral("settings"), QStringLiteral("files"), QStringLiteral("documents"),
        QStringLiteral("downloads"), QStringLiteral("pictures"), QStringLiteral("music"), QStringLiteral("videos"),
        QStringLiteral("home"), QStringLiteral("trash") };
    return ids;
}

inline QStringList defaultShortcuts()
{
    return { QStringLiteral("settings"), QStringLiteral("files") };
}

// Keep the fixed order, ignoring unknown and duplicate entries in the file.
inline QStringList chosen(QStringList ids, const QStringList& saved)
{
    ids.removeIf([&saved](const QString& id) { return !saved.contains(id); });
    return ids;
}

inline QStringList shortcuts(const QSettings& settings)
{
    return chosen(shortcutIds(), settings.value(QStringLiteral("start/shortcuts"), defaultShortcuts()).toStringList());
}

inline QStringList letterFilter(const QSettings& settings)
{
    return chosen(
        letterFilterIds(), settings.value(QStringLiteral("start/letterFilter"), defaultLetterFilter()).toStringList());
}

} // namespace vela::start
