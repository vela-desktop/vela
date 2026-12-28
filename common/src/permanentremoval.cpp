// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "permanentremoval.h"

#include <QCoreApplication>
#include <QDir>
#include <QPointer>
#include <QThreadPool>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QUuid>

#include <dirent.h>
#include <fcntl.h>
#include <linux/openat2.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <optional>
#include <utility>
#include <vector>

namespace vela::files::removal {
namespace {

class Fd {
public:
    explicit Fd(int value = -1)
        : m_value(value)
    {
    }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& other) noexcept
        : m_value(other.release())
    {
    }
    Fd& operator=(Fd&& other) noexcept
    {
        Fd old(release());
        m_value = other.release();
        return *this;
    }
    ~Fd()
    {
        if (m_value >= 0) {
            ::close(m_value);
        }
    }

    int get() const { return m_value; }
    int release() { return std::exchange(m_value, -1); }
    explicit operator bool() const { return m_value >= 0; }

private:
    int m_value;
};

Fd directory(const QString& path)
{
    return Fd(::open(QFile::encodeName(path).constData(), O_DIRECTORY | O_CLOEXEC | O_PATH));
}

// All descendants are single names read from a directory fd. Do not follow
// symlinks, including dangling links, or cross even a bind mount.
Fd child(int parent, const QByteArray& name, int flags)
{
    struct open_how how { };
    how.flags = flags | O_CLOEXEC | O_NOFOLLOW;
    how.resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS | RESOLVE_NO_XDEV;
    return Fd(int(::syscall(SYS_openat2, parent, name.constData(), &how, sizeof(how))));
}

quint64 timeKey(const struct statx_timestamp& time)
{
    return quint64(time.tv_sec) * 1000000000U + time.tv_nsec;
}

struct Info {
    Object id;
    quint64 change = 0;
    quint64 modified = 0;
    quint64 size = 0;
    quint32 mode = 0;
    quint32 links = 0;
    bool mount = false;
    bool isDir() const { return S_ISDIR(mode); }
    bool operator==(const Info&) const = default;

    // Renaming an entry changes its ctime. Its held descriptor pins the
    // original inode, including while its old name is temporarily free.
    bool sameObject(const Info& other) const
    {
        return id.device == other.id.device && id.inode == other.id.inode && id.birth == other.id.birth
            && mode == other.mode && !mount && !other.mount;
    }

    bool sameAfterRename(const Info& other) const
    {
        return sameObject(other) && modified == other.modified && size == other.size && links == other.links;
    }
};

std::optional<Info> inspect(int parent, const QByteArray& name, Listing* listing = nullptr)
{
    struct statx st { };
    constexpr unsigned required =
        STATX_TYPE | STATX_MODE | STATX_INO | STATX_CTIME | STATX_SIZE | STATX_MTIME | STATX_NLINK;
    const int flags = AT_SYMLINK_NOFOLLOW | AT_NO_AUTOMOUNT | (name.isEmpty() ? AT_EMPTY_PATH : 0);
    if (::statx(parent, name.constData(), flags, required | STATX_BTIME, &st) != 0
        || (st.stx_mask & required) != required || st.stx_ino == 0) {
        return std::nullopt;
    }
    if (listing) {
        *listing = { st.stx_mtime.tv_sec * 1000 + st.stx_mtime.tv_nsec / 1000000, qint64(st.stx_size),
            S_ISDIR(st.stx_mode), S_ISLNK(st.stx_mode) };
    }
    const quint64 device = (quint64(st.stx_dev_major) << 32) | st.stx_dev_minor;
    const quint64 birth = st.stx_mask & STATX_BTIME ? timeKey(st.stx_btime) : 0;
    return Info { { device, st.stx_ino, birth }, timeKey(st.stx_ctime), timeKey(st.stx_mtime), st.stx_size, st.stx_mode,
        st.stx_nlink, bool(st.stx_attributes & STATX_ATTR_MOUNT_ROOT) };
}

struct Node {
    QByteArray name;
    Info info {};
    std::vector<Node> children;
    qsizetype selected = -1;
};

// Inventory only selected subtrees, on the worker. A directory changing
// during enumeration or hiding a nested mount must fail before staging.
bool inventory(int parent, Node& node, const std::atomic_bool& stop, unsigned depth = 0)
{
    if (stop || node.info.mount || depth > 128) {
        return false;
    }
    if (!node.info.isDir()) {
        return true;
    }
    Fd fd = child(parent, node.name, O_RDONLY | O_DIRECTORY);
    if (!fd || inspect(fd.get(), {}) != node.info) {
        return false;
    }
    auto closeDir = [](DIR* d) { ::closedir(d); };
    std::unique_ptr<DIR, decltype(closeDir)> stream(::fdopendir(fd.get()), closeDir);
    if (!stream) {
        return false;
    }
    const int dir = fd.release(); // owned by stream
    while (!stop) {
        errno = 0;
        const auto* entry = ::readdir(stream.get());
        if (!entry) {
            return errno == 0 && inspect(dir, {}) == node.info;
        }
        const QByteArray name(entry->d_name);
        if (name == "." || name == "..") {
            continue;
        }
        const auto info = inspect(dir, name);
        if (!info || info->id.device != node.info.id.device) {
            return false;
        }
        node.children.push_back({ name, *info, {} });
        if (!inventory(dir, node.children.back(), stop, depth + 1)) {
            return false;
        }
    }
    return false;
}

QString registry()
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
        + QStringLiteral("/vela-files/deletion-recovery");
}

bool renameExclusive(int from, const QByteArray& name, int to)
{
    return ::renameat2(from, name.constData(), to, name.constData(), RENAME_NOREPLACE) == 0;
}

// A private staging directory per parent. It holds original names, and a
// separate info/ for Recycle Bin records. A crash or failed rollback must
// never lead to automatic cleanup of the surviving items.
class Stage {
public:
    explicit Stage(const QString& base)
        : m_base(directory(base))
        , m_name(".vela-remove-" + QUuid::createUuid().toByteArray(QUuid::WithoutBraces))
    {
    }

    ~Stage()
    {
        if (!owned()) {
            return;
        }
        // rmdir only, never recursive. A non-empty stage retains its
        // recovery record even if the original name has been reclaimed.
        for (const auto& name : std::as_const(m_levels)) {
            ::unlinkat(root(), name.constData(), AT_REMOVEDIR);
        }
        ::unlinkat(root(), "info", AT_REMOVEDIR);
        ::unlinkat(root(), "files", AT_REMOVEDIR);
        if (::unlinkat(m_base.get(), m_name.constData(), AT_REMOVEDIR) == 0 && !m_record.isEmpty()) {
            QFile::remove(m_record);
        }
    }

    bool create()
    {
        if (!m_base || ::mkdirat(m_base.get(), m_name.constData(), 0700) != 0) {
            return false;
        }
        m_root = child(m_base.get(), m_name, O_RDONLY | O_DIRECTORY);
        struct stat st { };
        if (root() < 0 || ::fstat(root(), &st) != 0 || st.st_uid != ::geteuid() || (st.st_mode & 0077) != 0
            || ::flock(root(), LOCK_EX | LOCK_NB) != 0) {
            return false;
        }
        if (::mkdirat(root(), "files", 0700) != 0 || ::mkdirat(root(), "info", 0700) != 0) {
            return false;
        }
        m_payload = child(root(), "files", O_DIRECTORY | O_PATH);
        m_records = child(root(), "info", O_DIRECTORY | O_PATH);
        if (!m_payload || !m_records || !QDir().mkpath(registry()) || !owned()) {
            return false;
        }
        m_record = QDir(registry()).filePath(QString::fromLatin1(m_name.mid(13)) + QStringLiteral(".json"));
        return recordLocation();
    }

    // Children of a staged directory can still be renamed through an
    // existing directory fd. Each active depth gets a private slot for
    // moving and checking the next entry before its name is unlinked.
    int level(size_t depth)
    {
        if (depth < m_slots.size()) {
            return m_slots[depth].get();
        }
        const QByteArray name = "level-" + QByteArray::number(qulonglong(depth + 1));
        if (::mkdirat(root(), name.constData(), 0700) != 0) {
            return -1;
        }
        m_levels.append(name);
        m_slots.push_back(child(root(), name, O_DIRECTORY | O_PATH));
        return m_slots.back().get();
    }

    int files() const { return m_payload.get(); }
    int records() const { return m_records.get(); }
    QString recovery()
    {
        recordLocation();
        return m_path;
    }

    bool owned() const
    {
        if (root() < 0) {
            return false;
        }
        const auto id = inspect(root(), {});
        return id && inspect(m_base.get(), m_name) == id;
    }

private:
    int root() const { return m_root.get(); }

    bool recordLocation()
    {
        m_path.clear();
        struct stat st { };
        const QString location = QFile::symLinkTarget(QStringLiteral("/proc/self/fd/%1").arg(root()));
        // A competing rename can move the stage while it is pinned. Only
        // report a path that still leads to that directory, without links.
        const auto pinned = inspect(root(), {});
        if (::fstat(root(), &st) != 0 || !pinned || !QDir::isAbsolutePath(location)
            || location.contains(QChar::ReplacementCharacter)
            || inspect(AT_FDCWD, QFile::encodeName(location)) != pinned) {
            return false;
        }
        m_path = location;
        const QByteArray body = QJsonDocument(QJsonObject { { QStringLiteral("folder"), m_path },
                                                  { QStringLiteral("birth"), QString::number(pinned->id.birth) },
                                                  { QStringLiteral("device"), QString::number(st.st_dev) },
                                                  { QStringLiteral("inode"), QString::number(st.st_ino) } })
                                    .toJson(QJsonDocument::Compact);
        QSaveFile record(m_record);
        return record.open(QIODevice::WriteOnly) && record.setPermissions(QFile::ReadOwner | QFile::WriteOwner)
            && record.write(body) == body.size() && record.commit();
    }

    QList<QByteArray> m_levels;
    std::vector<Fd> m_slots;
    Fd m_base;
    QByteArray m_name;
    QString m_path;
    QString m_record;
    Fd m_root;
    Fd m_payload;
    Fd m_records;
};

// Unlinking one hard link changes the link count and ctime of its peers.
// Accept only the state observed on our still-open fd after that unlink.
using LinkKey = QPair<quint64, quint64>;
using Links = QHash<LinkKey, Info>;

Info expected(const Info& source, const Links& links)
{
    if (source.links > 1 && !source.isDir()) {
        const auto it = links.constFind({ source.id.device, source.id.inode });
        if (it != links.cend() && source.sameObject(*it) && source.modified == it->modified && source.size == it->size
            && source.links > it->links) {
            return *it;
        }
    }
    return source;
}

// Move, then verify the object that actually arrived. A last-moment
// replacement must go back, or remain recoverable under its original name.
// Never overwrite a new file to roll back an interrupted removal.
struct Claim {
    int parent;
    int staging;
    const Node& item;
    bool moved = false;
    std::optional<Info> staged;

    bool take(const Info& approved)
    {
        const Fd pin = child(parent, item.name, O_PATH);
        if (!pin || inspect(pin.get(), {}) != approved || !renameExclusive(parent, item.name, staging)) {
            return false;
        }
        moved = true;
        staged = inspect(staging, item.name);
        return staged && approved.sameAfterRename(*staged) && staged == inspect(pin.get(), {});
    }

    bool restore() const { return !moved || renameExclusive(staging, item.name, parent); }
};

struct Removal {
    const std::atomic_bool& stop;
    QList<Result>& results;
    Links links;
    qsizetype removed = 0;
    bool changed = false;
    bool stranded = false;

    bool unchanged(int parent, const Node& node, const Info& approved) const
    {
        if (stop || inspect(parent, node.name) != approved) {
            return false;
        }
        if (!approved.isDir()) {
            return true;
        }
        const Fd dir = child(parent, node.name, O_PATH | O_DIRECTORY);
        if (!dir || inspect(dir.get(), {}) != approved) {
            return false;
        }
        for (const Node& item : node.children) {
            if (!unchanged(dir.get(), item, expected(item.info, links))) {
                return false;
            }
        }
        return true;
    }

    bool erase(Stage& stage, int parent, const Node& node, const Info& approved, size_t depth = 0)
    {
        if (stop) {
            return false;
        }
        const Fd pinned = child(parent, node.name, O_PATH);
        if (!pinned || inspect(pinned.get(), {}) != approved) {
            changed = true;
            return false;
        }
        const qsizetype before = removed;
        for (const auto& item : node.children) {
            if (stop) {
                return false;
            }
            const int slot = stage.level(depth);
            if (slot < 0) {
                return false;
            }
            Claim nested { pinned.get(), slot, item, false, {} };
            const qsizetype prior = removed;
            const bool verified = nested.take(expected(item.info, links));
            if (!verified || !erase(stage, slot, item, *nested.staged, depth + 1)) {
                if (!nested.restore()) {
                    stranded = true;
                }
                changed |= !verified;
                if (item.selected >= 0) {
                    results[item.selected].status = removed > prior ? Status::Partial
                        : !verified                                 ? Status::Changed
                        : stop                                      ? Status::Cancelled
                                                                    : Status::Failed;
                }
                return false;
            }
        }
        const auto current = inspect(parent, node.name);
        // Deleting children changes the directory itself. A new child
        // prevents rmdir and is never part of this inventory.
        if (stop || !current || (approved.isDir() ? !approved.sameObject(*current) : approved != *current)
            || ::unlinkat(parent, node.name.constData(), approved.isDir() ? AT_REMOVEDIR : 0) != 0) {
            if (node.selected >= 0 && before < removed) {
                results[node.selected].status = Status::Partial;
            }
            return false;
        }
        ++removed;
        if (node.selected >= 0) {
            results[node.selected].status = Status::Deleted;
        }
        if (!approved.isDir() && approved.links > 1) {
            const auto after = inspect(pinned.get(), {});
            if (after && after->links + 1 == approved.links && after->sameObject(approved)
                && after->modified == approved.modified && after->size == approved.size) {
                links.insert({ after->id.device, after->id.inode }, *after);
            }
        }
        return true;
    }
};

struct Candidate {
    QString parent;
    Object parentId;
    Node item {};
    std::optional<Node> record;
    bool trash = false;
    QByteArray orphanOf;
};

std::optional<Candidate> validate(
    const Target& target, const QString& trashBase, const std::atomic_bool& stop, bool recursive = true)
{
    const QFileInfo file(target.path);
    if (!target.identity.valid() || !file.isAbsolute() || file.fileName().isEmpty()
        || QDir::cleanPath(target.path) != target.path || target.path.contains(QChar::Null)) {
        return std::nullopt;
    }
    const QString parent = file.absolutePath();
    const Fd dir = directory(parent);
    const QByteArray name = QFile::encodeName(file.fileName());
    if (!dir || QFile::decodeName(name) != file.fileName()) {
        return std::nullopt;
    }
    const auto now = inspect(dir.get(), name);
    const auto owner = inspect(dir.get(), {});
    if (!owner || !now || Identity { now->id, owner->id, now->change } != target.identity || now->mount) {
        return std::nullopt;
    }
    const QString files = trashBase + QStringLiteral("/files");
    Candidate result { parent, owner->id, { name, *now, {} }, std::nullopt,
        !trashBase.isEmpty() && (parent == files || parent.startsWith(files + u'/')), {} };
    if (target.orphan) {
        if (parent != trashBase + QStringLiteral("/info") || !S_ISREG(now->mode) || !name.endsWith(".trashinfo")
            || name.size() <= 10) {
            return std::nullopt;
        }
        result.trash = true;
        result.orphanOf = QFile::encodeName(files + u'/') + name.chopped(10);
        if (inspect(AT_FDCWD, result.orphanOf) || errno != ENOENT) {
            return std::nullopt;
        }
    }
    if (recursive && !inventory(dir.get(), result.item, stop)) {
        return std::nullopt;
    }
    if (!trashBase.isEmpty() && parent == files) {
        // Only a direct child has a .trashinfo of its own.
        const QByteArray recordName = name + ".trashinfo";
        if (!target.record) {
            return std::nullopt;
        }
        const auto recordDir = directory(trashBase + QStringLiteral("/info"));
        if (!recordDir) {
            return errno == ENOENT && !target.record->valid() ? std::optional(result) : std::nullopt;
        }
        const auto record = inspect(recordDir.get(), recordName);
        if (record) {
            if (!S_ISREG(record->mode) || record->mount
                || Identity { record->id, directoryObject(recordDir.get()), record->change } != *target.record) {
                return std::nullopt;
            }
            result.record = Node { recordName, *record, {} };
        } else if (target.record->valid() || (errno != ENOENT && errno != ENAMETOOLONG)) {
            return std::nullopt;
        }
    }
    return result;
}

Result removeOne(const QString& path, const Candidate& target, const QString& trashBase, Stage& stage, Removal& removal,
    const std::function<bool()>& published = {})
{
    const Fd parent = directory(target.parent);
    if (!parent || !stage.owned()) {
        return { path, Status::Failed, {} };
    }
    const auto owner = inspect(parent.get(), {});
    if (!owner || owner->id != target.parentId) {
        return { path, Status::Changed, {} };
    }
    const Info approved = expected(target.item.info, removal.links);
    if (!removal.unchanged(parent.get(), target.item, approved)) {
        return { path, removal.stop ? Status::Cancelled : Status::Changed, {} };
    }
    Fd infoDir = target.record ? directory(trashBase + QStringLiteral("/info")) : Fd();
    std::optional<Claim> metadata;
    if (target.record) {
        if (!infoDir) {
            return { path, Status::Failed, {} };
        }
        metadata.emplace(Claim { infoDir.get(), stage.records(), *target.record, false, {} });
        // Keep the record beside the staged item. Empty Trash must not
        // mistake it for an orphan while the original name is absent.
        if (!metadata->take(target.record->info)) {
            return metadata->restore() ? Result { path, Status::Changed, {} }
                                       : Result { path, Status::Kept, stage.recovery() };
        }
    }
    Claim payload { parent.get(), stage.files(), target.item, false, {} };
    removal.removed = 0;
    removal.changed = false;
    removal.stranded = false;
    const bool verified = !removal.stop && payload.take(approved)
        && (target.orphanOf.isEmpty() || (!inspect(AT_FDCWD, target.orphanOf) && errno == ENOENT));
    if (verified && (!published || published()) && removal.erase(stage, stage.files(), target.item, *payload.staged)) {
        if (metadata) {
            // Cancellation after a complete deletion cannot restore the
            // file. Finish only its already claimed, matching record.
            const Node& record = metadata->item;
            if (inspect(stage.records(), record.name) != metadata->staged
                || ::unlinkat(stage.records(), record.name.constData(), 0) != 0) {
                return { path, Status::RecordKept, stage.recovery() };
            }
        }
        return { path, Status::Deleted, {} };
    }

    // If another payload reclaimed the original name, the record
    // must not describe it. Keep the record in the recovery directory.
    const bool restored = payload.restore();
    const auto atOrigin = inspect(parent.get(), target.item.name);
    const bool original = atOrigin && approved.sameObject(*atOrigin);
    if (!restored || (metadata && (!original || !metadata->restore())) || removal.stranded) {
        return { path, Status::Kept, stage.recovery() };
    }
    return { path,
        removal.removed                    ? Status::Partial
            : removal.stop                 ? Status::Cancelled
            : removal.changed || !verified ? Status::Changed
                                           : Status::Failed,
        {} };
}

// Bind each explicitly selected descendant to the inventory of the
// outermost selected folder. Do not let a later inventory supersede a
// separate approval for a file returned by the same recursive search.
bool bindSelected(Node& node, const QString& path, QHash<QString, Confirmed::Entry>& descendants)
{
    for (auto& item : node.children) {
        if (descendants.isEmpty()) {
            break;
        }
        const QString name = path + u'/' + QFile::decodeName(item.name);
        auto it = descendants.find(name);
        if (it != descendants.end()) {
            if (Identity { item.info.id, node.info.id, item.info.change } != it->target.identity) {
                return false;
            }
            item.selected = it->row;
            descendants.erase(it);
        }
        if (!bindSelected(item, name, descendants)) {
            return false;
        }
    }
    return true;
}

bool hasSurvivors(const QString& path)
{
    constexpr auto all = QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System;
    const auto entries = QDir(path).entryInfoList(all);
    for (const auto& entry : entries) {
        const auto name = entry.fileName();
        if (entry.isSymLink() || !entry.isDir() || !entry.isReadable()
            || (name != QLatin1String("files") && name != QLatin1String("info")
                && !name.startsWith(QLatin1String("level-")))
            || !QDir(entry.absoluteFilePath()).isEmpty(all)) {
            return true;
        }
    }
    return false;
}

} // namespace

struct SourceCleanup::Storage {
    explicit Storage(const QString& base)
        : stage(base)
        , ready(stage.create())
    {
    }

    Stage stage;
    bool ready;
};

SourceCleanup::SourceCleanup(const QString& base)
    : m_storage(std::make_unique<Storage>(base))
{
}

SourceCleanup::~SourceCleanup() = default;

Result SourceCleanup::remove(const Target& target, const std::atomic_bool& stop, const std::function<bool()>& published)
{
    if (!m_storage->ready || stop) {
        return { target.path, Status::Failed, {} };
    }
    const auto candidate = validate(target, {}, stop, false);
    if (!candidate) {
        return { target.path, Status::Changed, {} };
    }
    QList<Result> results;
    Removal removal { stop, results, {} };
    return removeOne(target.path, *candidate, {}, m_storage->stage, removal, published);
}

Object directoryObject(const QString& path)
{
    const Fd dir = directory(path);
    return directoryObject(dir.get());
}

Object directoryObject(int fd)
{
    const auto info = fd >= 0 ? inspect(fd, {}) : std::nullopt;
    return info && info->isDir() ? info->id : Object {};
}

QString directoryKey(const Object& id)
{
    if (!id.inode) {
        return {};
    }
    return QString::number(id.device) + u':' + QString::number(id.inode) + u':' + QString::number(id.birth);
}

QString entryKey(const Identity& id)
{
    if (!id.valid()) {
        return {};
    }
    return directoryKey(id.parent) + u'/' + directoryKey(id.item) + u':' + QString::number(id.change);
}

QString entryKey(const QString& path)
{
    return entryKey(identify(path));
}

Publication publication(const QString& path)
{
    const auto parent = directoryObject(QFileInfo(path).absolutePath());
    const auto info = inspect(AT_FDCWD, QFile::encodeName(path));
    if (!parent.inode || !info || info->mount) {
        return {};
    }
    const Identity id { info->id, parent, info->change };
    // Undoing a rename or moving a second hard link changes ctime.
    // Where birth time is available, check that generation and keep
    // mode, size and mtime independent of the number of names. Without
    // birth time, refuse an uncertain generation after a ctime change.
    const auto undo = info->id.birth ? directoryKey(parent) + u'/' + directoryKey(info->id) + u':'
            + QString::number(info->mode) + u':' + QString::number(info->size) + u':' + QString::number(info->modified)
                                     : entryKey(id);
    return { id, undo };
}

Identity trashRecord(const QString& path)
{
    const QFileInfo file(path);
    return identify(QDir::cleanPath(
        file.absolutePath() + QStringLiteral("/../info/") + file.fileName() + QStringLiteral(".trashinfo")));
}

static Identity pathIdentity(const QString& path, const Object& parent, Listing* listing, bool allowMount)
{
    if (path.contains(QChar::ReplacementCharacter) || path.contains(QChar::Null)) {
        return {};
    }
    const auto item = inspect(AT_FDCWD, QFile::encodeName(path), listing);
    return item && (allowMount || !item->mount) ? Identity { item->id, parent, item->change } : Identity {};
}

Identity identifyForOpen(const QString& path, const Object& parent, Listing* listing)
{
    return pathIdentity(path, parent, listing, true);
}

Identity identify(const QString& path, const Object& parent, Listing* listing)
{
    return pathIdentity(path, parent, listing, false);
}

Identity identify(int fd, const Object& parent)
{
    const auto item = fd >= 0 ? inspect(fd, {}) : std::nullopt;
    return item && !item->mount ? Identity { item->id, parent, item->change } : Identity {};
}

Identity identifyForAttributes(const QString& path)
{
    return pathIdentity(path, directoryObject(QFileInfo(path).absolutePath()), nullptr, true);
}

Identity identifyForAttributes(int fd, const Object& parent)
{
    const auto item = fd >= 0 ? inspect(fd, {}) : std::nullopt;
    return item ? Identity { item->id, parent, item->change } : Identity {};
}

Identity identify(const QString& path)
{
    return identify(path, directoryObject(QFileInfo(path).absolutePath()));
}

QList<Target> commandTargets(const QStringList& paths, const QVariant& snapshot, bool restore)
{
    if (!snapshot.isValid()) {
        // Direct C++ requests such as an external drop have no listed row.
        QList<Target> targets;
        for (const auto& path : paths) {
            Target target { path, identify(path) };
            if (restore) {
                target.record = trashRecord(path);
            }
            targets.append(target);
        }
        return targets;
    }
    const auto plan = snapshot.value<Plan>();
    if (plan.targets.size() != paths.size() || plan.claimed->exchange(true)) {
        return {};
    }
    for (qsizetype i = 0; i < paths.size(); ++i) {
        const auto& target = plan.targets.at(i);
        if (target.path != paths.at(i) || target.orphan || target.record.has_value() != restore) {
            return {};
        }
    }
    return plan.targets;
}

bool BinBatch::current(const Target& source) const
{
    return approved(source, identify(source.path))
        && (!source.record || (source.record->valid() && *source.record == trashRecord(source.path)));
}

void BinBatch::unlinked(int pin, quint64 before, quint64 after)
{
    // An alias in a selected folder can share its inode with the next
    // top-level item. Only advance a continuous chain of our own unlinks.
    const auto now = inspect(pin, {});
    if (now && now->change == after) {
        const auto key = qMakePair(now->id.device, now->id.inode);
        const auto previous = changes.constFind(key);
        const auto initial = previous != changes.cend() && previous->second == before ? previous->first : before;
        changes.insert(key, { initial, after });
    }
}

bool removeRecord(const Target& source)
{
    if (!source.record || !source.record->valid()) {
        return false;
    }
    const QFileInfo file(source.path);
    const auto base = QFileInfo(file.absolutePath()).absolutePath();
    if (file.absolutePath() != base + QStringLiteral("/files")) {
        return false;
    }
    // A new payload or a replacement record can arrive after the move.
    // Use the same single-entry claim as Empty Recycle Bin.
    Plan plan;
    plan.targets.append(
        { base + QStringLiteral("/info/") + file.fileName() + QStringLiteral(".trashinfo"), *source.record, true });
    const std::atomic_bool stop = false;
    const auto results = execute(confirm(plan, stop), base, stop, [](qsizetype, const QString&) {});
    return results.first().status == Status::Deleted;
}

bool BinBatch::approved(const Target& source, const Identity& observed) const
{
    const auto& expected = source.identity;
    if (!observed.valid() || observed.item != expected.item || observed.parent != expected.parent) {
        return false;
    }
    const auto& id = expected.item;
    const auto updated = changes.constFind({ id.device, id.inode });
    return observed.change == expected.change
        || (updated != changes.cend() && updated->first == expected.change && updated->second == observed.change);
}

void BinBatch::rememberLink(const Target& source, const Identity& published)
{
    // Renaming another selected name of this inode changes its ctime.
    const auto& id = source.identity.item;
    changes.insert({ id.device, id.inode }, { source.identity.change, published.change });
}

std::optional<BinEntry> BinBatch::trash(const Target& source)
{
    const Fd pin(::open(QFile::encodeName(source.path).constData(), O_PATH | O_NOFOLLOW | O_CLOEXEC));
    if (!pin || source.record
        || !approved(source, identify(pin.get(), directoryObject(QFileInfo(source.path).absolutePath())))) {
        return std::nullopt;
    }
    QString placed;
    if (!QFile::moveToTrash(source.path, &placed)) {
        return std::nullopt;
    }
    const auto item = publication(placed);
    const auto record = trashRecord(placed);
    if (!record.valid() || !item.identity.valid() || item.identity != identify(pin.get(), item.identity.parent)) {
        return std::nullopt;
    }
    rememberLink(source, item.identity);
    return BinEntry { placed, item.undo, record };
}

BinBatch::Move BinBatch::restore(const Target& source, const QString& destination, int parent)
{
    const QFileInfo from(source.path);
    const QFileInfo to(destination);
    const auto dir = directory(from.absolutePath());
    const Fd output = parent < 0 ? directory(to.absolutePath()) : Fd();
    const int fd = parent < 0 ? output.get() : parent;
    const auto name = QFile::encodeName(from.fileName());
    const auto hold = child(dir.get(), name, O_PATH);
    const auto owner = directoryObject(fd);
    if (!hold || !owner.inode || owner != directoryObject(to.absolutePath())
        || !approved(source, identify(hold.get(), directoryObject(dir.get())))
        || (source.record && (!source.record->valid() || *source.record != trashRecord(source.path)))) {
        return Failed;
    }
    if (::renameat2(dir.get(), name.constData(), fd, QFile::encodeName(to.fileName()).constData(), RENAME_NOREPLACE)
        != 0) {
        return errno == EXDEV ? OtherMount : Failed;
    }
    const auto placed = identify(destination);
    if (!placed.valid() || placed != identify(hold.get(), owner)) {
        return Failed;
    }
    rememberLink(source, placed);
    return !source.record || removeRecord(source) ? Moved : RecordKept;
}

Plan trashContents(const QString& trashBase)
{
    Plan plan;
    constexpr auto all = QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System | QDir::Hidden;
    const QDir files(trashBase + QStringLiteral("/files"));
    const QDir info(trashBase + QStringLiteral("/info"));
    const auto parent = directoryObject(files.path());
    const auto entries = files.entryInfoList(all, QDir::NoSort);
    plan.targets.reserve(entries.size());
    for (const auto& entry : entries) {
        const auto path = entry.absoluteFilePath();
        plan.targets.append({ path, identify(path, parent), false, trashRecord(path) });
    }
    // Orphaned records from interrupted operations are eligible only if
    // they are still orphans after the claim. An arriving file keeps its
    // record even if it appeared after the dialog opened.
    const auto records = info.entryInfoList({ QStringLiteral("*.trashinfo") }, all, QDir::NoSort);
    const auto infoParent = directoryObject(info.path());
    for (const auto& record : records) {
        const auto name = record.fileName().chopped(10);
        if (name.isEmpty() || !record.isFile() || record.isSymLink()
            || inspect(AT_FDCWD, QFile::encodeName(files.filePath(name))) || errno != ENOENT) {
            continue;
        }
        const auto path = record.absoluteFilePath();
        plan.targets.append({ path, identify(path, infoParent), true });
    }
    return plan;
}

QString TrashSelection::request()
{
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString base =
        QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QStringLiteral("/Trash");
    QThreadPool::globalInstance()->start([self = QPointer<TrashSelection>(this), id, base] {
        const auto plan = trashContents(base);
        QMetaObject::invokeMethod(qApp, [self, id, plan] {
            if (self) {
                emit self->ready(id, QVariant::fromValue(plan), int(plan.targets.size()));
            }
        });
    });
    return id;
}

Confirmed confirm(const Plan& plan, const std::atomic_bool& stop)
{
    Confirmed confirmed;
    const auto& targets = plan.targets;
    confirmed.results.reserve(targets.size());
    QHash<QString, qsizetype> selected;
    for (qsizetype i = 0; i < targets.size(); ++i) {
        confirmed.results.append({ targets.at(i).path, Status::Cancelled, {} });
        selected.insert(targets.at(i).path, i);
    }
    QSet<qsizetype> refused;
    for (qsizetype i = 0; i < targets.size() && !stop; ++i) {
        const Target& item = targets.at(i);
        qsizetype root = i;
        for (auto parent = QFileInfo(item.path).absolutePath(); !parent.isEmpty() && parent != QLatin1String("/");
             parent = QFileInfo(parent).absolutePath()) {
            if (selected.contains(parent)) {
                root = selected.value(parent);
            }
        }
        if (!item.identity.valid() || item.identity != identify(item.path)
            || (item.record && *item.record != trashRecord(item.path))) {
            refused.insert(root);
        }
        confirmed.accepted.append({ item, i, root });
    }
    // A changed descendant also disqualifies deleting its parent.
    confirmed.accepted.removeIf([&](const Confirmed::Entry& item) {
        if (refused.contains(item.root)) {
            confirmed.results[item.row].status = Status::Changed;
            return true;
        }
        return stop.load();
    });
    return confirmed;
}

QList<Result> execute(
    Confirmed confirmed, const QString& trashBase, const std::atomic_bool& stop, const Progress& progress)
{
    auto& results = confirmed.results;
    QHash<qsizetype, QHash<QString, Confirmed::Entry>> nested;
    for (const auto& item : std::as_const(confirmed.accepted)) {
        if (item.row != item.root) {
            nested[item.root].insert(item.target.path, item);
        }
    }
    // Inventory all selected trees before modifying link counts and
    // change times shared by different roots in the same job.
    std::vector<std::optional<Candidate>> approved(results.size());
    for (const auto& item : std::as_const(confirmed.accepted)) {
        if (stop || item.row != item.root) {
            continue;
        }
        const auto& path = item.target.path;
        progress(0, QFileInfo(path).fileName());
        auto& target = approved[item.row];
        target = validate(item.target, trashBase, stop);
        auto descendants = nested.take(item.row);
        if (!target || !bindSelected(target->item, path, descendants) || !descendants.isEmpty()) {
            results[item.row].status = stop ? Status::Cancelled : Status::Changed;
            target.reset();
        }
    }
    Removal removal { stop, results, {} };
    QString previous;
    std::unique_ptr<Stage> stage;
    qsizetype done = results.size() - confirmed.accepted.size();
    for (const auto& item : std::as_const(confirmed.accepted)) {
        auto& target = approved[item.row];
        if (stop || !target) {
            continue;
        }
        const auto& path = item.target.path;
        progress(done++, QFileInfo(path).fileName());
        const QString base = target->trash ? trashBase : target->parent;
        if (!stage || base != previous) {
            previous = base;
            stage = std::make_unique<Stage>(base);
            if (!stage->create()) {
                stage.reset();
                results[item.row].status = Status::Failed;
                continue;
            }
        }
        results[item.row] = removeOne(path, *target, trashBase, *stage, removal);
        if (!results.at(item.row).recovery.isEmpty()) {
            stage.reset();
        }
    }
    for (const auto& item : std::as_const(confirmed.accepted)) {
        if (item.row == item.root || results.at(item.row).status != Status::Cancelled || stop) {
            continue;
        }
        const auto& owner = results.at(item.root);
        results[item.row].status = owner.status == Status::Partial ? Status::Failed : owner.status;
        results[item.row].recovery = owner.recovery;
    }
    return results;
}

QStringList recoveryFolders()
{
    QStringList folders;
    const QDir records(registry());
    const auto journals = records.entryInfoList({ QStringLiteral("*.json") }, QDir::Files | QDir::NoSymLinks);
    for (const auto& entry : journals) {
        QFile record(entry.absoluteFilePath());
        if (!record.open(QIODevice::ReadOnly)) {
            continue;
        }
        const auto data = QJsonDocument::fromJson(record.read(65536)).object();
        const QString path = data.value(QStringLiteral("folder")).toString();
        const auto birth = data.value(QStringLiteral("birth"));
        // Old records lack the generation check. Keep their original
        // name constraint. New records can point at a renamed stage.
        if (!QDir::isAbsolutePath(path) || path.contains(QChar::Null) || path != QDir::cleanPath(path)
            || (birth.isUndefined()
                && QFileInfo(path).fileName() != QStringLiteral(".vela-remove-") + entry.completeBaseName())) {
            continue;
        }
        Fd stage(::open(QFile::encodeName(path).constData(), O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC | O_RDONLY));
        struct stat st { };
        if (stage && ::fstat(stage.get(), &st) == 0 && st.st_uid == ::geteuid()
            && QString::number(st.st_dev) == data.value(QStringLiteral("device")).toString()
            && QString::number(st.st_ino) == data.value(QStringLiteral("inode")).toString()
            && ::flock(stage.get(), LOCK_EX | LOCK_NB) == 0) {
            const auto pinned = inspect(stage.get(), {});
            if (!pinned || (!birth.isUndefined() && QString::number(pinned->id.birth) != birth.toString())
                || !hasSurvivors(QStringLiteral("/proc/self/fd/%1").arg(stage.get()))
                || inspect(AT_FDCWD, QFile::encodeName(path)) != pinned) {
                continue;
            }
            folders.append(path);
        }
    }
    return folders;
}

} // namespace vela::files::removal
