// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "src/themetypes.h"
#include "shellsnapshot.h"

namespace vela::start {

// The Start style can override the theme and change with the shell's mode.
// Only Orbit has a separate set of items. All other styles keep sharing
// their existing keys (docs/start-menu.md §3).
inline bool isOrbit(const QVariantMap& theme, bool light)
{
    return themes::themed(theme, QStringLiteral("startmenu-variant"), light) == QStringLiteral("orbit");
}

inline QString pinnedKey(bool orbit)
{
    return orbit ? QStringLiteral("start/orbitPinned") : QStringLiteral("start/pinned");
}

inline QString hiddenKey(bool orbit)
{
    return orbit ? QStringLiteral("start/orbitHidden") : QStringLiteral("start/hidden");
}

inline QString showPinnedKey(bool orbit)
{
    return orbit ? QStringLiteral("start/orbitShowPinned") : QStringLiteral("start/showPinned");
}

inline QString shortcutsKey(bool orbit)
{
    return orbit ? QStringLiteral("start/orbitShortcuts") : QStringLiteral("start/shortcuts");
}

inline QStringList stagedList(const QSettings& staged, const QString& key, const QStringList& fallback = {})
{
    // An explicitly empty list is stored as @Invalid(), but still overrides
    // inherited values and built-in defaults.
    return (staged.contains(key) ? staged.value(key) : inheritedShellValue(key, fallback)).toStringList();
}

inline void saveHidden(QSettings& staged, const QString& key, const QStringList& list)
{
    if (list.isEmpty() && inheritedShellValue(key).toStringList().isEmpty()) {
        staged.remove(key);
    } else {
        staged.setValue(key, list);
    }
}

} // namespace vela::start
