// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "permanentremoval.h"

#include <QObject>
#include <QString>
#include <QStringList>
#include <QThreadPool>
#include <QVariantMap>

// The data of the Properties window (Alt+Enter on the desktop), like Windows:
// type, location, size, dates, attributes, permissions. Folder sizes are
// counted in a thread and arrive later (sizeCounted), so the window opens at
// once.
class FileProperties : public QObject {
    Q_OBJECT

public:
    explicit FileProperties(QObject* parent = nullptr);

    // For one or more files. Also returns "token": the same as sizeCounted's,
    // so counts from different windows don't mix.
    Q_INVOKABLE QVariantMap describe(const QStringList& paths);

    // -1 leaves an attribute alone. An explicit Read-only change sets
    // the write bits after applying permissions. The result separates mode
    // changes from the key for an independent rename in the same Apply.
    Q_INVOKABLE QVariantMap setAttributes(int token, int readOnly, int permissions);
    // "Opens with" → Change: the default app for that file type.
    Q_INVOKABLE void setDefaultApp(const QString& path, const QString& desktopId);
    // Sizes in Windows' format: "1.23 MB (1,290,240 bytes)".
    Q_INVOKABLE QString formatSize(double bytes) const;

signals:
    void sizeCounted(int token, double bytes, double onDisk, int files, int folders);

private:
    struct Entry {
        QString path;
        vela::files::removal::Identity name;
        vela::files::removal::Identity target;
        bool canRename = false;
    };
    QList<Entry> m_entries;
    QThreadPool m_pool;
    int m_token = 0;
};
