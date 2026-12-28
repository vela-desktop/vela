// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QHash>
#include <QList>
#include <QMetaType>
#include <QObject>
#include <QVariant>
#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>
#include <memory>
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

struct Plan {
    QList<Target> targets;
    std::shared_ptr<std::atomic_bool> claimed = std::make_shared<std::atomic_bool>(false);
};

Plan trashContents(const QString& trashBase);

class TrashSelection final : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    Q_INVOKABLE QString request();

signals:
    void ready(const QString& id, const QVariant& plan, int count);
};

enum class Status { Deleted, Changed, Failed, Partial, Cancelled, Kept, RecordKept };

struct Result {
    QString path;
    Status status = Status::Failed;
    QString recovery;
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

// One private stage per copied tree. Each call claims only the named
// entry. A directory must already be empty, even if a child just arrived.
class SourceCleanup {
public:
    explicit SourceCleanup(const QString& base);
    ~SourceCleanup();
    Result remove(const Target& target, const std::atomic_bool& stop, const std::function<bool()>& published);

private:
    struct Storage;
    std::unique_ptr<Storage> m_storage;
};

// The payload and its .trashinfo form one choice. Keep the pair
// across both worker queues and the interval before Undo.
QList<Target> commandTargets(const QStringList& paths, const QVariant& snapshot, bool restore);
bool removeRecord(const Target& source);
struct BinEntry {
    QString path;
    QString undo;
    Identity record;
};
class BinBatch {
public:
    std::optional<BinEntry> trash(const Target& source);
    bool current(const Target& source) const;
    void unlinked(int pin, quint64 before, quint64 after);
    enum Move { Moved, RecordKept, OtherMount, Failed };
    Move restore(const Target& source, const QString& destination, int parent = -1);

private:
    bool approved(const Target& source, const Identity& observed) const;
    void rememberLink(const Target& source, const Identity& published);
    QHash<QPair<quint64, quint64>, QPair<quint64, quint64>> changes;
};

struct Confirmed {
    struct Entry {
        Target target;
        qsizetype row;
        qsizetype root;
    };
    QList<Entry> accepted;
    QList<Result> results;
};

Confirmed confirm(const Plan& plan, const std::atomic_bool& stop);
using Progress = std::function<void(qsizetype, const QString&)>;
QList<Result> execute(
    Confirmed confirmed, const QString& trashBase, const std::atomic_bool& stop, const Progress& progress);

// An interrupted job never authorizes another deletion. Offer the user the
// surviving folder and its original contents on the next launch.
QStringList recoveryFolders();

} // namespace vela::files::removal

Q_DECLARE_METATYPE(vela::files::removal::Identity)
Q_DECLARE_METATYPE(vela::files::removal::Plan)
