// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QDir>
#include <QStandardPaths>
#include <QStringList>

namespace vela {

// Installing Flatpak after login cannot update the shell's XDG_DATA_DIRS.
// Keep every inherited location in order, including extra installations,
// then supply missing exports even before their directories exist.
inline QStringList applicationDataLocations()
{
    QStringList data = QStandardPaths::standardLocations(QStandardPaths::GenericDataLocation);
    const auto addExport = [&data](const QString& installation) {
        if (QDir::isAbsolutePath(installation)) {
            data.append(QDir::cleanPath(installation + QStringLiteral("/exports/share")));
        }
    };
    const QString home = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    addExport(qEnvironmentVariable("FLATPAK_USER_DIR", home + QStringLiteral("/flatpak")));
    // A private XDG data tree must not pick up the host's system catalogue.
    const QString system = data.contains(QStringLiteral("/usr/share")) ? QStringLiteral("/var/lib/flatpak") : QString();
    addExport(qEnvironmentVariable("FLATPAK_SYSTEM_DIR", system));
    data.removeDuplicates();
    return data;
}

} // namespace vela
