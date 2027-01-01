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
#include <utility>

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

// Qt 6.7 and 6.8 list equivalent tags but can omit their less specific
// fallbacks. Try every explicit preference before shortening any tag.
inline QStringList withLanguageFallbacks(const QStringList& tags)
{
    QStringList result = tags;
    for (const QString& tag : tags) {
        QString fallback = tag;
        while (fallback.contains(u'-')) {
            fallback.truncate(fallback.lastIndexOf(u'-'));
            if (!result.contains(fallback, Qt::CaseInsensitive)) {
                result.append(fallback);
            }
        }
    }
    return result;
}

inline QString languageForTags(const QStringList& tags, const QStringList& codes)
{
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

inline QString systemLanguage(const QLocale& locale, const QStringList& codes)
{
#if QT_VERSION < QT_VERSION_CHECK(6, 9, 0)
    return languageForTags(withLanguageFallbacks(locale.uiLanguages()), codes);
#else
    return languageForTags(locale.uiLanguages(), codes);
#endif
}

inline QString effective()
{
    const QString chosen = configured();
    return chosen.isEmpty() ? systemLanguage(QLocale::system(), available()) : chosen;
}

// Qt has no English for some regions (Russia, Turkey, China) and would make it
// American, with the month first: international English instead.
inline QLocale inRegion(QLocale::Language language, QLocale::Territory territory)
{
    const QLocale locale(language, territory);
    if (language == QLocale::English && territory != QLocale::AnyTerritory && locale.territory() != territory) {
        return QLocale(QLocale::English, QLocale::World);
    }
    return locale;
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
    return inRegion(locale.language(), QLocale::system().territory());
}

// Loads translation `name` (the :/i18n/<name>_<lang>.qm resource) and keeps
// it in line with vela.conf. Call once, after creating the app.
inline void install(const QString& name, std::function<void()> changed = {})
{
    struct Watcher : QFileSystemWatcher {
        using QFileSystemWatcher::QFileSystemWatcher;
        QTranslator english;
        QTranslator selected;
        QString current;
    };
    auto* watcher = new Watcher(QCoreApplication::instance());
    const QString prefix = QStringLiteral(":/i18n/%1_").arg(name);
    // Qt searches in reverse installation order. Keep the app's English
    // plurals underneath every partial translation, even on live switches.
    const QString english = prefix + QStringLiteral("en.qm");
    if (QFile::exists(english) && watcher->english.load(english)) {
        QCoreApplication::installTranslator(&watcher->english);
    }
    auto apply = [watcher, prefix, changed = std::move(changed)] {
        const QString lang = effective();
        if (lang == watcher->current) {
            return;
        }
        const bool first = watcher->current.isEmpty();
        watcher->current = lang;
        QCoreApplication::removeTranslator(&watcher->selected);
        QLocale::setDefault(localeFor(lang));
        const QString path = prefix + lang + QStringLiteral(".qm");
        if (lang != QLatin1String("en") && QFile::exists(path) && watcher->selected.load(path)
            && !watcher->selected.isEmpty()) {
            QCoreApplication::installTranslator(&watcher->selected);
        }
        if (!first && changed) {
            changed();
        }
    };
    apply();

    // vela.conf is replaced with a rename: the directory is watched too, and
    // the file is added again every time it reappears.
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
