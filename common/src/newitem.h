// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "fileidentity.h"

#include <QPair>

#include <functional>
#include <optional>
#include <sys/types.h>

class QObject;

class QThreadPool;

namespace vela::files {

QString temporaryName(const QString& destination);
bool matchesDirectory(const QByteArray& path, const QPair<quint64, quint64>& identity, bool allowMount = false);

// mkdir returns no handle. Observe this name until the first verified
// lookup. Reuse the inotify fd when building a whole tree.
class DirectoryCreator {
public:
    DirectoryCreator() = default;
    Q_DISABLE_COPY_MOVE(DirectoryCreator)
    ~DirectoryCreator();
    const QString& unverifiedPath() const { return unverified; }
    std::optional<ino_t> create(const QString& path, dev_t device, mode_t mode, bool allowDrop = true);

private:
    bool createdOnce(int watch, const QByteArray& name) const;
    std::optional<ino_t> createInDrop(int fd, const QByteArray& name, dev_t device, mode_t mode);

    int events = -1;
    QString unverified;
};

// Publish from a pinned parent. Capture one observation for both the
// inline editor and Undo, before either host can emit a signal.
removal::Publication newFolder(int parent, const QString& name);
removal::Publication newDocument(int parent, const QString& name);
void copyTemplate(QThreadPool* pool, QObject* owner, int parent, const QString& name, const QString& source,
    const QString& key, std::function<void(const removal::Publication&)> done);
bool stillEmpty(const QString& path, const removal::Identity& created);

struct Rename {
    enum Status { Failed, Changed, Taken, Renamed, Uncertain };
    Status status = Failed;
    removal::Publication item {};
};
Rename renameItem(const QString& path, const QString& name, const QString& key);

} // namespace vela::files
