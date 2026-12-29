// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "newitem.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QPromise>
#include <QThreadPool>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QUuid>

#include <memory>

#include <fcntl.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/xattr.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <filesystem>
#include <utility>

namespace vela::files {

// A candidate name only. The creator must claim it exclusively. In
// particular, never close a placeholder and reopen its path for truncation.
QString temporaryName(const QString& destination)
{
    const QFileInfo info(destination);
    QString name = info.fileName();
    while (QFile::encodeName(name).size() > 200) {
        name.chop(name.back().isLowSurrogate() ? 2 : 1);
    }
    return info.dir().filePath(
        u'.' + name + QStringLiteral(".vela-copy-") + QUuid::createUuid().toString(QUuid::Id128));
}

bool matchesDirectory(const QByteArray& path, const QPair<quint64, quint64>& identity, bool allowMount)
{
    struct statx info { };
    // A bind mount can have the same device as its parent.
    return ::statx(AT_FDCWD, path.constData(), AT_SYMLINK_NOFOLLOW | AT_NO_AUTOMOUNT, STATX_TYPE | STATX_INO, &info)
        == 0
        && S_ISDIR(info.stx_mode) && (allowMount || !(info.stx_attributes & STATX_ATTR_MOUNT_ROOT))
        && makedev(info.stx_dev_major, info.stx_dev_minor) == identity.first && info.stx_ino == identity.second;
}

bool DirectoryCreator::createdOnce(int watch, const QByteArray& name) const
{
    if (::inotify_rm_watch(events, watch) != 0) {
        return false;
    }
    bool created = false;
    alignas(inotify_event) char buffer[4096];
    for (;;) {
        const auto count = ::read(events, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            return false;
        }
        for (ssize_t pos = 0; pos < count;) {
            const auto* event = reinterpret_cast<const inotify_event*>(buffer + pos);
            pos += sizeof(inotify_event) + event->len;
            if (event->wd != watch) {
                return false; // Includes queue overflow.
            }
            if (event->mask & IN_IGNORED) {
                return created;
            }
            if (!event->len) {
                return false;
            }
            if (name == event->name) {
                if (created || event->mask != (IN_CREATE | IN_ISDIR)) {
                    return false;
                }
                created = true;
            }
        }
    }
}

// A rename would bypass the drop folder's group and ACL inheritance.
// Use this fallback only for directories with ordinary inheritance.
static bool plainInheritance(const QByteArray& path, const struct stat& folder)
{
    return !(folder.st_mode & S_ISGID) && ::getxattr(path.constData(), "system.posix_acl_default", nullptr, 0) < 0
        && (errno == ENODATA || errno == EOPNOTSUPP);
}

static QString pinnedPath(int parent, const QString& name)
{
    return QStringLiteral("/proc/self/fd/%1/").arg(parent) + name;
}

// Write-only folders cannot be watched. TMPDIR may be on a different
// mount, so also try the real parent of the pinned drop folder.
std::optional<ino_t> DirectoryCreator::createInDrop(int fd, const QByteArray& name, dev_t device, mode_t mode)
{
    QList<QDir> parents { QDir::temp() };
    const auto drop = QFile::symLinkTarget(QStringLiteral("/proc/self/fd/%1").arg(fd));
    if (!drop.isEmpty()) {
        parents.append(QFileInfo(drop).dir());
    }
    for (const auto& parent : std::as_const(parents)) {
        // Let mkdirat apply the process umask to the item inside a private
        // staging directory. Never change permissions by name after publication.
        const auto temp = temporaryName(parent.filePath(QStringLiteral("folder")));
        const auto stage = create(temp, device, 0700, false);
        if (!stage) {
            if (!unverified.isEmpty()) {
                return {};
            }
            continue;
        }
        const auto bytes = QFile::encodeName(temp);
        unverified = temp;
        const auto cleanup = [&] {
            if (matchesDirectory(bytes, { device, *stage }) && ::rmdir(bytes.constData()) == 0) {
                unverified.clear();
            }
        };
        const int pin = ::open(bytes.constData(), O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (pin < 0) {
            cleanup();
            return {};
        }
        const auto closeStage = qScopeGuard([pin] { ::close(pin); });
        struct stat info { };
        if (::fstat(pin, &info) != 0 || info.st_dev != device || info.st_ino != *stage
            || !matchesDirectory(bytes, { device, *stage })) {
            return {};
        }
        const auto child = pinnedPath(pin, QStringLiteral("item"));
        const auto inode = create(child, device, mode, false);
        const auto source = QFile::encodeName(child);
        if (!inode || !matchesDirectory(source, { device, *inode })) {
            unverified = temp;
            cleanup();
            return {};
        }
        if (::renameat2(AT_FDCWD, source.constData(), fd, name.constData(), RENAME_NOREPLACE) == 0) {
            cleanup();
            return inode;
        }
        const int failure = errno;
        if (!matchesDirectory(source, { device, *inode }) || ::rmdir(source.constData()) != 0) {
            return {};
        }
        cleanup();
        if (!unverified.isEmpty() || failure != EXDEV) {
            return {};
        }
    }
    return {};
}

DirectoryCreator::~DirectoryCreator()
{
    if (events >= 0) {
        ::close(events);
    }
}

std::optional<ino_t> DirectoryCreator::create(const QString& path, dev_t device, mode_t mode, bool allowDrop)
{
    const QFileInfo target(path);
    const auto parent = QFile::encodeName(target.absolutePath());
    const auto name = QFile::encodeName(target.fileName());
    const int fd = ::open(parent.constData(), O_PATH | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        return {};
    }
    const auto closeParent = qScopeGuard([fd] { ::close(fd); });
    struct stat folder { };
    if (::fstat(fd, &folder) != 0 || folder.st_dev != device) {
        return {};
    }
    if (events < 0) {
        events = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (events < 0) {
            return {};
        }
    }
    const auto pinned = QByteArray("/proc/self/fd/") + QByteArray::number(fd);
    if (!allowDrop && !plainInheritance(pinned, folder)) {
        return {};
    }
    const int watch = ::inotify_add_watch(
        events, pinned.constData(), IN_ONLYDIR | IN_CREATE | IN_DELETE | IN_MOVE | IN_DELETE_SELF | IN_MOVE_SELF);
    if (watch < 0) {
        if (!allowDrop || errno != EACCES || !plainInheritance(pinned, folder)) {
            return {};
        }
        return createInDrop(fd, name, device, mode);
    }
    const auto child = pinned + '/' + name;
    struct stat item { };
    const bool made = ::mkdirat(fd, name.constData(), mode) == 0;
    const bool inspected = made && ::lstat(child.constData(), &item) == 0;
    if (!createdOnce(watch, name) || !inspected || !S_ISDIR(item.st_mode) || item.st_dev != device
        || !vela::files::matchesDirectory(child, { device, item.st_ino })) {
        if (made) {
            unverified = path;
        }
        return {};
    }
    return item.st_ino;
}

removal::Publication newFolder(int parent, const QString& name)
{
    struct stat folder { };
    if (parent < 0 || ::fstat(parent, &folder) != 0) {
        return {};
    }
    const auto path = pinnedPath(parent, name);
    DirectoryCreator creator;
    const auto created = creator.create(path, folder.st_dev, 0777);
    if (!created) {
        return {};
    }
    const auto result = removal::publication(path);
    if (!result.identity.valid() || result.identity.item.inode != *created
        || result.identity.item.device != result.identity.parent.device) {
        return {};
    }
    return result;
}

static removal::Publication document(int parent, const QString& name, const QString& source, const QString& key)
{
    const auto folder = removal::directoryObject(parent);
    if (!folder.inode) {
        return {};
    }
    const auto path = pinnedPath(parent, name);
    const auto verified = [&](int fd) {
        const auto result = removal::publication(path);
        if (!result.identity.valid() || removal::identify(fd, folder) != result.identity) {
            return removal::Publication {};
        }
        return result;
    };
    if (source.isEmpty()) {
        QFile file(path);
        return file.open(QIODevice::WriteOnly | QIODevice::NewOnly) ? verified(file.handle()) : removal::Publication {};
    }

    // Copy templates to a private name. A partial write or a competing
    // creator must leave the final name untouched.
    const auto sourceId = removal::identify(source);
    if (!sourceId.valid() || (!key.isEmpty() && key != removal::entryKey(sourceId))) {
        return {};
    }
    const int fd = ::open(QFile::encodeName(source).constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        return {};
    }
    const auto closeSource = qScopeGuard([fd] { ::close(fd); });
    struct stat info { };
    QFile input;
    QTemporaryFile output(temporaryName(path) + QStringLiteral(".XXXXXX"));
    if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || !input.open(fd, QIODevice::ReadOnly) || !output.open()) {
        return {};
    }
    QByteArray buffer(128 * 1024, Qt::Uninitialized);
    qint64 left = info.st_size;
    while (left > 0) {
        const auto bytes = input.read(buffer.data(), std::min<qint64>(left, buffer.size()));
        if (bytes <= 0 || output.write(buffer.constData(), bytes) != bytes) {
            return {};
        }
        left -= bytes;
    }
    struct stat updated { };
    if (!output.flush() || ::fstat(fd, &updated) != 0 || info.st_size != updated.st_size
        || info.st_ctim.tv_sec != updated.st_ctim.tv_sec || info.st_ctim.tv_nsec != updated.st_ctim.tv_nsec
        || sourceId != removal::identify(source) || ::fchmod(output.handle(), info.st_mode & 0777) != 0
        || ::renameat2(AT_FDCWD, QFile::encodeName(output.fileName()).constData(), parent,
               QFile::encodeName(name).constData(), RENAME_NOREPLACE)
            != 0) {
        return {};
    }
    output.setAutoRemove(false);
    return verified(output.handle());
}

removal::Publication newDocument(int parent, const QString& name)
{
    return document(parent, name, {}, {});
}

void copyTemplate(QThreadPool* pool, QObject* owner, int parent, const QString& name, const QString& source,
    const QString& key, std::function<void(const removal::Publication&)> done)
{
    // Do not block the UI for the size or latency of a template. The
    // worker borrows no GUI objects. Clearing a queued job closes the fd.
    struct Parent {
        explicit Parent(int fd)
            : fd(::fcntl(fd, F_DUPFD_CLOEXEC, 0))
        {
        }
        ~Parent()
        {
            if (fd >= 0) {
                ::close(fd);
            }
        }
        int fd;
    };
    auto destination = std::make_shared<Parent>(parent);
    auto result = std::make_shared<QPromise<removal::Publication>>();
    auto* watch = new QFutureWatcher<removal::Publication>(owner);
    QObject::connect(watch, &QFutureWatcherBase::finished, owner, [watch, done = std::move(done)] {
        watch->deleteLater();
        done(watch->isCanceled() ? removal::Publication {} : watch->result());
    });
    watch->setFuture(result->future());
    pool->start([destination, source, key, name, result] {
        result->start();
        result->addResult(document(destination->fd, name, source, key));
        result->finish();
    });
}

bool stillEmpty(const QString& path, const removal::Identity& created)
{
    // Adding and undoing a child changes directory size and times. Only
    // relax that check for a new folder, on the same generation, and
    // only after a successful enumeration including hidden entries.
    const int fd = ::open(QFile::encodeName(path).constData(), O_NOFOLLOW | O_PATH | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    const auto closeFolder = qScopeGuard([fd] { ::close(fd); });
    const auto current = removal::identify(fd, created.parent);
    if (!current.valid() || !created.sameEntry(current)) {
        return false;
    }
    std::error_code error;
    return std::filesystem::is_empty(QFile::encodeName(pinnedPath(fd, QString())).constData(), error) && !error
        && removal::identify(path) == current;
}

Rename renameItem(const QString& path, const QString& name, const QString& key)
{
    if (key.isEmpty() || name.isEmpty() || name == "." || name == ".." || name.contains(u'/')
        || name.contains(QChar::Null) || QFile::decodeName(QFile::encodeName(name)) != name) {
        return { Rename::Failed };
    }
    const QFileInfo original(path);
    const auto from = QFile::encodeName(original.fileName());
    const int parent = ::open(QFile::encodeName(original.absolutePath()).constData(), O_DIRECTORY | O_PATH | O_CLOEXEC);
    if (parent < 0) {
        return { Rename::Changed };
    }
    const auto closeParent = qScopeGuard([parent] { ::close(parent); });
    const auto folder = removal::directoryObject(parent);
    // A direct child's name also identifies its restore record. Check
    // the opened parent because the bin may be reached through an alias.
    const auto data = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    if (folder == removal::directoryObject(data + QStringLiteral("/Trash/files"))) {
        return { Rename::Failed };
    }
    const int pin = ::openat(parent, from.constData(), O_PATH | O_NOFOLLOW | O_CLOEXEC);
    if (pin < 0) {
        return { Rename::Changed };
    }
    const auto closePin = qScopeGuard([pin] { ::close(pin); });
    const auto expected = removal::identify(pin, folder);
    if (removal::entryKey(expected) != key || expected != removal::identify(path)) {
        return { Rename::Changed };
    }
    if (::renameat2(parent, from.constData(), parent, QFile::encodeName(name).constData(), RENAME_NOREPLACE) != 0) {
        return { errno == EEXIST ? Rename::Taken : Rename::Failed };
    }
    // A rename changes ctime. The open descriptor pins the old inode
    // through publication. If the source changed at the syscall, never
    // offer Undo, start another rename or select the unexpected object.
    const auto result = removal::publication(original.absoluteDir().filePath(name));
    if (!result.identity.valid() || result.identity != removal::identify(pin, folder)) {
        return { Rename::Uncertain };
    }
    return { Rename::Renamed, result };
}

} // namespace vela::files
