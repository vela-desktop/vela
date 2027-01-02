// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// The file actions shared by the desktop and Files.
#include "src/permanentremoval.h"

#include <QClipboard>
#include <QDir>
#include <QGuiApplication>
#include <QMimeData>
#include <QMimeDatabase>
#include <QStandardPaths>
#include <QUrl>
#include <QVariantMap>

#include <algorithm>

namespace vela::files {

inline QVariantList templates()
{
    QVariantList out;
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::TemplatesLocation);
    if (dir.isEmpty() || QDir(dir) == QDir::home()) {
        return out;
    }
    static const QMimeDatabase mimes;
    for (const QFileInfo& info : QDir(dir).entryInfoList(QDir::Files, QDir::Name)) {
        const auto key = removal::entryKey(info.absoluteFilePath());
        if (key.isEmpty()) {
            continue;
        }
        out.append(QVariantMap { { QStringLiteral("name"), info.completeBaseName() }, { QStringLiteral("key"), key },
            { QStringLiteral("icon"), mimes.mimeTypeForFile(info).iconName() },
            { QStringLiteral("path"), info.absoluteFilePath() } });
    }
    return out;
}

inline void putFiles(const QStringList& paths, bool cut)
{
    QList<QUrl> urls;
    QByteArray gnome = cut ? "cut" : "copy";
    for (const QString& path : paths) {
        const QUrl url = QUrl::fromLocalFile(path);
        urls.append(url);
        gnome += '\n' + url.toEncoded();
    }
    if (urls.isEmpty()) {
        return;
    }
    auto* mime = new QMimeData;
    mime->setUrls(urls);
    // Like Dolphin and Nautilus: they say whether it's "cut" or "copy".
    mime->setData(QStringLiteral("application/x-kde-cutselection"), cut ? "1" : "0");
    mime->setData(QStringLiteral("x-special/gnome-copied-files"), gnome);
    QGuiApplication::clipboard()->setMimeData(mime);
}

inline bool clipboardIsCut(const QMimeData* mime)
{
    return mime->data(QStringLiteral("application/x-kde-cutselection")) == "1"
        || mime->data(QStringLiteral("x-special/gnome-copied-files")).startsWith("cut");
}

inline bool canPaste()
{
    const QMimeData* mime = QGuiApplication::clipboard()->mimeData();
    if (!mime || !mime->hasUrls()) {
        return false;
    }
    const QList<QUrl> urls = mime->urls();
    return std::any_of(urls.cbegin(), urls.cend(), [](const QUrl& url) { return url.isLocalFile(); });
}

} // namespace vela::files
