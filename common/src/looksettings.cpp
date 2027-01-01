// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "looksettings.h"

#include "defaults.h"
#include "language.h"
#include "mica.h"
#include "themefile.h"
#include "velaconf.h"

#include <QFileSystemWatcher>
#include <QSet>
#include <QSettings>

#include <utility>

namespace vela::look {

Settings::ReadResult Settings::read(const QSettings& preferences, bool shell, const Settings& previous)
{
    const bool shellLight =
        preferences.value(QStringLiteral("appearance/shellTheme")).toString() == QLatin1String("light");
    light = shell ? shellLight
                  : preferences.value(QStringLiteral("appearance/appTheme")).toString() == QLatin1String("light");
    chosenAccent = QColor(preferences.value(QStringLiteral("appearance/accent")).toString());
    if (!chosenAccent.isValid()) {
        chosenAccent = defaults::accent();
    }
    accentSource = accent::sourceFromString(preferences.value(QStringLiteral("appearance/accentSource")).toString());
    wallpaperColor = cachedWallpaperColor();
    const QString path = language::configPath();
    auto config = conf::read(path);
    const conf::Motion motion = conf::motion(config);
    animationEffects = motion.effects;
    animationDuration = motion.duration;

    // Keep the last complete package or the built-in defaults on startup.
    // The preference for less motion is independent of the package.
    const auto requested = themes::configured(path);
    auto candidate = themes::load(requested);
    ReadResult result { candidate.watchedFiles(), candidate.merged(), shellLight, std::move(config) };
    if (candidate.complete(requested)) {
        choice = requested;
        theme = result.configuredTheme;
        loaded = std::move(candidate);
    } else {
        choice = previous.choice;
        loaded = previous.loaded;
        theme = previous.theme;
    }
    return result;
}

void watch(QFileSystemWatcher& watcher, const QStringList& files)
{
    QSet<QString> wanted;
    auto include = [&wanted](const QString& path) {
        if (path.isEmpty()) {
            return;
        }
        const QFileInfo file(path);
        if (file.isFile()) {
            wanted.insert(path);
        }
        // Writers replace the files. A fresh profile can also lack the
        // Vela subdirectory until the first change from Settings.
        QDir dir = file.dir();
        while (!dir.exists() && !dir.isRoot()) {
            dir = QFileInfo(dir.absolutePath()).dir();
        }
        if (!dir.isRoot()) {
            wanted.insert(dir.absolutePath());
        }
    };
    include(QSettings(QStringLiteral("Vela"), QStringLiteral("vela-shell")).fileName());
    include(wallpaperColorCachePath());
    include(language::configPath());
    for (const QString& path : files) {
        include(path);
    }
    for (int i = 0; i < themes::LayerCount; ++i) {
        const auto directories = themes::watchedDirectories(themes::Layer(i));
        for (const QString& dir : directories) {
            wanted.insert(dir);
        }
    }
    const auto paths = watcher.files() + watcher.directories();
    for (const QString& path : paths) {
        if (!wanted.remove(path)) {
            watcher.removePath(path);
        }
    }
    if (!wanted.isEmpty()) {
        watcher.addPaths(wanted.values());
    }
}

} // namespace vela::look
