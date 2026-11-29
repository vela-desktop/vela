// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "settingscatalog.h"

#include <QObject>
#include <QVariantList>
#include <QVariantMap>

// Settings' pages and its search index for QML (Catalog), from the catalogue
// shared with Start's search (common/src/settingscatalog.h). The texts are in
// English: QML translates them with qsTranslate("SettingsCatalog", ...), so
// that they follow a change of language like its own.
class SettingsPages : public QObject {
    Q_OBJECT
    // id -> {title, parent, file, icon}
    Q_PROPERTY(QVariantMap pages READ pages CONSTANT)
    // [{page, reveal, text, keys}]
    Q_PROPERTY(QVariantList entries READ entries CONSTANT)

public:
    using QObject::QObject;

    QVariantMap pages() const
    {
        QVariantMap out;
        for (const SettingsCatalog::Page& page : SettingsCatalog::pages()) {
            out.insert(QString::fromLatin1(page.id),
                QVariantMap {
                    { QStringLiteral("title"), QString::fromUtf8(page.title) },
                    { QStringLiteral("parent"), QString::fromLatin1(page.parent) },
                    { QStringLiteral("file"), QString::fromLatin1(page.file) },
                    { QStringLiteral("icon"), QString::fromLatin1(page.icon) },
                });
        }
        return out;
    }

    QVariantList entries() const
    {
        QVariantList out;
        for (const SettingsCatalog::Entry& entry : SettingsCatalog::entries()) {
            out.append(QVariantMap {
                { QStringLiteral("page"), QString::fromLatin1(entry.page) },
                { QStringLiteral("reveal"), QString::fromLatin1(entry.reveal) },
                { QStringLiteral("text"), QString::fromUtf8(entry.text) },
                { QStringLiteral("keys"), QString::fromUtf8(entry.keywords) },
            });
        }
        return out;
    }
};
