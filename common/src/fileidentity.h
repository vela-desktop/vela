// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QMetaType>
#include <QString>

#include <optional>

namespace vela::files::removal {

// Keep the directory entry, including a symlink itself. A JavaScript number
// cannot represent the full inode or the nanosecond timestamps exactly.
struct Object {
    quint64 device = 0;
    quint64 inode = 0;
    quint64 birth = 0;
    bool operator==(const Object&) const = default;
};

struct Identity {
    Object item;
    Object parent;
    quint64 change = 0;

    bool valid() const { return item.inode != 0 && parent.inode != 0; }
    bool operator==(const Identity&) const = default;
    bool sameEntry(const Identity& other) const
    {
        return *this == other || (valid() && item.birth && item == other.item && parent == other.parent);
    }
};

struct Target {
    QString path;
    Identity identity;
    bool orphan = false;
    // Direct Recycle Bin children capture either the record or its
    // absence. A missing capture is never approval for a later record.
    std::optional<Identity> record = std::nullopt;
};

// Enumeration, confirmation checks and removal run outside the GUI thread.
struct Listing {
    qint64 modifiedMs = 0;
    qint64 size = 0;
    bool directory = false;
    bool symlink = false;
};

Object directoryObject(const QString& path);
Object directoryObject(int fd);
QString directoryKey(const Object& id);
QString entryKey(const Identity& id);
QString entryKey(const QString& path);
// Both keys refer to one observation. Selection requires the exact
// change time. Undo tolerates a rename of the same, unedited file.
struct Publication {
    Identity identity;
    QString undo;
};
Publication publication(const QString& path);
Identity trashRecord(const QString& path);
// Mount roots are valid choices for opening a file or directory.
// Keep them out of every removal and publication snapshot.
Identity identifyForOpen(const QString& path, const Object& parent, Listing* listing = nullptr);
Identity identify(const QString& path, const Object& parent, Listing* listing = nullptr);
Identity identify(int fd, const Object& parent);
Identity identify(const QString& path);
// Permissions can change on an owned mount root. Deletion and rename
// still use identify(), which excludes mount roots.
Identity identifyForAttributes(const QString& path);
Identity identifyForAttributes(int fd, const Object& parent);

} // namespace vela::files::removal

Q_DECLARE_METATYPE(vela::files::removal::Identity)
