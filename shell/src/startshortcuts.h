// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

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

} // namespace vela::start
