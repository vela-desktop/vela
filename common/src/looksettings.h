// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "accentsource.h"

#include <QHash>

class QFileSystemWatcher;
class QSettings;

namespace vela::look {

// The same application appearance for the Settings portal and Qt Quick.
// No QGuiApplication, font setup, image providers or scene graph required.
struct Settings {
    bool light = false;
    accent::Source accentSource = accent::Source::Theme;
    QColor chosenAccent;
    QColor wallpaperColor;
    QVariantMap theme;
    themes::Choice choice { themes::defaultTheme() };
    themes::Loaded loaded;
    bool animationEffects = true;
    qreal animationDuration = 1.0;

    // A newly started lock may use the fallback colors of a rejected
    // package. Keep them out of the running application's generation.
    struct ReadResult {
        QStringList watchedFiles;
        QVariantMap configuredTheme;
        bool shellLight = false;
        QHash<QString, QString> config;
    };
    ReadResult read(const QSettings& preferences, bool shell, const Settings& previous);
    bool operator==(const Settings&) const = default;
};

void watch(QFileSystemWatcher& watcher, const QStringList& files);

} // namespace vela::look
