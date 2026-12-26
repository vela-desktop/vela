// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QDir>
#include <QFile>
#include <QTemporaryDir>

namespace vela::test {

/** Write the private vela.conf (and the expressive theme, when asked) under `home`'s config/. */
inline bool writeConfig(const QTemporaryDir& home, bool slowAnimations = true)
{
    const QString vela = home.filePath(QStringLiteral("config/vela"));
    QDir().mkpath(vela);
    QFile conf(vela + QStringLiteral("/vela.conf"));
    if (!conf.open(QIODevice::WriteOnly)) {
        return false;
    }
    if (slowAnimations) {
        conf.write("animation-duration=300\n");
    }
    const QByteArray language = qgetenv("VELA_TEST_LANGUAGE");
    if (language == "it" || language == "en") {
        conf.write("language=" + language + '\n');
    }
    if (qEnvironmentVariable("VELA_TEST_ANIMATION_EFFECTS") == QLatin1String("no")) {
        conf.write("animation-effects=no\n");
    }
    // The expressive test themes: the whole look, or one of its keys alone
    // (the mixed combinations: each piece inside an otherwise default theme).
    const QString which = qEnvironmentVariable("VELA_TEST_THEME");
    const QByteArray keys = which == QLatin1String("expressive") ? "controls-variant=expressive\n"
                                                                   "motion-variant=expressive\n"
                                                                   "quicksettings-variant=expressive\n"
                                                                   "startmenu-variant=expressive\n"
                                                                   "notifications-variant=expressive\n"
        : which == QLatin1String("controls")                     ? "controls-variant=expressive\n"
        : which == QLatin1String("motion")                       ? "motion-variant=expressive\n"
        : which == QLatin1String("color")                        ? "color-source=wallpaper\n"
        : which == QLatin1String("shell")                        ? "quicksettings-variant=expressive\n"
                                                                   "startmenu-variant=expressive\n"
                                                                   "notifications-variant=expressive\n"
                                                                 : QByteArray();
    if (!keys.isEmpty()) {
        QDir().mkpath(vela + QStringLiteral("/themes"));
        QFile theme(vela + QStringLiteral("/themes/vela-test-expressive.conf"));
        if (!theme.open(QIODevice::WriteOnly)) {
            return false;
        }
        theme.write("# Vela Test Expressive: some of the expressive keys, nothing else\n"
                    "schema-version=1\n"
            + keys);
        conf.write("theme=vela-test-expressive\n");
    }
    if (which == QLatin1String("color")) {
        // The wallpaper's color, as the shell leaves it (mica.h).
        const QString cache = home.filePath(QStringLiteral("cache/vela"));
        QDir().mkpath(cache);
        QFile color(cache + QStringLiteral("/wallpaper-color"));
        if (!color.open(QIODevice::WriteOnly)) {
            return false;
        }
        color.write("#2e7d32\n");
    }
    return true;
}

} // namespace vela::test
