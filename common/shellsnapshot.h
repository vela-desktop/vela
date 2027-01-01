// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "privatefile.h"

#include <QDir>
#include <QFileInfo>
#include <QLockFile>
#include <QSettings>
#include <QTemporaryFile>

#include <functional>

namespace vela {

// A staged INI file contains only the user's application overrides.
// Resolve lower-priority values without reading the cached application file.
inline QVariant inheritedShellValue(const QString& key, const QVariant& fallback = {})
{
    QSettings organization(QSettings::UserScope, QStringLiteral("Vela"));
    organization.setFallbacksEnabled(false);
    if (organization.contains(key)) {
        return organization.value(key);
    }
    QSettings system(QSettings::SystemScope, QStringLiteral("Vela"), QStringLiteral("vela-shell"));
    return system.value(key, fallback);
}

// QSettings caches by size and modification time. Parse a private copy
// of the bytes under the writer lock for both ends of a delayed edit.
// The same copy keeps a failed save out of the shared QSettings cache.
struct ShellSnapshot {
    explicit ShellSnapshot(const QString& path)
        : source(path)
        , lock(path + QStringLiteral(".lock"))
    {
    }

    bool open()
    {
        // Never wait on a busy writer on the GUI thread.
        if (!QDir().mkpath(QFileInfo(source).absolutePath()) || !lock.tryLock()) {
            return false;
        }
        QByteArray original;
        if (source.exists()) {
            if (!source.open(QIODevice::ReadOnly)) {
                return false;
            }
            original = source.readAll();
            if (source.error() != QFileDevice::NoError) {
                return false;
            }
            source.close();
        }
        originalSize = original.size();
        if (!temporary.open() || temporary.write(original) != originalSize || !temporary.flush()) {
            return false;
        }
        temporary.close();
        return true;
    }

    enum class Result { Failed, Skipped, Saved };
    // An edit returning false leaves the original bytes untouched.
    static Result save(QSettings& current, const std::function<bool(QSettings&)>& edit);

    QFile source;
    QLockFile lock;
    QTemporaryFile temporary { QDir::tempPath() + QStringLiteral("/vela-settings-XXXXXX.ini") };
    qsizetype originalSize = 0;
};

inline ShellSnapshot::Result ShellSnapshot::save(QSettings& current, const std::function<bool(QSettings&)>& edit)
{
    (void)current.allKeys();
    if (current.status() != QSettings::NoError) {
        return Result::Failed;
    }
    const QString path = current.fileName();
    ShellSnapshot snapshot(path);
    if (!snapshot.open()) {
        return Result::Failed;
    }
    {
        QSettings staged(snapshot.temporary.fileName(), QSettings::IniFormat);
        (void)staged.allKeys(); // reject malformed input before changing it
        if (staged.status() != QSettings::NoError) {
            return Result::Failed;
        }
        if (!edit(staged)) {
            return Result::Skipped;
        }
        staged.sync();
        if (staged.status() != QSettings::NoError) {
            return Result::Failed;
        }
    }
    QFile serialized(snapshot.temporary.fileName());
    if (!serialized.open(QIODevice::ReadOnly)) {
        return Result::Failed;
    }
    QByteArray data = serialized.readAll();
    if (serialized.error() != QFileDevice::NoError) {
        return Result::Failed;
    }
    // QSettings caches by size and timestamp. Ensure equal-size changes
    // made within one timestamp tick are still seen by existing readers.
    if (data.size() == snapshot.originalSize) {
        data.append('\n');
    }
    QSaveFile destination(path);
    if (!vela::openPrivateFile(destination) || destination.write(data) != data.size() || !destination.commit()) {
        return Result::Failed;
    }
    // Another QSettings instance may have pending writes in the shared
    // cache. Let sync take the native writer lock itself if needed.
    snapshot.lock.unlock();
    current.sync();
    return Result::Saved;
}

} // namespace vela
