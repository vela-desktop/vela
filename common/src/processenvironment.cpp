// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "processenvironment.h"

#include "kdeconfig.h"

#include <QMap>

#include <mutex>

namespace {
QMap<QByteArray, QByteArray> privateDefaults;
std::mutex environmentMutex;
} // namespace

namespace vela::process {

/** Register an injected default while preserving inherited values, including empty ones. */
void setPrivateEnvironmentDefault(const char* name, const QByteArray& value)
{
    const std::lock_guard lock(environmentMutex);
    if (!qEnvironmentVariableIsSet(name) && qputenv(name, value)) {
        privateDefaults.insert(name, value);
    }
}

/** Copy the current environment and remove only unchanged defaults owned by Vela. */
QProcessEnvironment externalProcessEnvironment()
{
    const std::lock_guard lock(environmentMutex);
    auto environment = QProcessEnvironment::systemEnvironment();
    for (auto it = privateDefaults.cbegin(); it != privateDefaults.cend(); ++it) {
        const QString name = QString::fromLatin1(it.key());
        if (environment.contains(name) && environment.value(name) == QString::fromLocal8Bit(it.value())) {
            environment.remove(name);
        }
    }
    // The pointer chosen in Settings (or KDE), for apps that load their own
    // cursor: GTK 3, SDL, X11 toolkits. Read at every launch, so the next app
    // has a new choice (docs/system-appearance.md §6).
    const vela::kde::ConfiguredCursor cursor = vela::kde::configuredCursor();
    if (cursor.theme) {
        environment.insert(QStringLiteral("XCURSOR_THEME"), *cursor.theme);
    }
    if (cursor.size) {
        environment.insert(QStringLiteral("XCURSOR_SIZE"), QString::number(*cursor.size));
    }
    return environment;
}

} // namespace vela::process
