// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "fileidentity.h"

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

Q_DECLARE_METATYPE(vela::files::removal::Plan)
