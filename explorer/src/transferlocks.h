// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Per-filesystem advisory locks shared by all vela-files processes. Transfers
// take shared locks; eject takes exclusive locks through the async UDisks call.
// flock() releases them automatically if either process crashes.

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QList>
#include <QMultiMap>
#include <QSet>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QStringList>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace vela::files {

inline QString canonicalDevice(const QString& device)
{
    const QString path = QFileInfo(device).canonicalFilePath();
    return path.isEmpty() ? device : path;
}

inline bool pathContains(const QString& parent, const QString& child)
{
    return parent == child || child.startsWith(parent == QLatin1String("/")
        ? QStringLiteral("/") : parent + u'/');
}

// Read the kernel list directly. QStorageInfo::mountedVolumes() filters
// some mounts (including /dev/shm) and may open individual mount points.
inline QMultiMap<QString, QString> mountedDevices(const QString& path = QStringLiteral("/proc/self/mounts"))
{
    QMultiMap<QString, QString> mounts;
    QFile table(path);
    if (!table.open(QIODevice::ReadOnly)) {
        return mounts;
    }
    // The first two fields are the device and mount point. Decode a
    // literal backslash last to avoid treating it as another escape.
    const auto decode = [](QByteArray field) {
        field.replace("\\040", " ").replace("\\011", "\t").replace("\\012", "\n");
        field.replace("\\043", "#").replace("\\134", "\\");
        return QFile::decodeName(field);
    };
    for (auto line = table.readLine(); !line.isEmpty(); line = table.readLine()) {
        const auto start = line.indexOf(' ') + 1;
        const auto end = line.indexOf(' ', start);
        if (start > 1 && end > start && line.at(start) == '/') {
            mounts.insert(decode(line.mid(start, end - start)), decode(line.left(start - 1)));
        }
    }
    return mounts;
}

// Check the immediate volumes and mountpoints nested below a recursive source
// or destination (folder merges can touch those nested filesystems too).
inline QStringList transferDevices(const QStringList& sources, const QString& destination,
    const QMultiMap<QString, QString>& mounts = mountedDevices())
{
    QSet<QString> devices;
    QStringList paths = sources;
    paths.append(destination);
    for (const QString& path : paths) {
        // QStorageInfo opens its argument on Linux. Opening a FIFO can
        // block the GUI until another program writes to it. Only a
        // directory needs a volume lookup on its own name.
        const QFileInfo entry(path);
        const QStorageInfo immediate(entry.isDir() ? path
                : entry.isSymLink()                ? QFileInfo(entry.symLinkTarget()).absolutePath()
                                                   : entry.absolutePath());
        if (immediate.isValid() && !immediate.device().isEmpty()) {
            devices.insert(canonicalDevice(QFile::decodeName(immediate.device())));
        }
        if (entry.isSymLink()) {
            // Copying a symlink reads the link itself, not only its target.
            // Keep the filesystem containing that directory protected too.
            const QStorageInfo owner(entry.absolutePath());
            if (owner.isValid() && !owner.device().isEmpty()) {
                devices.insert(canonicalDevice(QFile::decodeName(owner.device())));
            }
            continue;
        }
        const QString root = entry.canonicalFilePath();
        if (root.isEmpty()) {
            continue;
        }
        if (!entry.isDir()) {
            // A file bind mount can be on a different device from its
            // parent. Match the mount table without opening the file.
            const auto [first, last] = mounts.equal_range(root);
            for (auto it = first; it != last; ++it) {
                devices.insert(canonicalDevice(it.value()));
            }
            continue;
        }
        for (auto it = mounts.cbegin(); it != mounts.cend(); ++it) {
            if (pathContains(root, it.key())) {
                devices.insert(canonicalDevice(it.value()));
            }
        }
    }
    QStringList result = devices.values();
    result.sort();
    return result;
}

class DeviceLocks final {
public:
    enum class Mode { Shared, Exclusive };
    DeviceLocks() = default;
    DeviceLocks(const DeviceLocks&) = delete;
    DeviceLocks& operator=(const DeviceLocks&) = delete;
    ~DeviceLocks() { release(); }

    bool acquire(const QStringList& deviceNames, Mode mode)
    {
        release();
        QSet<QString> keys;
        for (const QString& name : deviceNames) {
            if (!name.isEmpty()) {
                keys.insert(canonicalDevice(name));
            }
        }
        if (keys.isEmpty()) {
            return true;
        }
        const QString base = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
        if (base.isEmpty() || !QDir().mkpath(base + QStringLiteral("/vela-transfer-locks"))) {
            return false;
        }
        QStringList names = keys.values();
        names.sort(); // Consistent lock order across processes.
        for (const QString& name : names) {
            const QByteArray key = QCryptographicHash::hash(name.toUtf8(), QCryptographicHash::Sha256).toHex();
            const QByteArray file = QFile::encodeName(base + QStringLiteral("/vela-transfer-locks/"))
                + key + ".lock";
            const int fd = ::open(file.constData(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
            if (fd < 0) {
                release();
                return false;
            }
            if (::flock(fd, (mode == Mode::Shared ? LOCK_SH : LOCK_EX) | LOCK_NB) != 0) {
                ::close(fd);
                release();
                return false;
            }
            m_fds.append(fd);
        }
        return true;
    }

    void release()
    {
        for (const int fd : m_fds) {
            ::close(fd);
        }
        m_fds.clear();
    }

private:
    QList<int> m_fds;
};

} // namespace vela::files
