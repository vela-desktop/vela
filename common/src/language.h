// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Settings > Time & language stores a catalog suffix in vela.conf.
// All apps share the list of built languages. A component that has not
// been translated yet keeps its English UI.
//
// Every app watches vela.conf: when the language changes, the translation is
// reloaded and `changed` retranslates the interface (QQmlEngine::retranslate),
// without restarting anything.

#include "vela_languages.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QLocale>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTranslator>

#include <functional>

namespace vela::language {

inline QString configPath()
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/vela/vela.conf");
}

inline const QStringList& available()
{
    static const QStringList codes = QStringLiteral(VELA_LANGUAGE_CODES).split(u',');
    return codes;
}

// The empty choice follows the system. Never use an arbitrary configuration
// value as a resource path or a gettext directory.
inline QString configured()
{
    QFile file(configPath());
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return {};
    }
    QString value;
    while (!file.atEnd()) {
        const QString line = QString::fromUtf8(file.readLine()).trimmed();
        // "lingua=" is the old name (compositor/src/legacy_names.c).
        if (line.startsWith(QLatin1String("language="))) {
            value = line.mid(9).trimmed();
        } else if (line.startsWith(QLatin1String("lingua="))) {
            value = line.mid(7).trimmed();
        }
    }
    return available().contains(value) ? value : QString();
}

inline QString systemLanguage(const QLocale& locale, const QStringList& codes)
{
    // Qt supplies script and territory fallbacks in preference order.
    const QStringList tags = locale.uiLanguages();
    for (const QString& tag : tags) {
        for (const QString& code : codes) {
            // Vela's historical pt catalog is Brazilian Portuguese only.
            const QString candidate =
                code == QLatin1String("pt") ? QStringLiteral("pt-BR") : QString(code).replace(u'_', u'-');
            if (tag.compare(candidate, Qt::CaseInsensitive) == 0) {
                return code;
            }
        }
        // Weblate uses UN M49 region 150 for European Spanish. Prefer a
        // Spain-specific catalog and never apply this alias to Latin America.
        if (tag.compare(QLatin1String("es-ES"), Qt::CaseInsensitive) == 0) {
            for (const QString& code : codes) {
                if (code == QLatin1String("es_150") || code == QLatin1String("es-150")) {
                    return code;
                }
            }
        }
    }
    return QStringLiteral("en");
}

inline QString effective()
{
    const QString chosen = configured();
    return chosen.isEmpty() ? systemLanguage(QLocale::system(), available()) : chosen;
}

inline QLocale localeFor(const QString& code)
{
    if (code == QLatin1String("pt")) {
        return QLocale(QLocale::Portuguese, QLocale::Brazil);
    }
    const QLocale locale(code);
    if (code.contains(u'_') || code.contains(u'-')) {
        return locale;
    }
    return QLocale(locale.language(), QLocale::system().territory());
}

// Loads translation `name` (the :/i18n/<name>_<lang>.qm resource) and keeps
// it in line with vela.conf. Call once, after creating the app.
inline void install(const QString& name, std::function<void()> changed = {})
{
    struct State {
        QString name;
        std::function<void()> changed;
        QTranslator* translator = nullptr;
        QString current;
    };
    auto* state = new State { name, std::move(changed), nullptr, {} };
    auto apply = [state] {
        const QString lang = effective();
        if (lang == state->current) {
            return;
        }
        const bool first = state->current.isEmpty();
        state->current = lang;
        if (state->translator) {
            QCoreApplication::removeTranslator(state->translator);
            delete state->translator;
            state->translator = nullptr;
        }
        QLocale::setDefault(localeFor(lang));
        // Files also ships English plural forms. Use those when this app
        // does not yet have the selected catalog.
        const QString prefix = QStringLiteral(":/i18n/%1_").arg(state->name);
        const QString path = prefix + lang + QStringLiteral(".qm");
        state->translator = new QTranslator(QCoreApplication::instance());
        const bool translated = QFile::exists(path) && state->translator->load(path) && !state->translator->isEmpty();
        if (translated || (lang != QLatin1String("en") && state->translator->load(prefix + QStringLiteral("en.qm")))) {
            QCoreApplication::installTranslator(state->translator);
        }
        if (!first && state->changed) {
            state->changed();
        }
    };
    apply();

    // vela.conf is replaced with a rename: the directory is watched too, and
    // the file is added again every time it reappears.
    auto* watcher = new QFileSystemWatcher(QCoreApplication::instance());
    const QString path = configPath();
    const QString directory = QFileInfo(path).absolutePath();
    QDir().mkpath(directory);
    watcher->addPath(directory);
    if (QFile::exists(path)) {
        watcher->addPath(path);
    }
    auto refresh = [watcher, path, apply] {
        if (QFile::exists(path) && !watcher->files().contains(path)) {
            watcher->addPath(path);
        }
        apply();
    };
    QObject::connect(watcher, &QFileSystemWatcher::directoryChanged, watcher, refresh);
    QObject::connect(watcher, &QFileSystemWatcher::fileChanged, watcher, refresh);
}

} // namespace vela::language
