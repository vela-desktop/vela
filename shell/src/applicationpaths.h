// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QDir>
#include <QStandardPaths>
#include <QStringList>

namespace vela {

inline QString flatpakDataLocation(const QString& installation)
{
    if (!QDir::isAbsolutePath(installation)) {
        return {};
    }
    return QDir::cleanPath(installation + QStringLiteral("/exports/share"));
}

inline QString flatpakUserDataLocation()
{
    const QString home = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    return flatpakDataLocation(qEnvironmentVariable("FLATPAK_USER_DIR", home + QStringLiteral("/flatpak")));
}

inline QString flatpakSystemDataLocation()
{
    return flatpakDataLocation(qEnvironmentVariable("FLATPAK_SYSTEM_DIR", QStringLiteral("/var/lib/flatpak")));
}

// Installing Flatpak after login cannot update the shell's XDG_DATA_DIRS.
// Keep every inherited location in order, including extra installations,
// then supply missing exports even before their directories exist.
inline QStringList applicationDataLocations()
{
    QStringList data = QStandardPaths::standardLocations(QStandardPaths::GenericDataLocation);
    for (const QString& path : { flatpakUserDataLocation(), flatpakSystemDataLocation() }) {
        if (!path.isEmpty()) {
            data.append(path);
        }
    }
    data.removeDuplicates();
    return data;
}

} // namespace vela
