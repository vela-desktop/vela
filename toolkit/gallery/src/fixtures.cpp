// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "fixtures.h"
#include "controls.h"
#include "controlsregistration.h"

#include <QDir>
#include <QFile>
#include <QSaveFile>
#include <QSettings>
#include <QtQml/qqml.h>

#include <array>

namespace {

struct Example {
    const char* name;
    const char* file;
};

constexpr std::array examples { Example { "text", "TextExample" }, Example { "controls", "ControlExample" },
    Example { "navigation", "NavigationExample" }, Example { "sheets", "SheetExample" },
    Example { "menus", "MenuExample" }, Example { "dialog", "DialogExample" }, Example { "service", "ServiceExample" },
    Example { "feedback", "FeedbackExample" } };

bool shellMode = false;

bool write(const QString& path, const QByteArray& data)
{
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}

} // namespace

void Fixtures::setShellMode(bool shell)
{
    shellMode = shell;
}

bool Fixtures::shell() const
{
    return shellMode;
}

QStringList Fixtures::cases()
{
    QStringList names;
    for (const auto& example : examples) {
        names.append(QLatin1String(example.name));
    }
    return names;
}

QString Fixtures::component(const QString& name) const
{
    for (const auto& example : examples) {
        if (name == QLatin1String(example.name)) {
            return QLatin1String(example.file) + QStringLiteral(".qml");
        }
    }
    return {};
}

QString Fixtures::source(const QString& name) const
{
    QFile file(QStringLiteral(":/qt/qml/Vela/Gallery/qml/") + component(name));
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString {};
}

bool Fixtures::appearance(
    bool light, bool expressive, bool motion, bool effects, bool large, bool warm, bool italian) const
{
    // Both entry points replace XDG_CONFIG_HOME with their own temporary
    // directory before constructing the application. Exercise the normal
    // resolver, watcher and translators, including independent Shell colors.
    const auto root = qEnvironmentVariable("XDG_CONFIG_HOME");
    const auto folder = root + QStringLiteral("/vela/");
    if (root.isEmpty() || !QDir().mkpath(folder + QStringLiteral("themes"))) {
        return false;
    }
    QByteArray theme("schema-version=1\n");
    if (expressive) {
        theme += "controls-variant=expressive\n";
    }
    if (motion) {
        theme += "motion-variant=expressive\n";
    }
    if (large) {
        theme += "fontCaption=16\nfontBody=20\nfontBodyLarge=22\nfontSubtitle=25\nfontTitle=36\n";
    }
    if (warm) {
        theme += light ? "accent=#a43a21\n" : "accent=#ffaf8c\n";
    }
    QByteArray config("theme=gallery\n");
    config += effects ? "animation-effects=yes\n" : "animation-effects=no\n";
    config += italian ? "language=it\n" : "language=en\n";
    if (!write(folder + QStringLiteral("themes/gallery.conf"), theme)
        || !write(folder + QStringLiteral("vela.conf"), config)) {
        return false;
    }
    QSettings settings(QStringLiteral("Vela"), QStringLiteral("vela-shell"));
    settings.setValue(QStringLiteral("appearance/appTheme"), light != shellMode ? "light" : "dark");
    settings.setValue(QStringLiteral("appearance/shellTheme"), light == shellMode ? "light" : "dark");
    settings.sync();
    StyleForeign::instance->watchAndReload();
    return settings.status() == QSettings::NoError;
}
