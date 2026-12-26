// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "accentsource.h"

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

    // Return the files to keep watching, including rejected packages.
    QStringList read(const QSettings& preferences, bool shell, const Settings& previous);
    bool operator==(const Settings&) const = default;
};

void watch(QFileSystemWatcher& watcher, const QStringList& files);

} // namespace vela::look
