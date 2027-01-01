// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "processlaunch.h"
#include "fileops.h"
#include "../../common/filetransferrequest.h"
#include "newitem.h"
#include "permanentremoval.h"
#include "../../common/executablefile.h"

#include "appmodel.h"
#include "foldermodel.h"
#include "keepawake.h"
#include "links.h"
#include "peek.h"
#include "systemactions.h"
#include "transferlocks.h"
#include "../../common/shellquote.h"

#include <QClipboard>
#include <QCollator>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QLocalSocket>
#include <QMimeData>
#include <QMimeDatabase>
#include <QPointer>
#include <QProcess>
#include <QSettings>
#include <QScreen>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QWindow>
#include <QThreadPool>
#include <QStorageInfo>
#include <QAbstractListModel>
#include <QTimer>
#include <QTemporaryDir>
#include <QUrl>
#include <QVariantMap>

#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <utility>

namespace {

// For KeepAwake, seen by every user of the computer.
QString awakeReason()
{
    return QCoreApplication::translate("Files", "Working on files");
}

QString trashDir()
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QStringLiteral("/Trash");
}

bool sameDevice(const QString& a, const QString& b)
{
    struct stat sa {};
    struct stat sb {};
    return ::lstat(QFile::encodeName(a).constData(), &sa) == 0 && ::stat(QFile::encodeName(b).constData(), &sb) == 0
        && sa.st_dev == sb.st_dev;
}

/** Launch a file action in its working directory with Vela's private defaults removed. */
bool runDetached(const QString& program, const QStringList& arguments, const QString& directory)
{
    return vela::process::startDetached(program, arguments, directory);
}

// "photo.jpg" -> "photo - Copy.jpg", when pasting into the same folder.
QString copyName(const QFileInfo& source)
{
    const bool hasSuffix = !source.isDir() && !source.suffix().isEmpty() && !source.completeBaseName().isEmpty();
    return hasSuffix ? source.completeBaseName() + QCoreApplication::translate("Files", " - Copy.") + source.suffix()
                     : source.fileName() + QCoreApplication::translate("Files", " - Copy");
}

using vela::files::temporaryName;

// QDir::entryInfoList also returns an empty list on a read error. An
// incomplete enumeration must never authorize replacing an old item.
std::optional<QStringList> sourceChildren(const QString& directory, const std::atomic_bool& stop)
{
    QStringList names;
    std::error_code error;
    std::filesystem::directory_iterator it(QFile::encodeName(directory).constData(), error);
    while (!error && !stop.load() && it != std::filesystem::directory_iterator()) {
        const auto bytes = QByteArray::fromStdString(it->path().filename().native());
        const auto name = QFile::decodeName(bytes);
        if (QFile::encodeName(name) != bytes) {
            return std::nullopt;
        }
        names.append(name);
        it.increment(error);
    }
    if (error || stop.load()) {
        return std::nullopt;
    }
    names.sort(Qt::CaseInsensitive);
    return names;
}

bool openRegularFile(QFile& file, const QByteArray& path)
{
    const int fd = ::open(path.constData(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    struct stat st { };
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)
        || !file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
        ::close(fd);
        return false;
    }
    return true;
}

QByteArray fileDigest(QFile& file, qint64 size, const std::atomic_bool& stop)
{
    if (!file.seek(0) || file.size() != size) {
        return {};
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    while (size > 0) {
        if (stop.load()) {
            return {};
        }
        const auto count = std::min<qint64>(size, 1 << 20);
        const auto chunk = file.read(count);
        if (chunk.size() != count) {
            return {};
        }
        hash.addData(chunk);
        size -= count;
    }
    return hash.result();
}

QByteArray fileDigest(const QByteArray& path, qint64 size, const std::atomic_bool& stop)
{
    QFile file;
    return openRegularFile(file, path) ? fileDigest(file, size, stop) : QByteArray();
}

QByteArray rawLinkTarget(const QByteArray& path)
{
    char target[PATH_MAX];
    const auto length = ::readlink(path.constData(), target, sizeof(target));
    return length > 0 && length < PATH_MAX ? QByteArray(target, length) : QByteArray();
}

// A writer can change bytes before we observe the new ctime after a
// rename or an unlink. Compare against the source, independently of ctime.
bool sameContents(
    const QByteArray& source, const QByteArray& destination, off_t size, bool symlink, const std::atomic_bool& stop)
{
    if (symlink) {
        // Compare the stored targets, including relative and dangling links.
        // Reject truncation even if the two prefixes happen to match.
        const auto original = rawLinkTarget(source);
        return size > 0 && original.size() == size && original == rawLinkTarget(destination);
    }
    QFile original;
    QFile copy;
    if (!openRegularFile(original, source) || !openRegularFile(copy, destination) || original.size() != size
        || copy.size() != size) {
        return false;
    }
    while (size > 0) {
        if (stop.load()) {
            return false;
        }
        const auto count = std::min<off_t>(size, 1 << 20);
        const auto bytes = original.read(count);
        if (bytes.size() != count || bytes != copy.read(count)) {
            return false;
        }
        size -= count;
    }
    return true;
}

// Only copy-based moves need a removal list. Record parents before children
// so that cleanup can remove them in reverse order without a recursive delete.
struct CopiedSource {
    struct Links {
        timespec changed {};
        nlink_t count = 0;
    };

    QByteArray path;
    dev_t device = 0;
    ino_t inode = 0;
    timespec modified {};
    Links links;
    off_t size = 0;
    bool directory = false;
    bool symlink = false;
    ino_t publishedInode = 0;
    timespec publishedChange {};

    // Writing, setting permissions and renaming all change ctime. Capture
    // it after publication, still requiring the original staging inode.
    bool recordPublication(const QByteArray& destination, dev_t deviceId)
    {
        struct stat st { };
        if (::lstat(destination.constData(), &st) != 0 || st.st_dev != deviceId || st.st_ino != publishedInode
            || (!directory && st.st_size != size)) {
            return false;
        }
        publishedChange = st.st_ctim;
        return true;
    }

    bool publishedAt(const QByteArray& destination, dev_t deviceId, const Links* remaining = nullptr) const
    {
        // A pre-existing destination hard link shares the source's ctime
        // change when we remove another name for the same inode.
        const auto changed =
            remaining && deviceId == device && publishedInode == inode ? remaining->changed : publishedChange;
        struct stat st { };
        return ::lstat(destination.constData(), &st) == 0 && st.st_dev == deviceId && st.st_ino == publishedInode
            && (directory
                || (st.st_size == size && st.st_ctim.tv_sec == changed.tv_sec
                    && st.st_ctim.tv_nsec == changed.tv_nsec));
    }

    bool matches(bool removing, const Links& expected, int fd = -1) const
    {
        struct stat st { };
        const int result = fd < 0 ? ::lstat(path.constData(), &st) : ::fstat(fd, &st);
        if (result != 0 || st.st_dev != device || st.st_ino != inode) {
            return false;
        }
        // Removing children changes the directory's timestamps and link count.
        if (removing && directory) {
            return true;
        }
        return st.st_size == size && st.st_mtim.tv_sec == modified.tv_sec && st.st_mtim.tv_nsec == modified.tv_nsec
            && st.st_nlink == expected.count && st.st_ctim.tv_sec == expected.changed.tv_sec
            && st.st_ctim.tv_nsec == expected.changed.tv_nsec;
    }
};

// A same-device replacement should preserve the inode even if the user
// cannot read its bytes. Pin the source, publish a second name for the
// very same object, then claim the source name before removing it.
class LinkedMove {
public:
    explicit LinkedMove(const CopiedSource& source)
        : original(vela::files::removal::identify(QFile::decodeName(source.path)))
        , fd(::open(source.path.constData(), O_PATH | O_NOFOLLOW | O_CLOEXEC))
    {
    }
    LinkedMove(const LinkedMove&) = delete;
    LinkedMove& operator=(const LinkedMove&) = delete;
    ~LinkedMove()
    {
        if (fd >= 0) {
            ::close(fd);
        }
    }

    bool valid(const CopiedSource& source) const
    {
        struct stat st { };
        return original.valid() && fd >= 0 && ::fstat(fd, &st) == 0 && st.st_dev == source.device
            && st.st_ino == source.inode && !S_ISDIR(st.st_mode)
            && original == vela::files::removal::identify(fd, original.parent) && source.matches(false, source.links);
    }

    bool create(int parent, const QByteArray& name) const
    {
        // Follow the procfs reference to this O_PATH descriptor, never
        // the source's mutable name or the target of a pinned symlink.
        const auto pinned = QByteArray("/proc/self/fd/") + QByteArray::number(fd);
        return ::linkat(AT_FDCWD, pinned.constData(), parent, name.constData(), AT_SYMLINK_FOLLOW) == 0;
    }

    bool refresh(CopiedSource& source, bool linked) const
    {
        struct stat st { };
        // Both link and rename change ctime. Only link changes nlink.
        if (::fstat(fd, &st) != 0 || st.st_nlink != source.links.count + (linked ? 1 : 0)) {
            return false;
        }
        source.links = { st.st_ctim, st.st_nlink };
        return source.matches(false, source.links);
    }

    bool sourceSurvives(const CopiedSource& source) const
    {
        using namespace vela::files::removal;
        // The temporary may be the last name of an edited object after
        // a writer replaced the source. Check the original name against
        // the pinned inode again, independent of the exchange result.
        const auto named = identify(QFile::decodeName(source.path));
        struct stat st { };
        return named.valid() && named.parent == original.parent && named.item == original.item
            && named == identify(fd, original.parent) && ::fstat(fd, &st) == 0 && st.st_nlink > 1;
    }

    bool finish(
        const CopiedSource& source, const QString& destination, const std::atomic_bool& stop, QString& recovery) const
    {
        using namespace vela::files::removal;
        const auto id = identify(fd, original.parent);
        if (!id.valid() || id.item != original.item || !source.matches(false, source.links)
            || !source.publishedAt(QFile::encodeName(destination), source.device)) {
            return false;
        }
        Plan plan;
        plan.targets.append({ QFile::decodeName(source.path), id });
        const auto result = execute(confirm(plan, stop), {}, stop, [](qsizetype, const QString&) {});
        if (result.size() != 1) {
            return false;
        }
        recovery = result.front().recovery;
        return result.front().status == Status::Deleted;
    }

private:
    const vela::files::removal::Identity original;
    const int fd;
};

// A staged tree changes its root name at publication. The relative paths
// of its children stay the same.
QByteArray publishedPath(const QList<CopiedSource>& entries, const CopiedSource& entry, const QByteArray& target)
{
    return target + entry.path.mid(entries.first().path.size());
}

bool verifyCopies(const QList<CopiedSource>& entries, const QByteArray& target, dev_t syncDevice,
    const std::atomic_bool& stop, bool compareBytes)
{
    if (compareBytes) {
        for (const auto& entry : entries) {
            if (stop.load()) {
                return false;
            }
            if (entry.directory || (entry.device == syncDevice && entry.inode == entry.publishedInode)) {
                continue;
            }
            const auto published = publishedPath(entries, entry, target);
            if (!entry.matches(false, entry.links) || !entry.publishedAt(published, syncDevice)
                || !sameContents(entry.path, published, entry.size, entry.symlink, stop)) {
                return false;
            }
        }
    }
    // Comparing a large file can take long enough for an earlier entry to
    // change. Recheck the entire set before allowing either cleanup.
    for (const auto& entry : entries) {
        const auto published = publishedPath(entries, entry, target);
        if (stop.load() || !entry.matches(false, entry.links) || !entry.publishedAt(published, syncDevice)) {
            return false;
        }
    }
    return !entries.isEmpty() && !stop.load();
}

// A moved directory can be replaced by a symlink back to itself. Checking
// the child's inode alone would then authorize deletion outside the tree.
struct CleanupFolders {
    using Identity = QPair<quint64, quint64>;
    QHash<QByteArray, Identity> folders;

    bool parentsMatch(const QByteArray& root, const QByteArray& path, bool allowMount = false) const
    {
        for (auto end = path.indexOf('/', root.size()); end >= 0; end = path.indexOf('/', end + 1)) {
            const auto parent = path.left(end);
            const auto expected = folders.constFind(parent);
            if (expected == folders.cend() || !vela::files::matchesDirectory(parent, *expected, allowMount)) {
                return false;
            }
        }
        return true;
    }
};

bool removeCopiedSources(const QList<CopiedSource>& entries, const QString& destination, dev_t syncDevice,
    const std::atomic_bool& stop, bool contentsVerified, const auto& sharedLink, const auto& destinationFolder,
    QString& recovery)
{
    const auto target = QFile::encodeName(destination);
    // Exchanges already checked the bytes before discarding the old item.
    // Recheck all metadata even then, before removing any source entries.
    if (!verifyCopies(entries, target, syncDevice, stop, !contentsVerified)) {
        return false;
    }
    QHash<QPair<dev_t, ino_t>, CopiedSource::Links> unlinked;
    CleanupFolders sources;
    CleanupFolders destinations;
    for (const auto& entry : entries) {
        if (entry.directory) {
            sources.folders.insert(entry.path, { entry.device, entry.inode });
            destinations.folders.insert(publishedPath(entries, entry, target), { syncDevice, entry.publishedInode });
        }
    }
    using namespace vela::files::removal;
    const auto base = QFileInfo(QFile::decodeName(entries.first().path)).absolutePath();
    const auto bin = trashDir();
    SourceCleanup cleanup(base == bin + QStringLiteral("/files") ? bin : base);
    for (auto it = entries.crbegin(); it != entries.crend(); ++it) {
        const auto key = qMakePair(it->device, it->inode);
        const auto expected = unlinked.value(key, it->links);
        const auto published = publishedPath(entries, *it, target);
        if (expected.count != it->links.count && !sameContents(it->path, published, it->size, it->symlink, stop)) {
            return false;
        }
        // Pin the entry before checking it. Copy fallback must not unlink
        // a writer's later save at the original name. Keep the same pin
        // through cleanup to observe link-count changes on hard links.
        const int fd = ::open(it->path.constData(), O_PATH | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) {
            return false;
        }
        const auto closeLink = qScopeGuard([fd] { ::close(fd); });
        const auto path = QFile::decodeName(it->path);
        const auto id = identify(fd, directoryObject(QFileInfo(path).absolutePath()));
        // A merge may publish into an approved bind mount on the same
        // device. Only the source tree is being removed.
        if (stop.load() || !sources.parentsMatch(entries.first().path, it->path)
            || !destinations.parentsMatch(target, published, true) || !it->publishedAt(published, syncDevice, &expected)
            || !id.valid() || !it->matches(true, expected, fd) || stop.load()) {
            return false;
        }
        // The claim itself can race a save at the published name. Restore
        // the source if its verified copy no longer occupies that name.
        const auto result = cleanup.remove({ path, id }, stop, [&] {
            auto current = expected;
            if (it->device == syncDevice && it->publishedInode == it->inode) {
                // A pre-existing hard link shares the claim's ctime change.
                struct stat st { };
                if (::fstat(fd, &st) != 0 || st.st_nlink != expected.count) {
                    return false;
                }
                current.changed = st.st_ctim;
            }
            return destinationFolder.matches() && destinations.parentsMatch(target, published, true)
                && it->publishedAt(published, syncDevice, &current);
        });
        struct stat replacement { };
        if (result.status != Status::Deleted || ::lstat(it->path.constData(), &replacement) == 0 || errno != ENOENT) {
            recovery = result.recovery;
            return false;
        }
        if (!it->directory && expected.count > 1) {
            struct stat st { };
            if (::fstat(fd, &st) != 0 || st.st_dev != it->device || st.st_ino != it->inode
                || st.st_nlink != expected.count - 1) {
                return false;
            }
            const auto timeKey = [](timespec t) { return quint64(t.tv_sec) * 1000000000U + t.tv_nsec; };
            sharedLink(fd, timeKey(expected.changed), timeKey(st.st_ctim));
            unlinked.insert(key, { st.st_ctim, st.st_nlink });
        }
    }
    return true;
}

void sendToShell(const QByteArray& command)
{
    const QString runtimeDir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    const QString display = qEnvironmentVariable("WAYLAND_DISPLAY", QStringLiteral("wayland-0"));
    QLocalSocket socket;
    socket.connectToServer(runtimeDir + QStringLiteral("/vela-shell-") + display + QStringLiteral(".sock"));
    if (socket.waitForConnected(300)) {
        socket.write(command + '\n');
        socket.waitForBytesWritten(300);
    }
}

bool entryExists(const QString& path)
{
    return QFileInfo::exists(path) || QFileInfo(path).isSymLink();
}

bool pdfCompiledIn()
{
#ifdef VELA_FILES_PDF
    return true;
#else
    return false;
#endif
}

bool mediaCompiledIn()
{
#ifdef VELA_FILES_MEDIA
    return true;
#else
    return false;
#endif
}

QVariantMap fileDetails(const QString& path)
{
    const QMimeDatabase mimes;
    const QFileInfo info(path);
    QVariantMap out {
        { QStringLiteral("name"), info.fileName().isEmpty() ? path : info.fileName() },
        { QStringLiteral("location"), info.absolutePath() },
        { QStringLiteral("isDir"), info.isDir() },
        { QStringLiteral("modified"), info.lastModified() },
        { QStringLiteral("created"), info.birthTime().isValid() ? info.birthTime() : info.metadataChangeTime() },
    };
    const QMimeType mime = mimes.mimeTypeForFile(info);
    out[QStringLiteral("mime")] = mime.name();
    out[QStringLiteral("icon")] = info.isDir() ? QStringLiteral("folder") : mime.iconName();
    out[QStringLiteral("type")] = info.isDir() ? QCoreApplication::translate("Files", "File folder") : mime.comment();
    if (info.isDir()) {
        out[QStringLiteral("items")] = int(QDir(path).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).size());
    } else {
        out[QStringLiteral("size")] = double(info.size());
        out[QStringLiteral("sizeText")] = ::formatSize(info.size());
        // Only regular files are read: opening a FIFO with no writer blocks.
        if (info.isFile()) {
            QImageReader reader(path);
            if (reader.canRead()) {
                const QSize size = reader.size();
                if (size.isValid()) {
                    out[QStringLiteral("width")] = size.width();
                    out[QStringLiteral("height")] = size.height();
                }
            }
        }
    }
    if (info.isSymLink()) {
        out[QStringLiteral("target")] = info.symLinkTarget();
    }
    return out;
}

QString previewTextFromFile(const QString& path)
{
    const QMimeDatabase mimes;
    const QFileInfo info(path);
    if (!info.isFile() || info.size() > 8 * 1024 * 1024) {
        return {};
    }
    const QMimeType mime = mimes.mimeTypeForFile(info);
    if (!mime.inherits(QStringLiteral("text/plain")) && mime.name() != QLatin1String("application/json")
        && mime.name() != QLatin1String("application/xml")) {
        return {};
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    // The beginning is enough: the pane shows a few dozen lines.
    QString text = QString::fromUtf8(file.read(32 * 1024));
    text.replace(u'\t', QStringLiteral("    "));
    return text.isEmpty() ? QStringLiteral(" ") : text;
}

bool isReadableImage(const QString& path)
{
    // Never open FIFOs, sockets or device nodes.
    const QFileInfo info(path);
    return info.isFile() && QImageReader(path).canRead();
}

// bsdtar reads "-C dir" and "@archive" anywhere in its file list, even after
// "--": such names are passed as "./name".
QString archiveMemberArgument(const QString& name)
{
    return name.startsWith(u'-') || name.startsWith(u'@') ? QStringLiteral("./") + name : name;
}

} // namespace

QString trashOriginalLocation(const QString& trashedPath, vela::files::removal::Identity* observed)
{
    using namespace vela::files::removal;
    if (observed) {
        *observed = {};
    }
    const QFileInfo trashedInfo(trashedPath);
    const QString trashBase = trashDir();
    // A nested search result shares its top-level folder's record.
    // A separate top-level item can have exactly the same basename.
    if (trashedInfo.absolutePath() != trashBase + QStringLiteral("/files")) {
        return {};
    }
    const auto path = trashBase + QStringLiteral("/info/") + trashedInfo.fileName() + QStringLiteral(".trashinfo");
    // Even an unreadable or oversized record has an identity for
    // permanent deletion. Only a stable, readable file supplies a path.
    const auto before = identify(path);
    if (observed) {
        *observed = before;
    }
    const auto file = QFile::encodeName(path);
    const int fd = ::open(file.constData(), O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW | O_RDONLY | O_NOCTTY);
    if (fd < 0) {
        return {};
    }
    const auto closeRecord = qScopeGuard([fd] { ::close(fd); });
    struct stat record { };
    constexpr int limit = 64 * 1024;
    QFile info;
    if (!before.valid() || before != identify(fd, before.parent) || ::fstat(fd, &record) != 0
        || !S_ISREG(record.st_mode) || record.st_size > limit || !info.open(fd, QIODevice::ReadOnly)) {
        return {};
    }
    const auto contents = info.read(limit + 1);
    if (contents.size() != record.st_size || contents.size() > limit || before != identify(fd, before.parent)
        || before != identify(path)) {
        return {};
    }
    const auto lines = contents.split('\n');
    for (const QByteArray& line : lines) {
        if (line.startsWith("Path=")) {
            const QString decoded = QUrl::fromPercentEncoding(line.mid(5).trimmed());
            if (decoded.isEmpty() || decoded.startsWith(u'/')) {
                return decoded;
            }
            // FreeDesktop Trash spec allows paths relative to the topdir containing Trash.
            return QDir(QFileInfo(trashBase).absolutePath()).filePath(decoded);
        }
    }
    return {};
}

QString uniqueNameIn(const QString& directory, const QString& name)
{
    const QDir dir(directory);
    if (!entryExists(dir.filePath(name))) {
        return name;
    }
    const QFileInfo info(name);
    const bool hasSuffix = !info.suffix().isEmpty() && !info.completeBaseName().isEmpty()
        && !QFileInfo(dir.filePath(name)).isDir();
    const QString base = hasSuffix ? info.completeBaseName() : name;
    const QString suffix = hasSuffix ? u'.' + info.suffix() : QString();
    for (int n = 2;; ++n) {
        const QString candidate = base + QStringLiteral(" (%1)").arg(n) + suffix;
        if (!entryExists(dir.filePath(candidate))) {
            return candidate;
        }
    }
}

// ------------------------------------------------------------- long jobs --

struct FileOps::Job {
    int id = 0;
    QString title;
    QString doneTitle; // when the transfer is over
    QVariantList deletionResults;
    qint64 done = 0;
    qint64 total = 0;
    QString current;
    bool finished = false;
    QString error;
    QStringList sources;
    QString destination;
    std::shared_ptr<vela::files::DeviceLocks> deviceLocks;
    std::atomic<bool> cancelled { false };
};

// A stable item model: ordinary progress emits dataChanged for one row,
// rather than replacing the ListView's whole JavaScript array every 100 ms.
class TransferJobsModel final : public QAbstractListModel {
public:
    explicit TransferJobsModel(QObject* parent) : QAbstractListModel(parent) {}

    int rowCount(const QModelIndex& parent = {}) const override
    {
        return parent.isValid() ? 0 : int(m_rows.size());
    }
    QVariant data(const QModelIndex& index, int role) const override
    {
        if (!index.isValid() || index.row() < 0 || index.row() >= m_rows.size()
            || role != Qt::UserRole + 1) {
            return {};
        }
        return m_rows.at(index.row());
    }
    QHash<int, QByteArray> roleNames() const override
    {
        return { { Qt::UserRole + 1, QByteArrayLiteral("modelData") } };
    }

    void add(const QVariantMap& job)
    {
        // The newest copy must be visible even if several other jobs fill
        // the viewport; completed and failed cards remain below active jobs.
        beginInsertRows({}, 0, 0);
        m_rows.prepend(job);
        endInsertRows();
    }
    void update(int id, const QVariantMap& job)
    {
        for (int row = 0; row < m_rows.size(); ++row) {
            if (m_rows.at(row).value(QStringLiteral("id")).toInt() != id) {
                continue;
            }
            if (job.value(QStringLiteral("finished")).toBool()
                && !m_rows.at(row).value(QStringLiteral("finished")).toBool()
                && row != m_rows.size() - 1) {
                const int last = int(m_rows.size());
                beginMoveRows({}, row, row, {}, last);
                m_rows.move(row, last - 1);
                endMoveRows();
                row = last - 1;
            }
            m_rows[row] = job;
            emit dataChanged(index(row), index(row), { Qt::UserRole + 1 });
            return;
        }
    }
    void dismiss(int id)
    {
        for (int row = 0; row < m_rows.size(); ++row) {
            if (m_rows.at(row).value(QStringLiteral("id")).toInt() != id
                || !m_rows.at(row).value(QStringLiteral("finished")).toBool()) {
                continue;
            }
            beginRemoveRows({}, row, row);
            m_rows.removeAt(row);
            endRemoveRows();
            return;
        }
    }

private:
    QList<QVariantMap> m_rows;
};

FileOps::FileOps(AppModel* apps, QObject* parent)
    : QObject(parent)
    , m_apps(apps)
    , m_trashSelection(new vela::files::removal::TrashSelection(this))
    , m_jobModel(new TransferJobsModel(this))
    , m_previewGeneration(std::make_shared<std::atomic<quint64>>(0))
{
    m_transferPool.setMaxThreadCount(4);
    m_conflictPool.setMaxThreadCount(1);
    // Recycle Bin, Restore and Undo are renames: one at a time, in the order
    // asked, and never queued behind long copies.
    m_metadataPool.setMaxThreadCount(1);
    // Serialize fallback copies through publication so each sees earlier restore names.
    m_restorePool.setMaxThreadCount(1);
    m_quickPool.setMaxThreadCount(2);
    connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, this, [this] {
        ++m_clipboardRevision;
        emit clipboardChanged();
    });
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (bus.isConnected()) {
        bus.registerObject(QStringLiteral("/org/vela/Files/Transfers"), this,
            QDBusConnection::ExportScriptableSlots);
        bus.connect(QString(), QStringLiteral("/org/vela/Files/Transfers"),
            QStringLiteral("org.vela.Files.Transfers"), QStringLiteral("RequestSnapshot"),
            this, SLOT(publishSnapshot()));
    }
}

FileOps::~FileOps()
{
    m_stopConflictScan->store(true);
    m_previewGeneration->fetch_add(1);
    for (const auto& job : std::as_const(m_jobs)) {
        job->cancelled = true;
    }
    m_quickPool.clear();
    m_metadataPool.clear();
    m_restorePool.clear();
    m_transferPool.clear();
    m_conflictPool.clear();
}

std::shared_ptr<FileOps::Job> FileOps::createJob(
    const QString& title, const QString& doneTitle, const QStringList& sources, const QString& destination)
{
    auto job = std::make_shared<Job>();
    job->id = m_nextJob++;
    job->title = title;
    job->doneTitle = doneTitle;
    job->sources = sources;
    job->destination = destination;
    m_jobs.append(job);
    m_jobModel->add(jobAsMap(*job));
    emit jobsChanged();
    publishJob(job->id);
    return job;
}

QVariantMap FileOps::jobAsMap(const Job& job) const
{
    return {
        { QStringLiteral("id"), job.id },
        { QStringLiteral("title"), job.title },
        { QStringLiteral("doneTitle"), job.doneTitle },
        { QStringLiteral("done"), double(job.done) },
        { QStringLiteral("total"), double(job.total) },
        { QStringLiteral("current"), job.current },
        { QStringLiteral("finished"), job.finished },
        { QStringLiteral("hasResults"), !job.deletionResults.isEmpty() },
        { QStringLiteral("error"), job.error },
    };
}

QVariantList FileOps::jobs() const
{
    QVariantList out;
    for (const auto& job : m_jobs) {
        out.append(jobAsMap(*job));
    }
    return out;
}

QAbstractItemModel* FileOps::jobModel() const
{
    return m_jobModel;
}

int FileOps::activeJobCount() const
{
    return m_pendingCommands + int(std::count_if(m_jobs.cbegin(), m_jobs.cend(), [](const std::shared_ptr<Job>& job) {
        return !job->finished;
    }));
}

bool FileOps::pathsOnDevice(const QStringList& sources, const QString& destination, const QString& device)
{
    if (device.isEmpty()) {
        return false;
    }
    return vela::files::transferDevices(sources, destination).contains(vela::files::canonicalDevice(device));
}

bool FileOps::activeOnDevice(const QString& device) const
{
    for (const auto& job : m_jobs) {
        if (!job->finished && pathsOnDevice(job->sources, job->destination, device)) {
            return true;
        }
    }
    return false;
}

void FileOps::setEjectGuard(std::function<bool(const QStringList&, const QString&)> guard)
{
    m_ejectGuard = std::move(guard);
}

void FileOps::publishJob(int id, bool snapshot) const
{
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) return;
    for (const auto& job : m_jobs) {
        if (job->id != id) continue;
        QDBusMessage msg = QDBusMessage::createSignal(QStringLiteral("/org/vela/Files/Transfers"),
            QStringLiteral("org.vela.Files.Transfers"),
            snapshot ? QStringLiteral("Snapshot") : QStringLiteral("Changed"));
        msg << bus.baseService() << job->id << job->title << qlonglong(job->done)
            << qlonglong(job->total) << job->current << job->finished << job->error;
        bus.send(msg);
        break;
    }
}

void FileOps::publishRemoved(int id) const
{
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) return;
    QDBusMessage msg = QDBusMessage::createSignal(QStringLiteral("/org/vela/Files/Transfers"),
        QStringLiteral("org.vela.Files.Transfers"), QStringLiteral("Removed"));
    msg << bus.baseService() << id;
    bus.send(msg);
}

void FileOps::publishSnapshot()
{
    for (const auto& job : m_jobs) publishJob(job->id, true);
}

void FileOps::Cancel(int id)
{
    cancelJob(id);
}

void FileOps::updateJob(int id, qint64 done, qint64 total, const QString& current, bool finished, const QString& error)
{
    for (const auto& job : std::as_const(m_jobs)) {
        if (job->id == id) {
            job->done = done;
            job->total = total;
            job->current = current;
            job->finished = finished;
            job->error = error;
            m_jobModel->update(id, jobAsMap(*job));
            break;
        }
    }
    emit jobsChanged();
    publishJob(id);
}

void FileOps::cancelJob(int id)
{
    for (const auto& job : std::as_const(m_jobs)) {
        if (job->id == id) {
            job->cancelled = true;
        }
    }
}

void FileOps::dismissJob(int id)
{
    const qsizetype before = m_jobs.size();
    m_jobs.removeIf([id](const std::shared_ptr<Job>& job) { return job->id == id && job->finished; });
    if (m_jobs.size() != before) {
        m_jobModel->dismiss(id);
        publishRemoved(id);
        emit jobsChanged();
    }
}

std::optional<FileOps::Conflict> FileOps::Conflict::read(const QByteArray& path)
{
    struct stat st { };
    if (::lstat(path.constData(), &st) != 0) {
        return std::nullopt;
    }
    return Conflict { { st.st_dev, st.st_ino }, st.st_ctim.tv_sec, st.st_ctim.tv_nsec, st.st_mtim.tv_sec,
        st.st_mtim.tv_nsec, st.st_size, S_ISDIR(st.st_mode), S_ISREG(st.st_mode), st.st_nlink > 1, {} };
}

bool FileOps::Conflict::matches(const QString& path, bool merging) const
{
    const auto current = read(QFile::encodeName(path));
    // Directory timestamps can change as children arrive. Each child has
    // its own approval, and a merge must still use the scanned directory.
    return current && current->identity == identity
        && (merging
            || (current->changedSeconds == changedSeconds && current->changedNanos == changedNanos
                && current->size == size));
}

// A private staging name can be claimed by another writer. Record only
// entries created by this job, parents first, even for an ordinary copy.
struct FileOps::Staging {
    QList<QPair<QByteArray, Conflict>> entries;
    bool verifyWrites = false;
    QFile rootFile;
    QByteArray rootDigest;

    bool record(const QByteArray& path, dev_t device, ino_t inode)
    {
        const auto item = Conflict::read(path);
        if (!item || item->identity != qMakePair<quint64, quint64>(device, inode)) {
            return false;
        }
        if (!entries.isEmpty() && entries.first().first == path) {
            // Refresh the directory after populating its children.
            entries.first().second = *item;
        } else {
            entries.append({ path, *item });
        }
        return true;
    }

    // A writer may have edited the inode before record() could see its
    // post-rename ctime. Compare with the bytes we wrote, even for children.
    bool verifyLastWrite(QFile& file, const QByteArray& digest, const std::atomic_bool& stop)
    {
        const auto& [path, expected] = entries.constLast();
        if (fileDigest(file, expected.size, stop) != digest || Conflict::read(path) != expected) {
            // Cleanup must leave the unverified entry and its parents alone.
            entries.removeLast();
            return false;
        }
        if (&file == &rootFile) {
            // The exchange changes the root's ctime a second time.
            rootDigest = digest;
        }
        return true;
    }

    bool publishedAt(const QByteArray& target, const std::atomic_bool& stop)
    {
        const auto& [root, expected] = entries.constFirst();
        const auto published = Conflict::read(target);
        if (!published || !expected.sameItem(*published)) {
            return false;
        }
        if (expected.regular
            && (fileDigest(rootFile, expected.size, stop) != rootDigest || Conflict::read(target) != published)) {
            return false;
        }
        // Only the root was renamed. Children kept their relative paths.
        for (auto it = entries.cbegin() + 1; it != entries.cend(); ++it) {
            if (stop.load()) {
                return false;
            }
            const auto current = Conflict::read(target + it->first.mid(root.size()));
            if (!current || current->identity != it->second.identity
                || (!current->directory && *current != it->second)) {
                return false;
            }
        }
        return true;
    }

    bool remove(const QByteArray& root) const
    {
        if (entries.isEmpty()) {
            return !Conflict::read(root) && errno == ENOENT;
        }
        CleanupFolders parents;
        for (const auto& [path, item] : entries) {
            if (item.directory) {
                const auto current = Conflict::read(path);
                if (current ? current->identity != item.identity : errno != ENOENT) {
                    return false;
                }
                parents.folders.insert(path, item.identity);
            }
        }
        bool complete = true;
        for (auto it = entries.crbegin(); it != entries.crend(); ++it) {
            const auto& [path, item] = *it;
            const auto current = Conflict::read(path);
            if (!current && errno == ENOENT) {
                continue;
            }
            if (!current || current->identity != item.identity || (!item.directory && *current != item)
                || !parents.parentsMatch(root, path)
                || (::unlinkat(AT_FDCWD, path.constData(), item.directory ? AT_REMOVEDIR : 0) != 0
                    && errno != ENOENT)) {
                complete = false;
            }
        }
        return complete;
    }
};

// Keep the pre-exchange bytes independent of the ctime observed after
// rename. An open writer can change the old file and restore its mtime.
struct FileOps::Exchange {
    QByteArray oldFile;
    QHash<QPair<quint64, quint64>, QByteArray> repeatedLinks;
    QByteArray publishedPath;
    std::optional<Conflict> published;

    bool replacementUnchanged() const { return published && Conflict::read(publishedPath) == published; }

    bool verifyOldFile(const QByteArray& path, const Conflict& exchanged, const std::atomic_bool& stop) const
    {
        return oldFile.isEmpty()
            || (Conflict::read(path) == exchanged && fileDigest(path, exchanged.size, stop) == oldFile);
    }
};

// A file replacing a folder discards the entire old tree. A write below a
// subfolder need not change the root's timestamps. Keep this inventory
// separate from the names approved for a folder merge.
struct FileOps::ReplacementTree {
    QPair<quint64, quint64> rootIdentity;
    QMap<QByteArray, Conflict> entries;

    bool sameRoot(const QByteArray& root) const
    {
        const auto current = Conflict::read(root);
        return current && current->directory && current->identity == rootIdentity;
    }

    static std::shared_ptr<ReplacementTree> scan(const QByteArray& root, const std::atomic_bool& stop)
    {
        const auto folder = Conflict::read(root);
        if (!folder || !folder->directory || stop.load()) {
            return {};
        }
        auto tree = std::make_shared<ReplacementTree>();
        tree->rootIdentity = folder->identity;
        // Unlike QDirIterator, report failures opening or reading a directory.
        // The default iterator does not descend into directory symlinks.
        std::error_code error;
        std::filesystem::recursive_directory_iterator it(root.constData(), error);
        while (!error && !stop.load() && it != std::filesystem::recursive_directory_iterator()) {
            const auto path = QByteArray::fromStdString(it->path().native());
            const auto entry = Conflict::read(path);
            // Never descend into a filesystem outside the exchange's sync.
            if (!entry || entry->identity.first != tree->rootIdentity.first
                || (entry->directory && !vela::files::matchesDirectory(path, entry->identity))) {
                return {};
            }
            tree->entries.insert(path.mid(root.size()), *entry);
            it.increment(error);
        }
        return error || stop.load() || !tree->sameRoot(root) ? nullptr : tree;
    }

    bool matches(const QByteArray& root, const std::atomic_bool& stop) const
    {
        const auto current = scan(root, stop);
        return current && current->rootIdentity == rootIdentity && current->entries == entries;
    }

    bool prepare(const QByteArray& root, Exchange& checks, const std::atomic_bool& stop) const
    {
        // Only repeated names in this tree need a content baseline. Fail
        // before publication if we cannot read one of the required files.
        QSet<QPair<quint64, quint64>> seen;
        for (auto it = entries.cbegin(); it != entries.cend(); ++it) {
            if (stop.load()) {
                return false;
            }
            if (it->directory || !it->shared || checks.repeatedLinks.contains(it->identity)) {
                continue;
            }
            if (!seen.contains(it->identity)) {
                seen.insert(it->identity);
                continue;
            }
            const auto path = root + it.key();
            if (Conflict::read(path) != it.value()) {
                return false;
            }
            const auto bytes = it->regular ? fileDigest(path, it->size, stop) : QByteArray();
            if (it->regular && bytes.isEmpty()) {
                return false;
            }
            checks.repeatedLinks.insert(it->identity, bytes);
        }
        return matches(root, stop);
    }

    bool remove(const QByteArray& root, const Exchange& checks, const std::atomic_bool& stop) const
    {
        if (!matches(root, stop) || !checks.replacementUnchanged()) {
            return false;
        }
        // Reverse lexical order puts children before parents. Never perform
        // a fresh recursive delete that could pick up an unapproved arrival.
        QSet<QPair<quint64, quint64>> unlinked;
        CleanupFolders parents;
        parents.folders.insert(root, rootIdentity);
        for (auto it = entries.cbegin(); it != entries.cend(); ++it) {
            if (it->directory) {
                parents.folders.insert(root + it.key(), it->identity);
            }
        }
        for (auto it = entries.cend(); it != entries.cbegin();) {
            --it;
            const auto path = root + it.key();
            const auto current = Conflict::read(path);
            if (stop.load() || !current || current->identity != it->identity) {
                return false;
            }
            // Unlinking a sibling can change ctime. Compare its remaining
            // names against the bytes read before the exchange.
            const auto baseline = checks.repeatedLinks.constFind(it->identity);
            if (!it->directory && !unlinked.contains(it->identity) && *current != it.value()) {
                return false;
            }
            if (baseline != checks.repeatedLinks.cend()) {
                if (!it->sameItem(*current) || (it->regular && fileDigest(path, it->size, stop) != *baseline)
                    || Conflict::read(path) != current) {
                    return false;
                }
                unlinked.insert(it->identity);
            }
            // A scan, a digest read or an earlier unlink can outlive
            // the verified replacement. Stop before discarding more data.
            if (stop.load() || !checks.replacementUnchanged() || !parents.parentsMatch(root, path) || stop.load()
                || ::unlinkat(AT_FDCWD, path.constData(), it->directory ? AT_REMOVEDIR : 0) != 0) {
                return false;
            }
        }
        // Even an empty directory may have been replaced since the scan.
        return !stop.load() && checks.replacementUnchanged() && sameRoot(root) && !stop.load()
            && ::rmdir(root.constData()) == 0;
    }
};

bool FileOps::Conflict::prepareExchange(const QString& path, Exchange& checks, const std::atomic_bool& stop) const
{
    if (stop.load() || !matches(path)) {
        return false;
    }
    const auto root = QFile::encodeName(path);
    if (directory && (!replacement || !replacement->prepare(root, checks, stop))) {
        return false;
    }
    if (regular) {
        checks.oldFile = fileDigest(root, size, stop);
        if (checks.oldFile.isEmpty()) {
            return false;
        }
    }
    return !stop.load() && matches(path);
}

bool FileOps::Conflict::sameItem(const Conflict& other) const
{
    // Renaming and unlinking another name both change ctime.
    return identity == other.identity && size == other.size && modifiedSeconds == other.modifiedSeconds
        && modifiedNanos == other.modifiedNanos;
}

bool FileOps::Conflict::removeExchanged(
    const QString& path, const Conflict& exchanged, const Exchange& checks, const std::atomic_bool& stop) const
{
    // The exchange changes ctime, but preserves size and mtime. Check
    // both the approval and the metadata captured before the final sync.
    const auto root = QFile::encodeName(path);
    if (!sameItem(exchanged) || read(root) != exchanged || stop.load()) {
        return false;
    }
    if (directory) {
        return replacement && replacement->rootIdentity == exchanged.identity
            && replacement->remove(root, checks, stop);
    }
    // A symlink to the moved folder can still resolve every child we
    // verified. Recheck the published root itself after the last lookup.
    return checks.replacementUnchanged() && !stop.load() && QFile::remove(path);
}

bool FileOps::Returning::current() const
{
    return batch->current(target);
}

// Hold the destination across questions and the worker queue. Path checks
// alone leave a gap between the last check and rename. Publish relative to
// this descriptor so a replacement at the original path cannot receive data.
struct FileOps::Destination {
    explicit Destination(const QString& path)
        : directory(QDir(path).absolutePath())
        , bytes(QFile::encodeName(directory))
        , fd(::open(bytes.constData(), O_DIRECTORY | O_PATH | O_CLOEXEC))
    {
    }
    Destination(const Destination&) = delete;
    Destination& operator=(const Destination&) = delete;
    ~Destination()
    {
        if (fd >= 0) {
            ::close(fd);
        }
    }

    bool accepts(const QString& id) const
    {
        using namespace vela::files::removal;
        return matches() && (id.isEmpty() || directoryKey(directoryObject(fd)) == id);
    }

    QString anchored() const { return QStringLiteral("/proc/self/fd/%1").arg(fd); }

    bool matches() const
    {
        struct stat original { };
        struct stat current { };
        return fd >= 0 && ::fstat(fd, &original) == 0 && ::stat(bytes.constData(), &current) == 0
            && original.st_dev == current.st_dev && original.st_ino == current.st_ino;
    }

    bool publish(const QString& from, const QString& to, unsigned flags) const
    {
        const auto relative = QDir(directory).relativeFilePath(QFileInfo(to).absoluteFilePath());
        if (!matches() || relative == QLatin1String("..") || relative.startsWith(QLatin1String("../"))
            || !QDir::isRelativePath(relative)) {
            errno = ESTALE;
            return false;
        }
        // A temporary in this directory must stay on the same descriptor,
        // including both sides of an atomic exchange.
        const auto source = QFileInfo(from).absoluteFilePath();
        const bool local = vela::files::pathContains(directory, source);
        const QByteArray name = QFile::encodeName(local ? QDir(directory).relativeFilePath(source) : source);
        return ::renameat2(local ? fd : AT_FDCWD, name.constData(), fd, QFile::encodeName(relative).constData(), flags)
            == 0;
    }

    vela::files::removal::Publication shortcut(const QString& path, const QString& target) const
    {
        using namespace vela::files::removal;
        const auto owner = directoryObject(fd);
        const QByteArray source = QFile::encodeName(QFileInfo(target).absoluteFilePath());
        const auto temporary = vela::files::temporaryName(path);
        const auto temp = QFile::encodeName(QFileInfo(temporary).fileName());
        if (!matches() || ::symlinkat(source.constData(), fd, temp.constData()) != 0) {
            return {};
        }
        // symlinkat returns no handle. Pin and verify the private name
        // before publication. Undo must never adopt the next occupant.
        const int pin = ::openat(fd, temp.constData(), O_PATH | O_NOFOLLOW | O_CLOEXEC);
        if (pin < 0) {
            return {};
        }
        const auto closeLink = qScopeGuard([pin] { ::close(pin); });
        QByteArray bytes(source.size() + 1, Qt::Uninitialized);
        if (::readlinkat(pin, "", bytes.data(), bytes.size()) != source.size() || !bytes.startsWith(source)) {
            return {};
        }
        if (!publish(temporary, path, RENAME_NOREPLACE)) {
            const auto held = identify(pin, owner);
            if (held.valid() && identify(QDir(anchored()).filePath(QFile::decodeName(temp))) == held) {
                ::unlinkat(fd, temp.constData(), 0);
            }
            return {};
        }
        const auto item = publication(path);
        if (!item.identity.valid() || item.identity != identify(pin, owner)) {
            return {};
        }
        return item;
    }

    const QString directory;
    const QByteArray bytes;
    const int fd;
};

// Before copying or moving: is there already something with the same name?
bool FileOps::requestTransfer(Transfer transfer)
{
    if (!transfer.destination || !transfer.destination->matches()) {
        emit failed(QCoreApplication::translate("Files", "Couldn't write to %1").arg(transfer.directory));
        return false;
    }
    int conflicts = 0;
    for (const QString& source : transfer.sources) {
        const QFileInfo info(source);
        if (info.absolutePath() == QDir(transfer.directory).absolutePath()) {
            continue; // in the same folder: "- Copy" (or nothing, when moving)
        }
        if (entryExists(QDir(transfer.directory).filePath(info.fileName()))) {
            ++conflicts;
        }
    }
    if (conflicts > 0) {
        // The entire job waits, including items without a conflict. Do
        // not let a later occupant of a source name inherit that answer.
        for (const auto& source : std::as_const(transfer.sources)) {
            transfer.promptedSources.insert(source, vela::files::removal::identify(source));
        }
        m_pendingQueue.append(transfer);
        promptNextConflict();
        return true;
    }
    return startTransfer(transfer, QStringLiteral("keep"));
}

void FileOps::promptNextConflict()
{
    while (!m_awaitingConflict && !m_pendingQueue.isEmpty()) {
        Transfer& next = m_pendingQueue.first();
        if (!next.destination->matches()) {
            const QString folder = next.directory;
            m_pendingQueue.removeFirst();
            emit failed(QCoreApplication::translate("Files", "Couldn't write to %1").arg(folder));
            continue;
        }
        QList<QPair<QString, QString>> merges;
        QStringList replacements;
        int conflicts = 0;
        QString first;
        for (const QString& source : std::as_const(next.sources)) {
            const QFileInfo info(source);
            if (info.absolutePath() == QDir(next.directory).absolutePath()) {
                continue;
            }
            const QString dest = QDir(next.directory).filePath(info.fileName());
            if (const auto entry = Conflict::read(QFile::encodeName(dest)); entry && !next.conflicts.contains(dest)) {
                next.conflicts.insert(dest, *entry);
                if (entry->directory) {
                    if (!info.isSymLink() && info.isDir()) {
                        merges.append({ source, dest });
                    } else {
                        replacements.append(dest);
                    }
                }
                if (++conflicts == 1) {
                    first = info.fileName();
                }
            }
        }
        if (conflicts == 0) {
            const Transfer ready = m_pendingQueue.takeFirst();
            startTransfer(ready, QStringLiteral("keep"));
            continue;
        }
        m_awaitingConflict = true;
        if (merges.isEmpty() && replacements.isEmpty()) {
            emit conflict(conflicts, first, next.directory);
            return;
        }
        // Inspect overlapping and replaced directories off the UI thread.
        // A file appearing while the prompt is open must not become replaceable.
        QPointer<FileOps> self(this);
        m_conflictPool.start([self, merges, replacements, conflicts, first, stop = m_stopConflictScan,
                                 names = std::exchange(next.conflicts, {}),
                                 sources = std::exchange(next.promptedSources, {})]() mutable {
            for (const auto& dest : std::as_const(replacements)) {
                if (stop->load()) {
                    return;
                }
                names[dest].replacement = ReplacementTree::scan(QFile::encodeName(dest), *stop);
            }
            while (!stop->load() && !merges.isEmpty()) {
                const auto [source, dest] = merges.takeLast();
                QDirIterator entries(source, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
                while (!stop->load() && entries.hasNext()) {
                    entries.next();
                    const QString path = QDir(dest).filePath(entries.fileName());
                    const auto entry = Conflict::read(QFile::encodeName(path));
                    if (!entry) {
                        continue;
                    }
                    names.insert(path, *entry);
                    // Replacing a descendant need not touch the selected root.
                    sources.insert(entries.filePath(), vela::files::removal::identify(entries.filePath()));
                    const QFileInfo target(path);
                    if (!entries.fileInfo().isSymLink() && entries.fileInfo().isDir() && !target.isSymLink()
                        && target.isDir()) {
                        merges.append({ entries.filePath(), path });
                    }
                }
            }
            if (stop->load()) {
                return;
            }
            QMetaObject::invokeMethod(qApp, [self, names, sources, conflicts, first, stop] {
                if (stop->load() || !self || self->m_pendingQueue.isEmpty()) {
                    return;
                }
                Transfer& pending = self->m_pendingQueue.first();
                pending.conflicts = names;
                pending.promptedSources = sources;
                emit self->conflict(conflicts, first, pending.directory);
            });
        });
        return;
    }
}

void FileOps::resolveConflict(const QString& choice)
{
    if (m_pendingQueue.isEmpty() || m_pendingQueue.first().conflicts.isEmpty()) {
        return;
    }
    m_awaitingConflict = false;
    const Transfer transfer = m_pendingQueue.takeFirst();
    if (choice != QLatin1String("cancel") && !transfer.sources.isEmpty()) {
        startTransfer(transfer, choice);
    }
    promptNextConflict();
}

// Work units use the same rules as copyOne: each directory and symlink
// contributes one unit, nonempty regular files contribute their byte size.
qint64 transferWorkUnits(const QString& source)
{
    const QFileInfo info(source);
    if (info.isSymLink()) {
        return 1;
    }
    if (!info.isDir()) {
        return std::max<qint64>(1, info.size());
    }
    qint64 total = 1;
    QDirIterator it(source, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
        QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const QFileInfo entry = it.fileInfo();
        total += entry.isSymLink() || entry.isDir() ? 1 : std::max<qint64>(1, entry.size());
    }
    return total;
}

// A replacement can affect a different member of the same selection.
// Check the whole approved set, including nested merge entries, before
// publishing the first item. The worker still rechecks each name on use.
QString FileOps::Transfer::replacementError(const std::atomic_bool& stop) const
{
    using namespace vela::files::removal;
    using Key = QPair<quint64, quint64>;
    const auto key = [](const Object& object) -> Key {
        return { makedev(object.device >> 32, quint32(object.device)), object.inode };
    };
    QMultiHash<Key, Object> selected;
    QSet<Key> parents;
    const auto target = QFileInfo(directory).canonicalFilePath();
    const auto folder = directoryObject(destination->fd);
    for (const auto& source : sources) {
        if (stop) return {};
        const auto id = promptedSources.value(source);
        const QFileInfo info(source);
        if (!id.valid()) {
            return QCoreApplication::translate("Files", "“%1” changed. Select it again to transfer it.")
                .arg(info.fileName());
        }
        if (id.item == folder
            || (!info.isSymLink() && info.isDir() && vela::files::pathContains(info.canonicalFilePath(), target))) {
            return QCoreApplication::translate("Files", "The destination folder is inside the source folder.");
        }
        selected.insert(key(id.item), id.parent);
        parents.insert(key(id.parent));
    }
    for (auto it = conflicts.cbegin(); it != conflicts.cend(); ++it) {
        if (stop) return {};
        // Separate hard links in different directories are distinct entries.
        bool overlap = selected.contains(it->identity)
            && (it->directory || !it->shared
                || selected.contains(it->identity, directoryObject(QFileInfo(it.key()).absolutePath())));
        if (it->replacement) {
            overlap |= parents.contains(it->replacement->rootIdentity);
            for (const auto& entry : it->replacement->entries) {
                if (stop) return {};
                if (entry.directory && parents.contains(entry.identity)) {
                    overlap = true;
                    break;
                }
            }
        }
        if (overlap) return QCoreApplication::translate("Files", "Couldn't write %1").arg(it.key());
    }
    return {};
}

bool FileOps::startTransfer(Transfer transfer, const QString& policy)
{
    // Undo and Restore can enter here directly.
    if (!transfer.destination) {
        transfer.destination = std::make_shared<Destination>(transfer.directory);
    }
    if (!transfer.destination->matches()) {
        emit failed(QCoreApplication::translate("Files", "Couldn't write to %1").arg(transfer.directory));
        return false;
    }
    if (transfer.cutRevision && m_pendingCuts.contains(*transfer.cutRevision)) {
        return false;
    }
    if (m_ejectGuard && m_ejectGuard(transfer.sources, transfer.directory)) {
        emit failed(QCoreApplication::translate("Files",
            "This drive is being ejected. Wait for ejection to finish before transferring files."));
        return false;
    }
    // The lock must be held before the job becomes visible, and through the
    // worker's final sync. Eject in another Explorer process takes LOCK_EX.
    auto locks = std::make_shared<vela::files::DeviceLocks>();
    if (!locks->acquire(vela::files::transferDevices(transfer.sources, transfer.directory),
            vela::files::DeviceLocks::Mode::Shared)) {
        emit failed(QCoreApplication::translate("Files",
            "A drive is being ejected or the transfer lock is unavailable. Try again."));
        return false;
    }
    if (transfer.cutRevision) {
        // Prevent a repeated paste without losing a cut that is refused
        // while the transfer is waiting in the worker queue.
        m_pendingCuts.insert(*transfer.cutRevision);
    }
    const int count = int(transfer.sources.size());
    const QString where = QFileInfo(transfer.directory).fileName().isEmpty() ? transfer.directory
                                                                              : QFileInfo(transfer.directory).fileName();
    // The title sentence by sentence, so each language puts the parts in
    // order.
    const QString items = count == 1 ? QCoreApplication::translate("Files", "1 item")
                                     : QCoreApplication::translate("Files", "%1 items").arg(count);
    const QString title = (transfer.move ? QCoreApplication::translate("Files", "Moving %1 to %2")
                                         : QCoreApplication::translate("Files", "Copying %1 to %2"))
                              .arg(items, where);
    const QString doneTitle = QCoreApplication::translate("Files", "Done: %1 to %2").arg(items, where);
    auto job = createJob(title, doneTitle, transfer.sources, transfer.directory);
    job->deviceLocks = std::move(locks);

    QPointer<FileOps> self(this);
    auto post = [self, id = job->id](qint64 done, qint64 total, QString current, bool finished, QString error) {
        QMetaObject::invokeMethod(
            qApp,
            [=] {
                if (self) {
                    self->updateJob(id, done, total, current, finished, error);
                }
            },
            Qt::QueuedConnection);
    };
    auto& pool = transfer.recordUndo ? m_transferPool : m_restorePool;
    pool.start([self, job, transfer, policy, post] {
        const KeepAwake awake(awakeReason());
        // Count every directory and symlink as one unit, and files by bytes.
        // This exactly matches copyOne(), including empty nested directories.
        // A same-device move may fall back to copying if rename fails.
        qint64 total = 0;
        QSet<QString> estimatedRenames;
        for (const QString& source : transfer.sources) {
            if (transfer.move && sameDevice(source, transfer.directory)) {
                // Common same-filesystem moves are O(1) renames, not tree walks.
                estimatedRenames.insert(source);
                total += 1;
            } else {
                total += transferWorkUnits(source);
            }
        }
        qint64 done = 0;
        QElapsedTimer lastPost;
        lastPost.start();
        QString error;
        if (policy == QLatin1String("replace") && !transfer.conflicts.isEmpty()) {
            error = transfer.replacementError(job->cancelled);
        }
        UndoStep step;
        step.label = transfer.move ? QCoreApplication::translate("Files", "Move") : QCoreApplication::translate("Files", "Copy");
        QString firstArrived;
        vela::files::removal::Publication firstItem;
        bool mergingIntoFirst = false;
        bool consumed = false;
        const auto owner = vela::files::removal::directoryObject(transfer.destination->fd);
        const auto publication = [&](const QString& path, ino_t inode) {
            const auto result = vela::files::removal::publication(path);
            if (!inode || result.identity.parent != owner || result.identity.item.inode != inode
                || result.identity.item.device != owner.device) {
                return vela::files::removal::Publication {};
            }
            return result;
        };
        const auto arrived = [&](const QString& path, const vela::files::removal::Publication& item,
                                 bool merging = false) {
            if (firstArrived.isEmpty()) {
                firstArrived = path;
                firstItem = item;
                mergingIntoFirst = merging;
            }
        };

        QList<CopiedSource> copiedSources;
        // Different spellings can refer to one entry on a case-insensitive
        // volume. Only one source can consume that replacement.
        QSet<QPair<quint64, quint64>> claimed;
        const auto claim = [&](const QString& path) -> const Conflict* {
            const auto entry = transfer.conflicts.constFind(path);
            if (entry == transfer.conflicts.cend() || claimed.contains(entry->identity)) {
                return nullptr;
            }
            claimed.insert(entry->identity);
            return &entry.value();
        };
        // A merge can replace several distinct names for the same inode.
        // The first rename changes ctime on the remaining links. Only
        // renew their approvals if both identity and contents still match.
        using Identity = QPair<quint64, quint64>;
        QSet<Identity> repeated;
        {
            QSet<Identity> seen;
            for (const auto& entry : transfer.conflicts) {
                if (job->cancelled) {
                    break;
                }
                if (entry.shared && !entry.directory) {
                    if (seen.contains(entry.identity)) {
                        repeated.insert(entry.identity);
                    }
                    seen.insert(entry.identity);
                }
            }
        }
        // Keep the baseline across all selected folders in this transfer.
        QHash<Identity, QByteArray> mergedLinks;
        const auto claimChild = [&](const QString& path) -> std::optional<Conflict> {
            const auto entry = transfer.conflicts.constFind(path);
            if (entry == transfer.conflicts.cend()) {
                return std::nullopt;
            }
            const auto id = entry->identity;
            const auto contents = [&] {
                const auto name = QFile::encodeName(path);
                return entry->regular ? fileDigest(name, entry->size, job->cancelled) : rawLinkTarget(name);
            };
            if (claim(path)) {
                if (repeated.contains(id) && entry->matches(path)) {
                    mergedLinks.insert(id, contents());
                }
                return *entry;
            }
            const auto baseline = mergedLinks.constFind(id);
            if (baseline == mergedLinks.cend() || baseline->isEmpty()) {
                return std::nullopt;
            }
            const auto current = Conflict::read(QFile::encodeName(path));
            if (!current || !entry->sameItem(*current) || contents() != *baseline) {
                return std::nullopt;
            }
            return current;
        };
        // Open before the first write so syncfs observes writeback errors
        // throughout the transfer. Rename-only moves need no extra descriptor.
        int syncFd = -1;
        dev_t syncDevice = 0;
        const auto setSyncFd = [&](int fd) {
            syncFd = fd;
            struct stat filesystem { };
            if (fd < 0 || ::fstat(fd, &filesystem) != 0) {
                return false;
            }
            syncDevice = filesystem.st_dev;
            return true;
        };
        const auto closeSync = qScopeGuard([&] {
            if (syncFd >= 0) {
                ::close(syncFd);
            }
        });
        const auto syncDestination = [&] {
            if (::syncfs(syncFd) == 0) {
                return true;
            }
            if (error.isEmpty()) {
                error =
                    QCoreApplication::translate("Files", "Out of space or error writing %1").arg(transfer.directory);
            }
            return false;
        };
        std::optional<Staging> staging;
        std::optional<LinkedMove> linkedMove;
        vela::files::DirectoryCreator directories;
        QString visibleRoot;
        ino_t visibleInode = 0;
        const auto recordPublishedCopy = [&](const QString& path, ino_t inode) {
            if (staging) {
                if (!staging->record(QFile::encodeName(path), syncDevice, inode)) {
                    error = QCoreApplication::translate("Files", "Couldn't write %1").arg(path);
                    return false;
                }
            } else if (path == visibleRoot) {
                visibleInode = inode;
            } else if (firstArrived.isEmpty()) {
                // A merge can already be visible even on partial failure.
                arrived(visibleRoot, publication(visibleRoot, visibleInode), true);
            }
            if (!transfer.move) {
                return true;
            }
            if (!copiedSources.last().recordPublication(QFile::encodeName(path), syncDevice)) {
                if (!staging) {
                    // Refresh visible folders but never select the new owner.
                    arrived(visibleRoot, {});
                }
                error = QCoreApplication::translate("Files", "Couldn't write %1").arg(path);
                return false;
            }
            return true;
        };
        bool pendingCopies = false;

        // Copies `from` to `to` without ever leaving `to` half-written. A file
        // is written to a hidden temporary next to `to` and becomes `to` with
        // an atomic rename only once the copy is done: if a file with that
        // name existed, it stays intact until that moment. Errors, a full disk
        // and cancelling remove only our own temporary. Folders are created (or, if
        // they exist, merged) and copied file by file.
        const auto sourceMatches = [&](const QString& source, int fd = -1) {
            const auto offered = transfer.promptedSources.constFind(source);
            if (offered == transfer.promptedSources.cend()) {
                return true;
            }
            using namespace vela::files::removal;
            if (offered->valid() && offered->sameEntry(fd < 0 ? identify(source) : identify(fd, offered->parent))) {
                return true;
            }
            error = QCoreApplication::translate("Files", "“%1” changed. Select it again to transfer it.")
                        .arg(QFileInfo(source).fileName());
            return false;
        };
        using CopyOne = std::function<bool(const QString&, const QString&, const Conflict*, bool)>;
        CopyOne copyOne = [&](const QString& from, const QString& to, const Conflict* approval, bool staged) {
            if (!transfer.destination->matches()) {
                error = QCoreApplication::translate("Files", "Couldn't write to %1").arg(transfer.directory);
                return false;
            }
            if (approval && !sourceMatches(from)) {
                return false;
            }
            const QFileInfo info(from);
            // Capture the inode before the inner rename. A lookup by
            // name after publication alone could adopt a different file.
            dev_t preparedDevice = 0;
            ino_t preparedInode = 0;
            std::optional<Conflict> beforeSync;
            const auto recordDestination = [&](const QString& path, mode_t type, int fd = -1) {
                struct stat item { };
                const int result = fd >= 0 ? ::fstat(fd, &item) : ::lstat(QFile::encodeName(path).constData(), &item);
                if (result != 0 || (item.st_mode & S_IFMT) != type) {
                    return false;
                }
                preparedDevice = item.st_dev;
                preparedInode = item.st_ino;
                if (syncFd >= 0 && preparedDevice != syncDevice) {
                    return false;
                }
                if (transfer.move) {
                    copiedSources.last().publishedInode = preparedInode;
                }
                return true;
            };
            const bool replace = staged || approval;
            if (job->cancelled) {
                return false;
            }
            if (transfer.move) {
                const QByteArray path = QFile::encodeName(from);
                struct stat st { };
                if (::lstat(path.constData(), &st) != 0
                    || (transfer.returning && copiedSources.isEmpty()
                        && (st.st_ino != transfer.returning->target.identity.item.inode
                            || !transfer.returning->current()))) {
                    error = QCoreApplication::translate("Files", "Couldn't read %1").arg(from);
                    return false;
                }
                copiedSources.append(CopiedSource { path, st.st_dev, st.st_ino, st.st_mtim, { st.st_ctim, st.st_nlink },
                    st.st_size, S_ISDIR(st.st_mode), S_ISLNK(st.st_mode) });
                if (approval && (S_ISREG(st.st_mode) || S_ISLNK(st.st_mode))
                    && approval->identity == qMakePair<quint64, quint64>(st.st_dev, st.st_ino)) {
                    // A merge may already have the desired hard link. Never
                    // unlink the source if both paths name the very same entry.
                    struct stat parent { };
                    struct stat targetParent { };
                    if (st.st_nlink < 2 || !approval->matches(to)
                        || ::stat(QFile::encodeName(info.absolutePath()).constData(), &parent) != 0
                        || ::stat(QFile::encodeName(QFileInfo(to).absolutePath()).constData(), &targetParent) != 0
                        || (parent.st_dev == targetParent.st_dev && parent.st_ino == targetParent.st_ino)
                        || st.st_dev != syncDevice) {
                        error = QCoreApplication::translate("Files", "Couldn't write %1").arg(to);
                        return false;
                    }
                    copiedSources.last().publishedInode = st.st_ino;
                    copiedSources.last().publishedChange = st.st_ctim;
                    done += S_ISLNK(st.st_mode) ? 1 : std::max<qint64>(1, st.st_size);
                    return true;
                }
            }
            QByteArray intendedLink;
            const auto stillOwned = [&](const QByteArray& path, const std::optional<Conflict>& current) {
                return current && current->identity == qMakePair<quint64, quint64>(preparedDevice, preparedInode)
                    && (intendedLink.isEmpty() || rawLinkTarget(path) == intendedLink)
                    && (!beforeSync || *current == *beforeSync);
            };
            bool exchangedInPlace = false;
            bool retainedCopy = false;
            const auto publishPrepared = [&](const QString& name, QFile* writtenFile = nullptr,
                                             const QByteArray& digest = {}) {
                const auto path = QFile::encodeName(name);
                if (job->cancelled || !stillOwned(path, Conflict::read(path))) {
                    return false;
                }
                if (!approval) {
                    return transfer.destination->publish(name, to, RENAME_NOREPLACE);
                }
                // A rename with replacement would destroy a new arrival
                // between the check and the syscall. Exchange the two
                // names, verify both, and preserve a racing writer.
                Exchange checks;
                if (!approval->prepareExchange(to, checks, job->cancelled) || !stillOwned(path, Conflict::read(path))
                    || !transfer.destination->publish(name, to, RENAME_EXCHANGE)) {
                    return false;
                }
                checks.publishedPath = QFile::encodeName(to);
                checks.published = Conflict::read(checks.publishedPath);
                const auto exchanged = Conflict::read(path);
                const bool published = checks.published
                    && checks.published->identity == qMakePair<quint64, quint64>(preparedDevice, preparedInode);
                const auto verifiedBytes = [&](const std::atomic_bool& stop) {
                    return !writtenFile
                        || (beforeSync && beforeSync->sameItem(*checks.published)
                            && fileDigest(*writtenFile, beforeSync->size, stop) == digest);
                };
                const bool valid = published && exchanged && approval->sameItem(*exchanged)
                    && verifiedBytes(job->cancelled) && checks.verifyOldFile(path, *exchanged, job->cancelled)
                    && (!linkedMove || linkedMove->refresh(copiedSources.last(), false))
                    && transfer.destination->matches();
                if (valid && approval->removeExchanged(name, *exchanged, checks, job->cancelled)) {
                    return true;
                }
                // Restore both names on cancellation or a competing write.
                // A merge may have already published an edited sibling.
                // Preserve both in that case, as for any unverified cleanup.
                const bool editedSibling = !valid && exchanged && exchanged->shared
                    && approval->identity == exchanged->identity && repeated.contains(exchanged->identity);
                if (!editedSibling && (!valid || job->cancelled) && published && exchanged
                    && checks.replacementUnchanged() && Conflict::read(path) == exchanged
                    && transfer.destination->publish(name, to, RENAME_EXCHANGE)) {
                    // The exchange changes ctime. A concurrent writer
                    // could have saved into the published copy before
                    // our first observation. Verify its bytes before
                    // discarding it, even when size and mtime agree.
                    const auto returned = Conflict::read(path);
                    const std::atomic_bool skipLargeRead { job->cancelled && checks.published->size > 4 * 1024 * 1024 };
                    retainedCopy = !returned || !checks.published->sameItem(*returned) || !verifiedBytes(skipLargeRead)
                        || Conflict::read(path) != returned;
                    beforeSync = returned;
                } else {
                    exchangedInPlace = true;
                }
                return false;
            };
            const auto discardPrepared = [&](const QString& name) {
                const auto path = QFile::encodeName(name);
                const auto current = Conflict::read(path);
                if (retainedCopy
                    || (!exchangedInPlace && current && linkedMove
                        && !linkedMove->sourceSurvives(copiedSources.last()))) {
                    error = QCoreApplication::translate("Files", "Kept an unverified copy at %1.").arg(name);
                    return;
                }
                if (exchangedInPlace) {
                    // The temporary may now be the user's only copy of the old file.
                    error = current && current->identity == approval->identity
                        ? QCoreApplication::translate("Files", "Replaced %1, but couldn't remove the old item at %2")
                              .arg(to, name)
                        : QCoreApplication::translate("Files", "Replaced %1, but couldn't locate the old item").arg(to);
                    return;
                }
                if (!current && errno == ENOENT) {
                    return;
                }
                if (!stillOwned(path, current) || (::unlink(path.constData()) != 0 && errno != ENOENT)) {
                    if (!error.isEmpty()) {
                        error += u'\n';
                    }
                    error += QCoreApplication::translate("Files", "Couldn't remove the temporary item %1").arg(name);
                }
            };
            if (transfer.move && approval && !staging && to == visibleRoot && !copiedSources.last().directory
                && copiedSources.last().device == syncDevice) {
                auto& source = copiedSources.last();
                const QString temporary = temporaryName(to);
                const auto name = QFile::encodeName(QFileInfo(temporary).fileName());
                linkedMove.emplace(source);
                if (!linkedMove->valid(source)) {
                    error = QCoreApplication::translate("Files", "Couldn't read %1").arg(from);
                    return false;
                }
                if (linkedMove->create(transfer.destination->fd, name)) {
                    preparedDevice = source.device;
                    preparedInode = source.publishedInode = source.inode;
                    beforeSync = Conflict::read(QFile::encodeName(temporary));
                    if (!beforeSync || !linkedMove->refresh(source, true) || !syncDestination()
                        || !publishPrepared(temporary)) {
                        if (error.isEmpty() && !job->cancelled) {
                            error = QCoreApplication::translate("Files", "Couldn't write %1").arg(to);
                        }
                        discardPrepared(temporary);
                        return false;
                    }
                    done += source.symlink ? 1 : std::max<qint64>(1, source.size);
                    return recordPublishedCopy(to, preparedInode);
                }
                // Only a known lack of hard link support permits the verified
                // copy path. A changed or missing source is not such a case.
                if (errno != EOPNOTSUPP && errno != EPERM && errno != EMLINK && errno != EXDEV) {
                    error = QCoreApplication::translate("Files", "Couldn't write %1").arg(to);
                    return false;
                }
                linkedMove.reset();
            }
            if (info.isSymLink()) {
                const QString temporary = temporaryName(to);
                // A different link may already occupy the name at the
                // first lookup. Preserve and compare the raw target bytes.
                intendedLink = rawLinkTarget(QFile::encodeName(from));
                const bool created = !intendedLink.isEmpty()
                    && ::symlink(intendedLink.constData(), QFile::encodeName(temporary).constData()) == 0;
                if (!created || !recordDestination(temporary, S_IFLNK) || !publishPrepared(temporary)) {
                    if (!job->cancelled) {
                        error = QCoreApplication::translate("Files", "Couldn't create the link %1").arg(to);
                    }
                    if (created) {
                        discardPrepared(temporary);
                    }
                    return false;
                }
                if (!recordPublishedCopy(to, preparedInode)) {
                    return false;
                }
                done += 1;
                return true;
            }
            if (info.isDir()) {
                const QFileInfo target(to);
                // A symlink or bind mount can alias the source's parent.
                // Merging a directory into itself would replace its own children.
                if (approval) {
                    const auto source = Conflict::read(QFile::encodeName(from));
                    if (!source || source->identity == approval->identity) {
                        error = QCoreApplication::translate("Files", "Couldn't create the folder %1").arg(to);
                        return false;
                    }
                }
                // A nested mount would put writes outside the filesystem
                // covered by syncDestination(). Never remove sources on that basis.
                const auto created = replace ? std::nullopt : directories.create(to, syncDevice, 0777);
                if (replace ? (target.isSymLink() || !target.isDir() || (approval && !approval->matches(to, true)))
                            : !created) {
                    error = QCoreApplication::translate("Files", "Couldn't create the folder %1").arg(to);
                    return false;
                }
                // Bind all subsequent child writes to the approved directory,
                // even if its name changed hands after matches().
                if (!recordDestination(to, S_IFDIR) || (created && *created != preparedInode)
                    || (approval && approval->identity != qMakePair<quint64, quint64>(preparedDevice, preparedInode))
                    || (staging && staged
                        && (staging->entries.isEmpty()
                            || staging->entries.constFirst().second.identity.second != preparedInode))
                    || (staging && !staged && !staging->record(QFile::encodeName(to), syncDevice, preparedInode))) {
                    error = QCoreApplication::translate("Files", "Couldn't create the folder %1").arg(to);
                    return false;
                }
                if (!staging) {
                    if (to == visibleRoot) {
                        visibleInode = preparedInode;
                    } else if (!replace && firstArrived.isEmpty()) {
                        arrived(visibleRoot, publication(visibleRoot, visibleInode), true);
                    }
                }
                const auto children = sourceChildren(from, job->cancelled);
                if (!children) {
                    if (!job->cancelled) {
                        error = QCoreApplication::translate("Files", "Couldn't read %1").arg(from);
                    }
                    return false;
                }
                const auto sameFolder = [&] {
                    const auto current = Conflict::read(QFile::encodeName(to));
                    if (!current || !current->directory
                        || current->identity != qMakePair<quint64, quint64>(syncDevice, preparedInode)) {
                        error = QCoreApplication::translate("Files", "Couldn't write %1").arg(to);
                        return false;
                    }
                    return true;
                };
                for (const QString& name : *children) {
                    const QString dest = QDir(to).filePath(name);
                    if (!sameFolder() || job->cancelled) {
                        return false;
                    }
                    const auto child = approval ? claimChild(dest) : std::nullopt;
                    // A hard-link comparison may have kept us busy while
                    // another writer changed the parent directory.
                    if ((approval && !repeated.isEmpty() && !sameFolder())
                        || !copyOne(QDir(from).filePath(name), dest, child ? &*child : nullptr, false)) {
                        return false;
                    }
                }
                if (!sameFolder() || job->cancelled) {
                    return false;
                }
                QFile::setPermissions(to, info.permissions());
                done += 1;
                return true;
            }
            if (!info.isFile()) {
                // Never open FIFOs, sockets or device nodes: opening a FIFO with no writer blocks indefinitely.
                error = QCoreApplication::translate("Files", "Couldn't copy special file %1").arg(info.fileName());
                return false;
            }
            QFile in(from);
            if (!in.open(QIODevice::ReadOnly)) {
                error = QCoreApplication::translate("Files", "Couldn't read %1").arg(info.fileName());
                return false;
            }
            if (!sourceMatches(from, in.handle())) {
                return false;
            }
            const QString temporary = temporaryName(to);
            // Capture the bytes we wrote when an exchange might be
            // reversed. Keep the descriptor even if the final mode
            // prevents reopening it.
            std::optional<QCryptographicHash> written;
            if (approval || (staging && staging->verifyWrites)) {
                written.emplace(QCryptographicHash::Sha256);
            }
            QFile localFile;
            QFile& out = staged && written ? staging->rootFile : localFile;
            out.setFileName(temporary);
            const auto access = written ? QIODevice::ReadWrite : QIODevice::WriteOnly;
            if (!out.open(access | QIODevice::NewOnly, QFile::ReadOwner | QFile::WriteOwner)) {
                error = QCoreApplication::translate("Files", "Couldn't write to %1").arg(QFileInfo(to).absolutePath());
                return false;
            }
            const auto fail = [&](const QString& message) {
                error = message;
                discardPrepared(temporary);
                return false;
            };
            // A regular copy only needs search and write access to its
            // parent. Keep a descriptor on the staging file through sync.
            if (!recordDestination(temporary, S_IFREG, out.handle())
                || (syncFd < 0 && !setSyncFd(::fcntl(out.handle(), F_DUPFD_CLOEXEC, 0)))) {
                return fail(QCoreApplication::translate("Files", "Couldn't write %1").arg(to));
            }
            while (!in.atEnd()) {
                if (job->cancelled) {
                    return fail({});
                }
                const QByteArray buffer = in.read(4 << 20);
                if (buffer.isEmpty() && in.error() != QFile::NoError) {
                    return fail(QCoreApplication::translate("Files", "Error reading %1").arg(info.fileName()));
                }
                if (out.write(buffer) != buffer.size()) {
                    return fail(QCoreApplication::translate("Files", "Out of space or error writing %1").arg(info.fileName()));
                }
                if (written) {
                    written->addData(buffer);
                }
                done += buffer.size();
                if (lastPost.elapsed() > 100) {
                    post(done, total, info.fileName(), false, QString());
                    lastPost.restart();
                }
            }
            if (!out.flush()) {
                return fail(QCoreApplication::translate("Files", "Out of space or error writing %1").arg(info.fileName()));
            }
            // Attributes after the last write (which would change the date)
            // and before the rename: whoever sees `to` sees it complete.
            out.setPermissions(info.permissions());
            out.setFileTime(info.lastModified(), QFileDevice::FileModificationTime);
            // Replacing an existing file: the new data on disk before the old
            // one disappears (syncfs writes the rest at the end).
            if (replace) {
                beforeSync = Conflict::read(QFile::encodeName(temporary));
                if (!beforeSync || ::fdatasync(out.handle()) != 0) {
                    return fail(
                        QCoreApplication::translate("Files", "Out of space or error writing %1").arg(info.fileName()));
                }
            }
            if (!publishPrepared(temporary, written ? &out : nullptr, written ? written->result() : QByteArray {})) {
                return fail(
                    job->cancelled ? QString() : QCoreApplication::translate("Files", "Couldn't write %1").arg(to));
            }
            if (!recordPublishedCopy(to, preparedInode)) {
                return false;
            }
            if (written && staging && !staging->verifyLastWrite(out, written->result(), job->cancelled)) {
                error = job->cancelled ? QCoreApplication::translate("Files", "Canceled")
                                       : QCoreApplication::translate("Files", "Couldn't write %1").arg(to);
                return false;
            }
            if (info.size() == 0) {
                done += 1;
            }
            return true;
        };

        for (const QString& source : transfer.sources) {
            if (job->cancelled || !error.isEmpty()) {
                break;
            }
            if (!transfer.destination->matches()) {
                error = QCoreApplication::translate("Files", "Couldn't write to %1").arg(transfer.directory);
                break;
            }
            if (!sourceMatches(source)) {
                break;
            }
            if (transfer.returning && !transfer.returning->current()) {
                error =
                    QCoreApplication::translate("Files", "Couldn't restore \"%1\".").arg(QFileInfo(source).fileName());
                break;
            }
            // A partial merge may consume a cut without adding an Undo.
            // A writer may also have saved a new file under the old name.
            const auto initial =
                transfer.cutRevision ? vela::files::removal::identify(source) : vela::files::removal::Identity {};
            const auto retire = qScopeGuard([&] {
                if (transfer.cutRevision && !consumed
                    && (!initial.valid() || !initial.sameEntry(vela::files::removal::identify(source)))) {
                    consumed = true;
                }
            });
            const QFileInfo info(source);
            const QDir target(transfer.directory);
            const bool sameDir = info.absolutePath() == target.absolutePath();
            if (sameDir && transfer.move) {
                continue;
            }
            const bool sourceIsDir = info.isDir() && !info.isSymLink();
            if (sourceIsDir) {
                const QString canonicalSource = info.canonicalFilePath();
                const QString canonicalDest = QFileInfo(transfer.directory).canonicalFilePath();
                if (transfer.directory == source || transfer.directory.startsWith(source + u'/')
                    || (owner.inode && owner == vela::files::removal::directoryObject(source))
                    || (!canonicalSource.isEmpty() && !canonicalDest.isEmpty()
                        && vela::files::pathContains(canonicalSource, canonicalDest))) {
                    error = QCoreApplication::translate("Files", "The destination folder is inside the source folder.");
                    break;
                }
            }
            QString name =
                transfer.targetName.isEmpty() || transfer.sources.size() != 1 ? info.fileName() : transfer.targetName;
            const Conflict* approval = nullptr;
            if (sameDir) {
                name = uniqueNameIn(transfer.directory, copyName(info));
            } else if (entryExists(target.filePath(name))) {
                if (policy == QLatin1String("skip")) {
                    continue;
                }
                if (policy == QLatin1String("replace")) {
                    approval = claim(target.filePath(name));
                }
                if (!approval) {
                    name = uniqueNameIn(transfer.directory, name);
                }
            }
            const bool replacing = approval != nullptr;
            const QString destination = target.filePath(name);
            const QFileInfo existing(destination);
            const bool existingIsDir = existing.isDir() && !existing.isSymLink();
            const bool existingPresent = entryExists(destination);
            const bool merging = replacing && sourceIsDir && existingIsDir;
            post(done, total, info.fileName(), false, QString());
            if (approval && !approval->matches(destination, merging)) {
                error = QCoreApplication::translate("Files", "Couldn't write %1").arg(destination);
                break;
            }

            // Preserve a direct rename to a free name on the same disk.
            // A replacement uses a temporary in the destination so that
            // the displaced item never appears at the source's path.
            const bool sameKind = !existingPresent || (!existingIsDir && !sourceIsDir);
            if (transfer.move && !merging && sameKind && sameDevice(source, transfer.directory)) {
                // rename succeeds without moving either name when they
                // already refer to the same inode. Do not record an Undo.
                if (approval) {
                    const auto original = Conflict::read(QFile::encodeName(source));
                    if (!original || original->identity == approval->identity || !approval->matches(destination)) {
                        error = QCoreApplication::translate("Files", "Couldn't write %1").arg(destination);
                        break;
                    }
                }
                if (job->cancelled) {
                    break;
                }
                const int pin =
                    approval ? -1 : ::open(QFile::encodeName(source).constData(), O_PATH | O_CLOEXEC | O_NOFOLLOW);
                const auto release = qScopeGuard([&] {
                    if (pin >= 0) ::close(pin);
                });
                if (!approval && pin < 0) {
                    error = QCoreApplication::translate("Files", "Couldn't read %1").arg(source);
                    break;
                }
                if (!approval && transfer.destination->publish(source, destination, RENAME_NOREPLACE)) {
                    consumed = true;
                    const auto pinned = vela::files::removal::identify(pin, owner);
                    const auto item = publication(destination, pinned.item.inode);
                    if (!pinned.valid() || pinned != item.identity) {
                        // The name changed hands on either side of the
                        // rename. Neither name is ours to modify again.
                        error = QCoreApplication::translate(
                            "Files", "Couldn't verify the move from %1 to %2. Check both locations.")
                                    .arg(source, destination);
                        break;
                    }
                    done += 1;
                    step.moves.append({ destination, source });
                    step.entries.insert(destination, item.undo);
                    arrived(destination, item);
                    continue;
                }
                if (!approval && (errno == EEXIST || errno == ESTALE)) {
                    error = QCoreApplication::translate("Files", "Couldn't write %1").arg(destination);
                    break;
                }
            }

            // A failed/unavailable rename must use full copy accounting.
            if (estimatedRenames.contains(source)) {
                total += transferWorkUnits(source) - 1;
                post(done, total, info.fileName(), false, QString());
            }
            if (syncFd < 0 && (transfer.move || sourceIsDir || info.isSymLink() || !sameKind)) {
                const auto directory = QFile::encodeName(transfer.directory);
                int fd = ::open(directory.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
                if (fd < 0 && errno == EACCES) {
                    // A drop folder can allow writes and traversal but deny listing.
                    // Anchor syncfs to its filesystem without creating a visible name.
                    fd = ::open(directory.constData(), O_TMPFILE | O_WRONLY | O_EXCL | O_CLOEXEC, 0600);
                }
                if (!setSyncFd(fd)) {
                    error = QCoreApplication::translate("Files", "Couldn't write to %1").arg(transfer.directory);
                    break;
                }
            }
            copiedSources.clear();
            linkedMove.reset();
            staging.reset();
            visibleRoot = destination;
            visibleInode = 0;
            bool copied = false;
            bool synced = false;
            if (merging || (!sourceIsDir && (!replacing || sameKind))) {
                // Merging folders, or a file (also replacing another file):
                // atomic file by file.
                copied = copyOne(source, destination, approval, false);
            } else {
                // A new folder, or one type replacing another: prepare the
                // entire copy next to the destination before publishing it.
                const QString temporary = temporaryName(destination);
                const auto stagingPath = QFile::encodeName(temporary);
                const auto rootInode = sourceIsDir ? directories.create(temporary, syncDevice, 0700) : std::nullopt;
                if (sourceIsDir && !rootInode) {
                    error = QCoreApplication::translate("Files", "Couldn't write to %1").arg(transfer.directory);
                } else {
                    staging.emplace();
                    staging->verifyWrites = replacing && !transfer.move;
                    if (rootInode) {
                        staging->record(stagingPath, syncDevice, *rootInode);
                    }
                    copied = (!sourceIsDir || !staging->entries.isEmpty()) && copyOne(source, temporary, nullptr, true);
                    if (copied && sourceIsDir) {
                        const auto inode = staging->entries.constFirst().second.identity.second;
                        copied = staging->record(stagingPath, syncDevice, inode);
                    }
                    const auto ownsStaging = [&] {
                        return !staging->entries.isEmpty() && staging->entries.constFirst().second.matches(temporary)
                            && (!transfer.move || copiedSources.first().publishedAt(stagingPath, syncDevice));
                    };
                    if (copied && replacing) {
                        // Write the staged tree before exchanging the names.
                        copied = syncDestination();
                    }
                    copied = copied && !job->cancelled;
                    if (copied) {
                        if (approval) {
                            Exchange checks;
                            copied = ownsStaging() && approval->prepareExchange(destination, checks, job->cancelled)
                                && ownsStaging()
                                && transfer.destination->publish(temporary, destination, RENAME_EXCHANGE);
                            if (copied) {
                                const auto exchanged = Conflict::read(stagingPath);
                                const auto targetPath = QFile::encodeName(destination);
                                checks.publishedPath = targetPath;
                                checks.published = Conflict::read(targetPath);
                                const bool published = checks.published && checks.published->directory == sourceIsDir
                                    && checks.published->identity == staging->entries.constFirst().second.identity
                                    && (!transfer.move
                                        || copiedSources.first().recordPublication(targetPath, syncDevice));
                                arrived(destination,
                                    publication(destination, staging->entries.constFirst().second.identity.second));
                                // `temporary` now holds the old destination.
                                // Persist the exchange before removing it. A
                                // process killed here leaves both items intact.
                                synced = syncDestination();
                                // The digest can take time. Validate the published tree
                                // afterwards, then check the old metadata at removal.
                                const bool verified = synced && published && exchanged
                                    && checks.verifyOldFile(stagingPath, *exchanged, job->cancelled)
                                    && (transfer.move
                                            ? verifyCopies(copiedSources, targetPath, syncDevice, job->cancelled, true)
                                            : staging->publishedAt(targetPath, job->cancelled));
                                if (!verified
                                    || !approval->removeExchanged(temporary, *exchanged, checks, job->cancelled)) {
                                    if (!error.isEmpty()) {
                                        error += u'\n';
                                    }
                                    // The old item can move again while sync or
                                    // cleanup is in progress. Never point the
                                    // user at an unrelated recovery path.
                                    const auto retained = Conflict::read(stagingPath);
                                    if (retained && retained->identity == approval->identity) {
                                        error += QCoreApplication::translate(
                                            "Files", "Replaced %1, but couldn't remove the old item at %2")
                                                     .arg(destination, temporary);
                                    } else {
                                        error += QCoreApplication::translate(
                                            "Files", "Replaced %1, but couldn't locate the old item")
                                                     .arg(destination);
                                    }
                                }
                            }
                        } else {
                            copied = ownsStaging()
                                && transfer.destination->publish(temporary, destination, RENAME_NOREPLACE);
                        }
                    }
                    if (!copied && !staging->remove(stagingPath)) {
                        if (!error.isEmpty()) {
                            error += u'\n';
                        }
                        error += QCoreApplication::translate("Files", "Couldn't remove the temporary item %1").arg(temporary);
                    }
                }
                if (!copied && error.isEmpty() && !job->cancelled) {
                    error = QCoreApplication::translate("Files", "Couldn't write %1").arg(destination);
                }
            }
            if (!directories.unverifiedPath().isEmpty() && !error.contains(directories.unverifiedPath())) {
                if (!error.isEmpty()) {
                    error += u'\n';
                }
                error += QCoreApplication::translate("Files", "Couldn't write %1").arg(directories.unverifiedPath());
            }
            if (!copied || !error.isEmpty()) {
                break;
            }
            if (staging && !staging->entries.isEmpty()) {
                visibleInode = staging->entries.constFirst().second.identity.second;
            }
            auto item = publication(destination, visibleInode);
            // An approved same-device mount can receive merge children.
            // It is never a new arrival eligible for Rename or Undo.
            if (!item.identity.valid() && !(merging && approval->matches(destination, true))) {
                error = QCoreApplication::translate("Files", "Couldn't write %1").arg(destination);
                break;
            }
            if (!linkedMove) {
                arrived(destination, item);
            }
            if (transfer.move) {
                // Moves that needed a copy: delete the source only when the
                // copy is on disk and cleanup has succeeded.
                if ((!synced && !syncDestination()) || job->cancelled) {
                    break;
                }
                QString recovery;
                const auto sharedLink = [&](int fd, quint64 before, quint64 after) {
                    if (transfer.returning) {
                        transfer.returning->batch->unlinked(fd, before, after);
                    }
                };
                if (!transfer.destination->matches() || (transfer.returning && !transfer.returning->current())
                    || !(linkedMove ? linkedMove->finish(copiedSources.first(), destination, job->cancelled, recovery)
                                    : removeCopiedSources(copiedSources, destination, syncDevice, job->cancelled,
                                          synced, sharedLink, *transfer.destination, recovery))) {
                    error = QCoreApplication::translate("Files", "Copied %1, but couldn't remove the source %2")
                                .arg(destination, source);
                    if (!recovery.isEmpty()) {
                        error += u'\n'
                            + QCoreApplication::translate("Files", "Check the recovery folder at %1.").arg(recovery);
                    }
                } else {
                    consumed = true;
                    if (linkedMove) {
                        // Claiming and unlinking the source changed ctime.
                        const auto after = publication(destination, visibleInode);
                        if (after.identity.item != item.identity.item) {
                            error = QCoreApplication::translate("Files", "Couldn't write %1").arg(destination);
                            break;
                        }
                        item = after;
                        arrived(destination, item);
                    }
                    if (!merging) {
                        // Undoing a whole merge would take pre-existing files with it.
                        step.moves.append({ destination, source });
                        step.entries.insert(destination, item.undo);
                    }
                }
            } else {
                pendingCopies = !synced;
                if (!merging) {
                    step.created.append(destination);
                    step.entries.insert(destination, item.undo);
                }
            }
        }
        // Finish new copies with a filesystem sync. Type replacements have
        // already been synced before cleaning up the old destination.
        if (pendingCopies) {
            syncDestination();
        }
        if (!transfer.destination->matches()) {
            // The original folder can be moved even after publication.
            // Never select or offer an Undo against the replacement.
            step = {};
            firstArrived.clear();
            if (error.isEmpty()) {
                error = QCoreApplication::translate("Files", "Couldn't write to %1").arg(transfer.directory);
            }
        }
        QString arrivalKey;
        if (!firstArrived.isEmpty() && firstItem.identity.valid()) {
            // Adding children to a merge or moving another hard link
            // changes ctime. Capture the final key of the same entry in
            // the worker. A new owner at this path cannot claim the edit.
            const auto finalItem = publication(firstArrived, firstItem.identity.item.inode);
            if (firstItem.identity.sameEntry(finalItem.identity)
                && (mergingIntoFirst || finalItem.undo == firstItem.undo)) {
                arrivalKey = vela::files::removal::entryKey(finalItem.identity);
            }
        }
        const bool restored = transfer.returning && !step.moves.isEmpty();
        const bool cancelled = job->cancelled && !restored;
        if (restored && transfer.returning->target.record
            && !vela::files::removal::removeRecord(transfer.returning->target)) {
            error = QCoreApplication::translate("Files", "Restored %1, but couldn't remove its Recycle Bin record.")
                        .arg(firstArrived);
        }
        // No filesystem work remains: release shared locks before the UI
        // publishes completion. Retained result cards must not block eject.
        job->deviceLocks.reset();
        const QString result = error.isEmpty() && cancelled ? QCoreApplication::translate("Files", "Canceled") : error;
        QMetaObject::invokeMethod(
            qApp,
            [self, step, firstArrived, arrivalKey, destination = transfer.destination, consumed,
                cut = transfer.cutRevision, request = transfer.request, fromDesktop = transfer.fromDesktop,
                recordUndo = transfer.recordUndo, id = job->id, ok = error.isEmpty() && !cancelled] {
                if (!self) {
                    return;
                }
                if (cut) {
                    self->m_pendingCuts.remove(*cut);
                    if (cut == self->m_clipboardRevision && consumed) {
                        QGuiApplication::clipboard()->clear();
                    }
                }
                if (!destination->matches()) {
                    return;
                }
                if (recordUndo && (!step.moves.isEmpty() || !step.created.isEmpty())) {
                    self->pushUndo(step, fromDesktop);
                }
                if (!firstArrived.isEmpty()) {
                    emit self->created(firstArrived, false, request, arrivalKey);
                }
                // Finished fine: the panel disappears by itself after a
                // moment.
                if (ok) {
                    QTimer::singleShot(1500, self, [self, id] {
                        if (self) {
                            self->dismissJob(id);
                        }
                    });
                }
            },
            Qt::QueuedConnection);
        // Queue completion after the Undo decision and arrival notification.
        // Preserve progress on cancellation/failure, never claim 100%.
        post(error.isEmpty() && !cancelled ? total : done, total, QString(), true, result);
    });
    return true;
}

// ------------------------------------------------------------ opening --

void FileOps::open(const QStringList& paths)
{
    static const QMimeDatabase mimes;
    for (const QString& path : paths) {
        const QFileInfo info(path);
        if (path.endsWith(QLatin1String(".desktop")) && m_apps->launchDesktopFile(path)) {
            continue;
        }
        if (vela::files::isProgram(info)) {
            if (!info.isExecutable()) {
                emit failed(QCoreApplication::translate("Files", "“%1” is a program, but it can't be run. In Properties, turn on “Allow executing as a program”.")
                                .arg(info.fileName()));
            } else if (!runDetached(info.absoluteFilePath(), {}, info.absolutePath())) {
                emit failed(QCoreApplication::translate("Files", "Couldn't start “%1”.").arg(info.fileName()));
            }
            continue;
        }
        const QString app = defaultAppFor(mimes.mimeTypeForFile(info).name());
        if (app.isEmpty() || !m_apps->launchWithFile(app, QUrl::fromLocalFile(path).toString())) {
            chooseApp(path);
        }
    }
}

void FileOps::openWith(const QString& appId, const QString& path)
{
    m_apps->launchWithFile(appId, QUrl::fromLocalFile(path).toString());
}

QVariantList FileOps::appsFor(const QString& path) const
{
    return m_apps->appsForFile(path);
}

// ----------------------------------------------------------- clipboard --

namespace {

void putFiles(const QStringList& paths, bool cut)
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

bool clipboardIsCut(const QMimeData* mime)
{
    return mime->data(QStringLiteral("application/x-kde-cutselection")) == "1"
        || mime->data(QStringLiteral("x-special/gnome-copied-files")).startsWith("cut");
}

} // namespace

void FileOps::copy(const QStringList& paths)
{
    putFiles(paths, false);
}

void FileOps::cut(const QStringList& paths)
{
    putFiles(paths, true);
}

bool FileOps::canPaste() const
{
    const QMimeData* mime = QGuiApplication::clipboard()->mimeData();
    if (!mime || !mime->hasUrls()) {
        return false;
    }
    const QList<QUrl> urls = mime->urls();
    return std::any_of(urls.cbegin(), urls.cend(), [](const QUrl& url) { return url.isLocalFile(); });
}

QSet<QString> FileOps::cutPaths() const
{
    QSet<QString> out;
    const QMimeData* mime = QGuiApplication::clipboard()->mimeData();
    if (mime && mime->hasUrls() && clipboardIsCut(mime)) {
        const auto urls = mime->urls();
        for (const QUrl& url : urls) {
            if (url.isLocalFile()) {
                out.insert(url.toLocalFile());
            }
        }
    }
    return out;
}

void FileOps::paste(const QString& directory, const QString& request, const QString& directoryId)
{
    const auto destination = std::make_shared<Destination>(directory);
    if (!destination->accepts(directoryId)) {
        emit failed(QCoreApplication::translate("Files", "Couldn't write to %1").arg(directory));
        return;
    }
    const QMimeData* mime = QGuiApplication::clipboard()->mimeData();
    if (!mime || !mime->hasUrls()) {
        return;
    }
    Transfer transfer;
    transfer.directory = directory;
    transfer.request = request;
    transfer.destination = destination;
    transfer.move = clipboardIsCut(mime);
    if (transfer.move && m_pendingCuts.contains(m_clipboardRevision)) {
        return;
    }
    const auto urls = mime->urls();
    for (const QUrl& url : urls) {
        if (url.isLocalFile() && entryExists(url.toLocalFile())) {
            transfer.sources.append(QFileInfo(url.toLocalFile()).absoluteFilePath());
        }
    }
    if (transfer.sources.isEmpty()) {
        return;
    }
    if (transfer.move) {
        transfer.cutRevision = m_clipboardRevision;
    }
    requestTransfer(transfer);
}

void FileOps::copyAsPath(const QStringList& paths)
{
    QGuiApplication::clipboard()->setText(vela::shellArguments(paths));
}

int dropActionForModifiers(Qt::KeyboardModifiers modifiers)
{
    if (modifiers & Qt::ControlModifier) {
        return 1;
    }
    if (modifiers & Qt::ShiftModifier) {
        return 2;
    }
    return 0;
}

int FileOps::dropActionFromModifiers() const
{
    return dropActionForModifiers(QGuiApplication::queryKeyboardModifiers());
}

bool FileOps::drop(
    const QStringList& urls, const QString& directory, int action, const QString& request, const QString& directoryId)
{
    return dropInternal(urls, directory, action, false, request, directoryId);
}

void FileOps::dropFromDesktop(const QStringList& urls, const QString& directory, int action, const QString& directoryId)
{
    dropInternal(urls, directory, action, true, {}, directoryId);
}

bool FileOps::dropInternal(const QStringList& urls, const QString& directory, int action, bool fromDesktop,
    const QString& request, const QString& directoryId)
{
    const auto destination = std::make_shared<Destination>(directory);
    if (!destination->accepts(directoryId)) {
        emit failed(QCoreApplication::translate("Files", "Couldn't write to %1").arg(directory));
        return false;
    }
    QStringList paths;
    for (const QString& text : urls) {
        const QUrl url(text);
        if (url.isLocalFile() && entryExists(url.toLocalFile())) {
            paths.append(QFileInfo(url.toLocalFile()).absoluteFilePath());
        } else if (action == 1) {
            return false;
        }
    }
    if (paths.isEmpty()) {
        return false;
    }
    if (directory == QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QStringLiteral("/Trash/files")) {
        if (action == 1) return false;
        trash(paths);
        return true;
    }
    Transfer transfer;
    transfer.directory = directory;
    transfer.destination = destination;
    transfer.fromDesktop = fromDesktop;
    transfer.request = request;
    transfer.move = action == 2 || (action == 0 && sameDevice(paths.first(), directory));
    for (const QString& path : std::as_const(paths)) {
        // Dropped in the folder they're already in: nothing to do.
        if (QFileInfo(path).absolutePath() != QDir(directory).absolutePath() || !transfer.move) {
            transfer.sources.append(path);
        }
    }
    return !transfer.sources.isEmpty() && requestTransfer(transfer);
}

// ----------------------------------------------------------------- new --

QString FileOps::createFolder(const QString& directory, const QString& request, const QString& directoryId)
{
    const Destination target(directory);
    const QString name = uniqueNameIn(directory, QCoreApplication::translate("Files", "New folder"));
    const auto item =
        target.accepts(directoryId) ? vela::files::newFolder(target.fd, name) : vela::files::removal::Publication {};
    if (!item.identity.valid() || !target.matches()) {
        emit failed(QCoreApplication::translate("Files", "Couldn't create a folder here."));
        return {};
    }
    const QString path = QDir(directory).filePath(name);
    UndoStep step;
    step.label = QCoreApplication::translate("Files", "New");
    step.created.append(path);
    step.entries.insert(path, item.undo);
    step.newFolder = item.identity;
    pushUndo(step);
    emit created(path, true, request, vela::files::removal::entryKey(item.identity));
    return path;
}

QString FileOps::createFile(const QString& directory, const QString& templatePath, const QString& request,
    const QString& directoryId, const QString& templateKey)
{
    const Destination target(directory);
    const QString name = uniqueNameIn(directory,
        templatePath.isEmpty() ? QCoreApplication::translate("Files", "New Text Document.txt") : QFileInfo(templatePath).fileName());
    const QString path = QDir(directory).filePath(name);
    if (!target.accepts(directoryId)) {
        emit failed(QCoreApplication::translate("Files", "Couldn't create a file here."));
        return {};
    }
    if (templatePath.isEmpty()) {
        return documentCreated(path, request, vela::files::newDocument(target.fd, name));
    }
    ++m_pendingCommands;
    vela::files::copyTemplate(
        &m_metadataPool, this, target.fd, name, templatePath, templateKey, [this, path, request](const auto& item) {
            --m_pendingCommands;
            documentCreated(path, request, item);
            emit jobsChanged();
        });
    emit jobsChanged();
    return {};
}

QString FileOps::documentCreated(
    const QString& path, const QString& request, const vela::files::removal::Publication& item)
{
    if (!item.identity.valid()
        || item.identity.parent != vela::files::removal::directoryObject(QFileInfo(path).absolutePath())) {
        emit failed(QCoreApplication::translate("Files", "Couldn't create a file here."));
        return {};
    }
    UndoStep step;
    step.label = QCoreApplication::translate("Files", "New");
    step.created.append(path);
    step.entries.insert(path, item.undo);
    pushUndo(step);
    emit created(path, true, request, vela::files::removal::entryKey(item.identity));
    return path;
}

QVariantList FileOps::templates() const
{
    QVariantList out;
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::TemplatesLocation);
    if (dir.isEmpty() || QDir(dir) == QDir::home()) {
        return out;
    }
    static const QMimeDatabase mimes;
    for (const QFileInfo& info : QDir(dir).entryInfoList(QDir::Files, QDir::Name)) {
        const auto key = vela::files::removal::entryKey(info.absoluteFilePath());
        if (key.isEmpty()) {
            continue;
        }
        out.append(QVariantMap { { QStringLiteral("name"), info.completeBaseName() }, { QStringLiteral("key"), key },
            { QStringLiteral("icon"), mimes.mimeTypeForFile(info).iconName() },
            { QStringLiteral("path"), info.absoluteFilePath() } });
    }
    return out;
}

QVariantMap FileOps::rename(const QString& path, const QString& newName, const QString& key)
{
    using vela::files::Rename;
    const auto error = [](const QString& message, bool retry) {
        // Keep the existing translations which used a leading ! to
        // distinguish errors from names. Never parse a file name.
        return QVariantMap { { QStringLiteral("error"), message.startsWith(u'!') ? message.mid(1) : message },
            { QStringLiteral("retry"), retry } };
    };
    const QString clean = newName.trimmed();
    const QFileInfo info(path);
    if (clean.isEmpty() || clean == info.fileName()) {
        return {};
    }
    if (clean.contains(u'/') || clean.contains(QChar::Null) || clean == QLatin1String(".")
        || clean == QLatin1String("..")) {
        return error(QCoreApplication::translate("Files", "!A name can't contain the / character"), true);
    }
    const QString target = info.absoluteDir().filePath(clean);
    const auto result = vela::files::renameItem(path, clean, key);
    switch (result.status) {
    case Rename::Changed:
        return error(
            QCoreApplication::translate("Files", "“%1” changed. Select it again to rename it.").arg(info.fileName()),
            false);
    case Rename::Uncertain:
        return error(
            QCoreApplication::translate("Files", "The item changed during the rename. Check both “%1” and “%2”.")
                .arg(path, target),
            false);
    case Rename::Taken:
        return error(
            QCoreApplication::translate("Files", "!This folder already contains an item named \"%1\".").arg(clean),
            true);
    case Rename::Failed:
        return error(QCoreApplication::translate("Files", "!Couldn't rename \"%1\".").arg(info.fileName()), true);
    case Rename::Renamed: break;
    }
    UndoStep step;
    step.label = QCoreApplication::translate("Files", "Rename");
    step.moves.append({ target, path });
    step.entries.insert(target, result.item.undo);
    pushUndo(step);
    return { { QStringLiteral("path"), target },
        { QStringLiteral("key"), vela::files::removal::entryKey(result.item.identity) } };
}

// --------------------------------------------------------- Recycle Bin --

void FileOps::trash(const QStringList& paths, const QVariant& snapshot)
{
    const auto targets = vela::files::removal::commandTargets(paths, snapshot, false);
    if (targets.isEmpty()) {
        return;
    }
    const int count = int(paths.size());
    const QString items = count == 1 ? QCoreApplication::translate("Files", "1 item")
                                     : QCoreApplication::translate("Files", "%1 items").arg(count);
    auto job = createJob(QCoreApplication::translate("Files", "Moving %1 to Recycle Bin").arg(items),
        QCoreApplication::translate("Files", "Moved %1 to Recycle Bin").arg(items), paths);
    QPointer<FileOps> self(this);
    auto post = [self, id = job->id](qint64 done, qint64 total, QString current, bool finished, QString error) {
        QMetaObject::invokeMethod(
            qApp,
            [=] {
                if (self) {
                    self->updateJob(id, done, total, current, finished, error);
                }
            },
            Qt::QueuedConnection);
    };
    // Ctrl+Z pressed before this ends waits for its step (undo()).
    auto result = std::make_shared<UndoStep>();
    m_pendingTrash.append(result);
    m_metadataPool.start([self, job, targets, post, result] {
        const KeepAwake awake(awakeReason());
        vela::files::removal::BinBatch batch;
        UndoStep& step = *result;
        step.label = QCoreApplication::translate("Files", "Delete");
        const qint64 total = targets.size();
        qint64 done = 0;
        QStringList failures;
        for (const auto& source : targets) {
            if (job->cancelled) {
                break;
            }
            const QString name = QFileInfo(source.path).fileName();
            post(done, total, name, false, QString());
            if (auto entry = batch.trash(source)) {
                step.trashed.append(entry->path);
                step.entries.insert(entry->path, entry->undo);
                step.records.insert(entry->path, entry->record);
                step.originals.append(source.path);
            } else {
                failures.append(name);
            }
            ++done;
        }
        const bool cancelled = job->cancelled;
        QString error;
        if (!failures.isEmpty()) {
            error = failures.size() == 1
                ? QCoreApplication::translate("Files", "Couldn't move \"%1\" to the Recycle Bin.").arg(failures.first())
                : QCoreApplication::translate("Files", "Couldn't move %1 items to the Recycle Bin.")
                      .arg(failures.size());
        } else if (cancelled) {
            error = QCoreApplication::translate("Files", "Canceled");
        }
        const bool ok = error.isEmpty();
        post(ok ? total : done, total, QString(), true, error);
        QMetaObject::invokeMethod(
            qApp,
            [self, result, id = job->id, ok] {
                if (!self) {
                    return;
                }
                if (self->m_pendingTrash.removeOne(result)) {
                    if (result->trashed.isEmpty()) {
                        ++self->m_undoRevision;
                        emit self->undoChanged();
                    } else {
                        self->pushUndo(*result);
                    }
                }
                if (ok) {
                    QTimer::singleShot(1500, self, [self, id] {
                        if (self) {
                            self->dismissJob(id);
                        }
                    });
                }
            },
            Qt::QueuedConnection);
    });
    ++m_undoRevision;
    emit undoChanged();
}

void FileOps::checkInterruptedDeletions()
{
    QPointer<FileOps> self(this);
    m_metadataPool.start([self] {
        const auto folders = vela::files::removal::recoveryFolders();
        if (!folders.isEmpty()) {
            QMetaObject::invokeMethod(qApp, [self, folders] {
                if (self) {
                    emit self->interruptedDeletions(folders);
                }
            });
        }
    });
}

QVariantList FileOps::deletionResults(int id) const
{
    for (const auto& job : m_jobs) {
        if (job->id == id) {
            return job->deletionResults;
        }
    }
    return {};
}

namespace {

struct DeletionReport {
    QVariantList rows;
    qsizetype completed;
    QString error;
};

DeletionReport deletionReport(const QList<vela::files::removal::Result>& results, bool cancelled)
{
    using vela::files::removal::Status;
    const auto count = results.size();
    QVariantList rows;
    rows.reserve(results.size());
    qsizetype completed = 0;
    bool warning = false;
    for (const auto& item : results) {
        const char* status = "failed";
        switch (item.status) {
        case Status::RecordKept:
            status = "record";
            warning = true;
            ++completed;
            break;
        case Status::Deleted:
            status = "deleted";
            ++completed;
            break;
        case Status::Changed: status = "changed"; break;
        case Status::Partial: status = "partial"; break;
        case Status::Cancelled:
            status = "cancelled";
            cancelled = true;
            break;
        case Status::Kept: status = "kept"; break;
        case Status::Failed: break;
        }
        rows.append(QVariantMap { { QStringLiteral("path"), item.path },
            { QStringLiteral("status"), QString::fromLatin1(status) }, { QStringLiteral("recovery"), item.recovery } });
    }
    QString error;
    if (completed != count || warning) {
        error = (cancelled ? QCoreApplication::translate("Files", "Deletion cancelled. Deleted %1 of %2.")
                           : QCoreApplication::translate("Files", "Deleted %1 of %2. Check the results."))
                    .arg(completed)
                    .arg(count);
    }
    return { std::move(rows), completed, std::move(error) };
}

} // namespace

void FileOps::deletePermanently(const QVariant& value)
{
    using namespace vela::files::removal;
    const auto plan = value.value<Plan>();
    if (plan.targets.isEmpty() || !plan.claimed || plan.claimed->exchange(true)) {
        return;
    }
    QStringList paths;
    paths.reserve(plan.targets.size());
    for (const Target& target : plan.targets) {
        paths.append(target.path);
    }
    const auto count = paths.size();
    const QString items = count == 1 ? QCoreApplication::translate("Files", "1 item")
                                     : QCoreApplication::translate("Files", "%1 items").arg(count);
    auto job = createJob(QCoreApplication::translate("Files", "Deleting %1").arg(items),
        QCoreApplication::translate("Files", "Deleted %1").arg(items), paths);
    QPointer<FileOps> self(this);
    // Confirmation runs independently of transfers. Refused targets get
    // a report row but are never submitted for removal, even on a busy disk.
    m_metadataPool.start([self, job, plan, count, trashBase = trashDir()] {
        auto check = confirm(plan, job->cancelled);
        const bool canDelete = !check.accepted.isEmpty();
        auto finish = [self, job, count, trashBase, check = std::move(check)]() mutable {
            QElapsedTimer posted;
            const auto results =
                execute(std::move(check), trashBase, job->cancelled, [&](qsizetype done, const QString& current) {
                    if (posted.isValid() && posted.elapsed() < 80) {
                        return;
                    }
                    posted.start();
                    QMetaObject::invokeMethod(qApp, [self, id = job->id, done, count, current] {
                        if (self) {
                            self->updateJob(id, done, count, current, false, {});
                        }
                    });
                });
            const auto report = deletionReport(results, job->cancelled);
            QMetaObject::invokeMethod(qApp, [self, job, report, count] {
                if (!self) {
                    return;
                }
                job->deletionResults = report.rows;
                self->updateJob(job->id, report.completed, count, {}, true, report.error);
                if (report.error.isEmpty()) {
                    QTimer::singleShot(5000, self, [self, id = job->id] {
                        if (self) {
                            self->dismissJob(id);
                        }
                    });
                }
            });
        };
        if (!canDelete) {
            finish();
            return;
        }
        QMetaObject::invokeMethod(qApp, [self, finish = std::move(finish)]() mutable {
            if (self) {
                self->m_transferPool.start([finish = std::move(finish)]() mutable {
                    const KeepAwake awake(awakeReason());
                    finish();
                });
            }
        });
    });
}

QString FileOps::originalLocation(const QString& trashedPath) const
{
    return trashOriginalLocation(trashedPath);
}

void FileOps::restoreFromTrash(const QStringList& paths, const QVariant& snapshot)
{
    const auto targets = vela::files::removal::commandTargets(paths, snapshot, true);
    if (targets.isEmpty()) {
        return;
    }
    QPointer<FileOps> self(this);
    ++m_pendingCommands;
    m_metadataPool.start([self, targets] {
        const KeepAwake awake(awakeReason());
        using namespace vela::files::removal;
        auto batch = std::make_shared<BinBatch>();
        QList<Transfer> crossDevice;
        QStringList failures;
        QStringList warnings;
        for (const auto& source : targets) {
            const auto& path = source.path;
            Identity observed;
            const QString original = trashOriginalLocation(path, &observed);
            if (original.isEmpty() || !source.record || *source.record != observed || !batch->current(source)) {
                failures.append(QFileInfo(path).fileName());
                continue;
            }
            const QFileInfo target(original);
            QDir().mkpath(target.absolutePath());
            const auto folder = std::make_shared<Destination>(target.absolutePath());
            const QString destination =
                QDir(target.absolutePath()).filePath(uniqueNameIn(target.absolutePath(), target.fileName()));
            const auto result = batch->restore(source, destination, folder->fd);
            if (result == BinBatch::Moved) {
                continue;
            }
            if (result == BinBatch::RecordKept) {
                warnings.append(
                    QCoreApplication::translate("Files", "Restored %1, but couldn't remove its Recycle Bin record.")
                        .arg(destination));
            } else if (result == BinBatch::OtherMount) {
                Transfer fallback;
                fallback.sources = { path };
                fallback.directory = target.absolutePath();
                fallback.destination = folder;
                fallback.move = true;
                fallback.recordUndo = false;
                fallback.returning = Returning { source, batch };
                // The entry in Trash/files may carry a suffix that keeps
                // duplicates apart: it comes back as the name it had.
                fallback.targetName = target.fileName();
                crossDevice.append(fallback);
            } else {
                failures.append(QFileInfo(path).fileName());
            }
        }
        QMetaObject::invokeMethod(
            qApp,
            [self, crossDevice, failures, warnings]() mutable {
                if (!self) {
                    return;
                }
                for (const Transfer& transfer : crossDevice) {
                    self->startTransfer(transfer, QStringLiteral("keep"));
                }
                --self->m_pendingCommands;
                emit self->jobsChanged();
                if (!failures.isEmpty()) {
                    warnings.append(failures.size() == 1
                            ? QCoreApplication::translate("Files", "Couldn't restore \"%1\".").arg(failures.first())
                            : QCoreApplication::translate("Files", "Couldn't restore %1 items.").arg(failures.size()));
                }
                if (!warnings.isEmpty()) {
                    emit self->failed(warnings.join(u'\n'));
                }
            },
            Qt::QueuedConnection);
    });
    emit jobsChanged();
}

// -------------------------------------------------------- compressing --

static QStringList archiveKeys(const QStringList& paths, const QVariant& snapshot)
{
    using namespace vela::files::removal;
    QStringList keys;
    const auto targets = commandTargets(paths, snapshot, false);
    for (const auto& source : targets) {
        keys.append(entryKey(source.identity));
    }
    return keys;
}

void FileOps::compress(
    const QStringList& paths, const QString& format, const QString& request, const QVariant& snapshot)
{
    startCompression(paths, format, request, archiveKeys(paths, snapshot), false);
}

void FileOps::compressFromDesktop(const QStringList& paths, const QString& format, const QStringList& keys)
{
    startCompression(paths, format, {}, keys, true);
}

void FileOps::startCompression(
    const QStringList& paths, const QString& format, const QString& request, const QStringList& keys, bool fromDesktop)
{
    if (paths.isEmpty() || !vela::files::archiveFormat(format)) {
        return;
    }
    const QFileInfo first(paths.first());
    const QString directory = first.absolutePath();
    const auto destination = std::make_shared<Destination>(directory);
    const QString base = first.isDir() ? first.fileName() : first.completeBaseName();
    const QString archiveName = base + u'.' + format;
    const QString archivePath = QDir(directory).filePath(archiveName);

    // Keep the 0.2.1 stream contract. bsdtar never opens the public name.
    const QString type = format == "7z" ? QStringLiteral("7zip") : format == "tar" ? QStringLiteral("paxr") : format;
    QStringList arguments { QStringLiteral("--format"), type, QStringLiteral("-cf"), QStringLiteral("-") };
    if (format == QLatin1String("7z")) {
        arguments << QStringLiteral("--options") << QStringLiteral("7zip:compression-level=3");
    }

    // Keep the usual flat layout unless two search results would overwrite
    // each other on extraction. In that case preserve paths below their
    // common parent for the entire selection.
    QSet<QString> names;
    for (const QString& path : paths) {
        names.insert(QFileInfo(path).fileName().toCaseFolded());
    }
    const bool preservePaths = names.size() != paths.size();
    QDir root(directory);
    if (preservePaths) {
        for (const QString& path : paths) {
            while (!root.isRoot() && !path.startsWith(root.path() + u'/')) {
                root.setPath(QFileInfo(root.path()).absolutePath());
            }
        }
    }
    for (const QString& path : paths) {
        const QFileInfo info(path);
        arguments << QStringLiteral("-C") << (preservePaths ? root.path() : info.absolutePath())
                  << archiveMemberArgument(preservePaths ? root.relativeFilePath(path) : info.fileName());
    }

    auto job = createJob(QCoreApplication::translate("Files", "Compressing to %1").arg(archiveName),
        QCoreApplication::translate("Files", "Compressed to %1").arg(archiveName), paths, directory);
    runArchiveJob(job, arguments, destination, archivePath, archiveName,
        QCoreApplication::translate("Files", "Compress"),
        QCoreApplication::translate("Files", "Couldn't create archive \"%1\".").arg(archiveName), false, request, keys,
        fromDesktop);
}

bool FileOps::isArchive(const QString& path) const
{
    static const QStringList suffixes { QStringLiteral(".zip"), QStringLiteral(".7z"), QStringLiteral(".tar"),
        QStringLiteral(".tar.gz"), QStringLiteral(".tgz"), QStringLiteral(".tar.xz"), QStringLiteral(".tar.zst"),
        QStringLiteral(".tar.bz2"), QStringLiteral(".rar") };
    return std::any_of(suffixes.cbegin(), suffixes.cend(),
        [&](const QString& s) { return path.endsWith(s, Qt::CaseInsensitive); });
}

void FileOps::extractAll(const QString& path, const QString& request, const QVariant& snapshot)
{
    const auto keys = archiveKeys({ path }, snapshot);
    // "Extract all": into a folder named after the archive, next to it.
    const QFileInfo info(path);
    QString base = info.fileName();
    for (const QString& s : { QStringLiteral(".tar.gz"), QStringLiteral(".tar.xz"), QStringLiteral(".tar.zst"),
             QStringLiteral(".tar.bz2") }) {
        if (base.endsWith(s, Qt::CaseInsensitive)) {
            base.chop(s.size());
        }
    }
    if (base == info.fileName()) {
        base = info.completeBaseName();
    }
    if (base.isEmpty() || base == "." || base == "..") {
        base = info.fileName();
    }
    const QString target = QDir(info.absolutePath()).filePath(base);
    const auto destination = std::make_shared<Destination>(info.absolutePath());

    auto job = createJob(QCoreApplication::translate("Files", "Extracting %1").arg(info.fileName()),
        QCoreApplication::translate("Files", "Extracted %1").arg(info.fileName()), { path }, target);
    runArchiveJob(job, { QStringLiteral("-xf"), info.absoluteFilePath() }, destination, target, info.fileName(),
        QCoreApplication::translate("Files", "Extract"),
        QCoreApplication::translate("Files", "Couldn't extract \"%1\".").arg(info.fileName()), true, request, keys);
}

void FileOps::runArchiveJob(const std::shared_ptr<Job>& job, const QStringList& arguments,
    const std::shared_ptr<const Destination>& destination, const QString& output, const QString& current,
    const QString& undoLabel, const QString& failure, bool extracting, const QString& request, const QStringList& keys,
    bool fromDesktop)
{
    QPointer<FileOps> self(this);
    auto post = [self, id = job->id](qint64 done, qint64 total, QString current, bool finished, QString error) {
        QMetaObject::invokeMethod(
            qApp,
            [=] {
                if (self) {
                    self->updateJob(id, done, total, current, finished, error);
                }
            },
            Qt::QueuedConnection);
    };
    m_transferPool.start([self, job, arguments, destination, output, current, undoLabel, failure, post, extracting,
                             request, keys, fromDesktop] {
        const KeepAwake awake(awakeReason());
        using namespace vela::files::removal;
        const auto cancelled = [] { return QCoreApplication::translate("Files", "Canceled"); };
        post(0, 0, current, false, QString());
        const auto stillSelected = [&] {
            if (keys.size() != job->sources.size() || keys.contains(QString())) {
                return false;
            }
            for (qsizetype i = 0; i < keys.size(); ++i) {
                if (job->cancelled || keys.at(i) != entryKey(job->sources.at(i))) {
                    return false;
                }
            }
            return true;
        };
        if (!destination->matches() || !stillSelected()) {
            post(0, 0, {}, true, job->cancelled ? cancelled() : failure);
            return;
        }
        if (!extracting) {
            const auto directory = QFileInfo(destination->directory).canonicalFilePath();
            for (const auto& source : std::as_const(job->sources)) {
                const QFileInfo item(source);
                if (item.isDir() && !item.isSymLink()
                    && vela::files::pathContains(item.canonicalFilePath(), directory)) {
                    post(0, 0, {}, true,
                        QCoreApplication::translate("Files", "The destination folder is inside the source folder."));
                    return;
                }
            }
        }

        // Keep the child and the staging directory on the pinned mount.
        // A cancellation or a failed process never removes a public path.
        const auto pattern =
            extracting ? QStringLiteral(".vela-extract-XXXXXX") : QStringLiteral(".vela-archive-XXXXXX");
        QTemporaryDir staging(QDir(destination->anchored()).filePath(pattern));
        // Never let an early exit recursively remove a different
        // directory that took the private name. All child accesses
        // use the descriptor, even if the directory has moved.
        staging.setAutoRemove(false);
        if (!staging.isValid()) {
            post(0, 0, {}, true, failure);
            return;
        }
        const Destination scratch(staging.path());
        const auto stage = directoryObject(scratch.fd);
        if (!stage.inode) {
            post(0, 0, {}, true, failure);
            return;
        }
        const auto removeEmpty = qScopeGuard([&] {
            if (scratch.matches()) {
                QDir().rmdir(staging.path());
            }
        });
        const auto source = QDir(scratch.anchored()).filePath(QStringLiteral("contents"));
        // The staging directory stays private. Its child becomes the published
        // folder, so use the same creation defaults as a new folder in Files.
        if (extracting && !QDir().mkdir(source)) {
            post(0, 0, {}, true, failure);
            return;
        }
        // Normal creation permissions, narrowed by umask.
        const auto bytes = QFile::encodeName(source);
        const int fd = ::open(bytes.constData(),
            O_CLOEXEC | O_NOFOLLOW | (extracting ? O_PATH | O_DIRECTORY : O_CREAT | O_EXCL | O_WRONLY),
            0666); // NOSONAR(cpp:S2612)
        if (fd < 0) {
            post(0, 0, {}, true, failure);
            return;
        }
        const auto closeStage = qScopeGuard([fd] { ::close(fd); });
        const auto stillOurs = [&] {
            const auto opened = identify(fd, stage);
            return opened.valid() && opened == identify(source, stage);
        };
        const auto discard = [&] {
            if (stillOurs()) {
                if (extracting) {
                    QDir(source).removeRecursively();
                } else {
                    QFile::remove(source);
                }
            }
        };
        auto cleanup = qScopeGuard(discard);
        vela::process::ExternalProcess proc;
        proc.setStandardInputFile(QProcess::nullDevice());
        if (extracting) {
            proc.setStandardOutputFile(QProcess::nullDevice());
            proc.setChildProcessModifier([fd] {
                if (::fchdir(fd) < 0) {
                    _exit(1);
                }
            });
        } else {
            proc.setProcessChannelMode(QProcess::ForwardedOutputChannel);
            proc.setChildProcessModifier([fd] {
                if (::dup2(fd, STDOUT_FILENO) < 0) {
                    _exit(1);
                }
            });
        }
        if (!stillSelected()) {
            post(0, 0, {}, true, job->cancelled ? cancelled() : failure);
            return;
        }
        proc.start(QStringLiteral("bsdtar"), arguments);
        QString error;
        if (!proc.waitForStarted(5000)) {
            error = QCoreApplication::translate("Files", "Couldn't start archive tool (bsdtar).");
        } else {
            while (proc.state() != QProcess::NotRunning && !proc.waitForFinished(100)) {
                if (job->cancelled) {
                    proc.terminate();
                    if (!proc.waitForFinished(1500)) {
                        proc.kill();
                        proc.waitForFinished(1500);
                    }
                    break;
                }
            }
            if (job->cancelled) {
                error = QCoreApplication::translate("Files", "Canceled");
            } else if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
                const QString detail = QString::fromLocal8Bit(proc.readAllStandardError()).trimmed();
                error = detail.isEmpty() ? failure : detail.section(u'\n', 0, 0);
            }
        }
        if (!scratch.matches() || !stillOurs()) {
            error = failure;
        }
        struct stat info { };
        if (error.isEmpty() && !extracting && (::fstat(fd, &info) != 0 || info.st_size <= 0 || ::fsync(fd) != 0)) {
            error = failure;
        }
        QString published;
        const auto parent = directoryObject(destination->fd);
        const auto base = QFileInfo(output).fileName();
        for (int attempt = 0; error.isEmpty() && !job->cancelled && attempt < 1000; ++attempt) {
            if (!stillSelected() || !destination->matches() || !scratch.matches() || !stillOurs()) {
                break;
            }
            const auto name = uniqueNameIn(destination->anchored(), base);
            const auto path = QDir(destination->directory).filePath(name);
            if (destination->publish(source, path, RENAME_NOREPLACE)) {
                published = path;
                break;
            }
            if (!extracting && (errno == EINVAL || errno == ENOSYS || errno == EOPNOTSUPP)
                && ::linkat(AT_FDCWD, bytes.constData(), destination->fd, QFile::encodeName(name).constData(), 0)
                    == 0) {
                published = path;
                break;
            }
            if (errno != EEXIST) {
                break;
            }
        }
        discard(); // The hard-link fallback changes ctime here.
        cleanup.dismiss();
        const auto item = published.isEmpty() ? Publication {} : publication(published);
        if (error.isEmpty() && (!item.identity.valid() || item.identity != identify(fd, parent))) {
            error = job->cancelled && published.isEmpty() ? cancelled() : failure;
        }
        QMetaObject::invokeMethod(
            qApp,
            [self, output = published, item, error, extracting, job, undoLabel, id = job->id, request, fromDesktop] {
                if (!self) {
                    return;
                }
                const bool ok = error.isEmpty();
                if (ok && !extracting) {
                    job->doneTitle =
                        QCoreApplication::translate("Files", "Compressed to %1").arg(QFileInfo(output).fileName());
                }
                self->updateJob(id, ok ? 1 : 0, 1, {}, true, error);
                if (!self || !ok) {
                    return;
                }
                UndoStep step;
                step.label = undoLabel;
                step.created.append(output);
                step.entries.insert(output, item.undo);
                const auto key = vela::files::removal::entryKey(item.identity);
                self->pushUndo(step, fromDesktop, key);
                emit self->created(output, false, request, key);
                QTimer::singleShot(1500, self, [self, id] {
                    if (self) {
                        self->dismissJob(id);
                    }
                });
            },
            Qt::QueuedConnection);
    });
}

// ---------------------------------------------------------------- undo --

void FileOps::pushUndo(UndoStep step, bool fromDesktop, const QString& selectKey)
{
    // A caller that cannot identify an item at publication cannot
    // authorize its later removal by reading the same name again.
    if (step.entries.isEmpty()) {
        return;
    }
    if (fromDesktop) {
        QJsonArray moves;
        for (const auto& [current, original] : std::as_const(step.moves)) {
            moves.append(QJsonArray { current, original });
        }
        QJsonObject entries;
        for (auto it = step.entries.cbegin(); it != step.entries.cend(); ++it) {
            entries.insert(it.key(), it.value());
        }
        QJsonObject payload { { QStringLiteral("entries"), entries }, { QStringLiteral("label"), step.label },
            { QStringLiteral("moves"), moves },
            { QStringLiteral("created"), QJsonArray::fromStringList(step.created) } };
        if (!selectKey.isEmpty()) {
            payload.insert(QStringLiteral("selectKey"), selectKey);
        }
        // Report only committed operations, including the
        // successful subset of a later failed transfer.
        sendToShell("desktop-transfer-undo " + QJsonDocument(payload).toJson(QJsonDocument::Compact));
    }
    m_undo.append(std::move(step));
    if (m_undo.size() > 30) {
        m_undo.removeFirst();
    }
    ++m_undoRevision;
    emit undoChanged();
}

QString FileOps::undoText() const
{
    if (!m_pendingTrash.isEmpty()) {
        return QCoreApplication::translate("Files", "Delete");
    }
    return m_undo.isEmpty() ? QString() : m_undo.last().label;
}

// Even two adjacent operations called "Copy" are different offers. A
// keyboard Undo always operates on the current stack instead.
bool FileOps::undoOffered(const QString& token)
{
    if (token != undoToken() || undoText().isEmpty()) {
        return false;
    }
    undo();
    return true;
}

void FileOps::undo()
{
    if (!m_pendingTrash.isEmpty()) {
        // The same serial pool fills this result before reading it. Queue now
        // so later Restore requests cannot overtake the immediate Undo.
        applyUndo(m_pendingTrash.takeLast());
        ++m_undoRevision;
        emit undoChanged();
        return;
    }
    if (m_undo.isEmpty()) {
        return;
    }
    applyUndo(std::make_shared<UndoStep>(m_undo.takeLast()));
    ++m_undoRevision;
    emit undoChanged();
}

void FileOps::applyUndo(std::shared_ptr<const UndoStep> result)
{
    QPointer<FileOps> self(this);
    ++m_pendingCommands;
    m_metadataPool.start([self, result] {
        const KeepAwake awake(awakeReason());
        using namespace vela::files::removal;
        const UndoStep& step = *result;
        const auto captured = [&](const QString& path) {
            const auto key = step.entries.value(path);
            const auto item = publication(path);
            return !key.isEmpty() && key == item.undo ? item.identity : Identity {};
        };
        auto batch = std::make_shared<BinBatch>();
        QList<Transfer> crossDevice;
        int failedCount = 0;
        for (const auto& [current, original] : step.moves) {
            Target source { current, captured(current) };
            if (!source.identity.valid() || entryExists(original)) {
                ++failedCount;
                continue;
            }
            const QFileInfo info(original);
            QDir().mkpath(info.absolutePath());
            const auto folder = std::make_shared<Destination>(info.absolutePath());
            const auto moved = batch->restore(source, original, folder->fd);
            if (moved == BinBatch::OtherMount) {
                Transfer fallback;
                fallback.sources = { current };
                fallback.directory = info.absolutePath();
                fallback.destination = folder;
                fallback.move = true;
                fallback.recordUndo = false;
                fallback.returning = Returning { source, batch };
                fallback.targetName = info.fileName();
                crossDevice.append(fallback);
            } else if (moved != BinBatch::Moved) {
                ++failedCount;
            }
        }
        for (const QString& path : step.created) {
            const bool owned =
                step.newFolder.valid() ? vela::files::stillEmpty(path, step.newFolder) : captured(path).valid();
            if (entryExists(path) && (!owned || !QFile::moveToTrash(path))) {
                ++failedCount;
            }
        }
        for (qsizetype i = 0; i < step.trashed.size(); ++i) {
            // From the Recycle Bin (…/Trash/files/name) back to its place, without
            // the record in …/Trash/info.
            const QString inTrash = step.trashed.at(i);
            const QString original = step.originals.at(i);
            Target source { inTrash, captured(inTrash), false, step.records.value(inTrash) };
            if (batch->restore(source, original) != BinBatch::Moved) {
                ++failedCount;
            }
        }
        QMetaObject::invokeMethod(
            qApp,
            [self, crossDevice, failedCount] {
                if (!self) {
                    return;
                }
                for (const Transfer& transfer : crossDevice) {
                    self->startTransfer(transfer, QStringLiteral("keep"));
                }
                --self->m_pendingCommands;
                emit self->jobsChanged();
                if (failedCount > 0) {
                    emit self->failed(QCoreApplication::translate("Files", "Couldn't undo all changes."));
                }
            },
            Qt::QueuedConnection);
    });
    emit jobsChanged();
}

void FileOps::sendShellFileDialog(const QByteArray& action, const QStringList& paths, const QString& directoryId)
{
    // Capture before the IPC round trip: another Explorer window might gain
    // focus while an older shell is being probed.
    QString sourceScreen;
    if (QWindow* window = QGuiApplication::focusWindow()) {
        if (QScreen* screen = window->screen()) {
            sourceScreen = screen->name();
        }
    }
    const QString runtimeDir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    const QString display = qEnvironmentVariable("WAYLAND_DISPLAY", QStringLiteral("wayland-0"));
    const QString socketPath = runtimeDir + QStringLiteral("/vela-shell-") + display + QStringLiteral(".sock");

    auto* socket = new QLocalSocket(this);
    auto* timer = new QTimer(socket);
    timer->setSingleShot(true);
    auto sent = std::make_shared<bool>(false);
    auto connected = std::make_shared<bool>(false);

    const auto sendPayload = [socket, timer, sent, action, paths, sourceScreen, directoryId](bool screenAware) {
        if (*sent) {
            return;
        }
        *sent = true;
        timer->stop();
        QByteArray payload;
        if (screenAware) {
            QJsonObject request;
            request.insert(QStringLiteral("paths"), QJsonArray::fromStringList(paths));
            if (!directoryId.isEmpty()) {
                request.insert(QStringLiteral("directoryId"), directoryId);
            }
            if (!sourceScreen.isEmpty()) {
                request.insert(QStringLiteral("screen"), sourceScreen);
            }
            payload = QJsonDocument(request).toJson(QJsonDocument::Compact);
        } else {
            payload = QJsonDocument(QJsonArray::fromStringList(paths)).toJson(QJsonDocument::Compact);
        }
        timer->start(5000);
        socket->write(action + ' ' + payload + '\n');
        socket->disconnectFromServer();
    };

    connect(socket, &QLocalSocket::connected, socket, [socket, timer, connected] {
        *connected = true;
        // A running shell may predate the screen-aware JSON format. Old shells
        // silently accept ping but give no reply; new shells answer "2".
        socket->write("ping\n");
        socket->flush();
        timer->start(300);
    });
    connect(socket, &QLocalSocket::readyRead, socket, [socket, sendPayload] {
        if (socket->canReadLine()) {
            const bool screenAware = socket->readLine().trimmed() == "2";
            sendPayload(screenAware);
        }
    });
    const auto fail = [this, socket, timer, sent, reported = std::make_shared<bool>(false)] {
        if (*reported) {
            return;
        }
        *reported = true;
        *sent = true;
        timer->stop();
        socket->abort();
        socket->deleteLater();
        emit failed(QCoreApplication::translate("Files", "Couldn't reach the Vela desktop shell."));
    };
    connect(socket, &QLocalSocket::disconnected, socket, [socket, timer] {
        timer->stop();
        socket->deleteLater();
    });
    connect(timer, &QTimer::timeout, socket, [connected, sent, sendPayload, fail] {
        if (*connected && !*sent) {
            sendPayload(false);
        } else {
            fail();
        }
    });
    connect(socket, &QLocalSocket::errorOccurred, socket, fail);

    timer->start(500);
    socket->connectToServer(socketPath);
}

void FileOps::showProperties(const QStringList& paths)
{
    sendShellFileDialog("properties", paths);
}

void FileOps::share(const QStringList& paths)
{
    sendShellFileDialog("share", paths);
}

void FileOps::chooseApp(const QString& path)
{
    sendShellFileDialog("open-with", { path });
}

void FileOps::newShortcut(const QString& directory, const QString& directoryId)
{
    if (!directoryId.isEmpty() && Destination(directory).accepts(directoryId)) {
        sendShellFileDialog("new-shortcut", { directory }, directoryId);
    }
}

// ---------------------------------------------------------- shortcuts --

void FileOps::createLinks(const QStringList& paths, const QString& request, const QVariant& snapshot)
{
    makeLinks(vela::files::removal::commandTargets(paths, snapshot, false), {}, request);
}

void FileOps::pasteLinks(const QString& directory, const QString& request, const QString& directoryId)
{
    const auto destination = std::make_shared<Destination>(directory);
    if (!destination->accepts(directoryId)) {
        emit failed(QCoreApplication::translate("Files", "Couldn't write to %1").arg(directory));
        return;
    }
    const QMimeData* mime = QGuiApplication::clipboard()->mimeData();
    if (!mime || !mime->hasUrls()) {
        return;
    }
    QStringList paths;
    const auto urls = mime->urls();
    for (const QUrl& url : urls) {
        if (url.isLocalFile() && QFileInfo::exists(url.toLocalFile())) {
            paths.append(url.toLocalFile());
        }
    }
    makeLinks(vela::files::removal::commandTargets(paths, {}, false), destination, request);
}

void FileOps::makeLinks(const QList<vela::files::removal::Target>& sources,
    const std::shared_ptr<const Destination>& chosen, const QString& request)
{
    using namespace vela::files::removal;
    UndoStep step;
    step.label = QCoreApplication::translate("Files", "New");
    QString selection;
    for (const auto& source : sources) {
        const QFileInfo info(source.path);
        auto destination = chosen;
        if (!destination) {
            // Fall back to the desktop when the source folder is read-only.
            destination = std::make_shared<Destination>(QFileInfo(info.absolutePath()).isWritable()
                    ? info.absolutePath()
                    : QStandardPaths::writableLocation(QStandardPaths::DesktopLocation));
        }
        const auto name = chosen && info.absolutePath() != destination->directory ? info.fileName() : linkNameFor(info);
        const auto path = QDir(destination->directory).filePath(freeNameIn(destination->anchored(), name));
        const auto item = source.identity.valid() && source.identity == identify(source.path)
            ? destination->shortcut(path, source.path)
            : Publication {};
        if (item.undo.isEmpty()) {
            emit failed(
                QCoreApplication::translate("Files", "Couldn't create a shortcut to \"%1\".").arg(info.fileName()));
            continue;
        }
        step.created.append(path);
        step.entries.insert(path, item.undo);
        selection = entryKey(item.identity);
    }
    if (!step.created.isEmpty()) {
        pushUndo(step);
        emit created(step.created.last(), false, request, selection);
    } else if (chosen && sources.isEmpty()) {
        emit failed(QCoreApplication::translate("Files", "Couldn't create shortcuts here."));
    }
}

bool FileOps::isLink(const QString& path) const
{
    return QFileInfo(path).isSymLink();
}

QString FileOps::linkTarget(const QString& path) const
{
    return QFileInfo(path).symLinkTarget();
}

// -------------------------------------------- preview and details --

QVariantMap FileOps::details(const QString& path) const
{
    return fileDetails(path);
}

QString FileOps::previewText(const QString& path) const
{
    return previewTextFromFile(path);
}

bool FileOps::isImage(const QString& path) const
{
    return isReadableImage(path);
}

bool FileOps::pdfSupported() const
{
    return pdfCompiledIn();
}

bool FileOps::mediaSupported() const
{
    return mediaCompiledIn();
}

void FileOps::loadPreview(const QString& path, const QString& mode)
{
    const quint64 generation = m_previewGeneration->fetch_add(1) + 1;
    auto counter = m_previewGeneration;
    if (path.isEmpty()) {
        emit previewReady(path, mode, {});
        return;
    }
    QPointer<FileOps> self(this);
    m_quickPool.start([self, counter, generation, path, mode] {
        if (counter->load() != generation) {
            return;
        }
        QVariantMap out = fileDetails(path);
        if (counter->load() != generation) {
            return;
        }
        const bool isDir = out.value(QStringLiteral("isDir")).toBool();
        if (mode == QLatin1String("preview") && !isDir) {
            const QString text = previewTextFromFile(path);
            out[QStringLiteral("text")] = text;
            out[QStringLiteral("isImage")] = text.isEmpty() && isReadableImage(path);
        }
        if (counter->load() != generation) {
            return;
        }
        QMetaObject::invokeMethod(
            qApp,
            [self, counter, generation, path, mode, out] {
                if (self && counter->load() == generation) {
                    emit self->previewReady(path, mode, out);
                }
            },
            Qt::QueuedConnection);
    });
}

void FileOps::peek(const QString& path)
{
    QPointer<FileOps> self(this);
    m_quickPool.start([self, path] {
        QVariantMap out = fileDetails(path);
        const bool isDir = out.value(QStringLiteral("isDir")).toBool();
        // A FIFO, socket or device is never opened: it could block this thread for good.
        const bool regular = QFileInfo(path).isFile();
        QString kind = peek::classify(out.value(QStringLiteral("mime")).toString(), isDir,
            regular && QImageReader(path).canRead(), pdfCompiledIn(), mediaCompiledIn());
        if (!isDir && !regular) {
            kind = QStringLiteral("other");
        } else if (kind == QLatin1String("other")) {
            QFile file(path);
            if (file.open(QIODevice::ReadOnly) && peek::looksLikeText(file.read(peek::sniffBytes))) {
                kind = QStringLiteral("text");
            }
        }
        out[QStringLiteral("kind")] = kind;
        if (kind == QLatin1String("folder")) {
            // A bounded walk: a huge tree must not hold the preview.
            qint64 total = 0;
            int seen = 0;
            QDirIterator it(path, QDir::Files | QDir::Hidden | QDir::NoSymLinks, QDirIterator::Subdirectories);
            while (it.hasNext() && seen < 20000) {
                it.next();
                total += it.fileInfo().size();
                ++seen;
            }
            out[QStringLiteral("sizeText")] = (it.hasNext() ? QStringLiteral("> ") : QString()) + ::formatSize(total);
        } else if (kind == QLatin1String("text")) {
            QFile file(path);
            if (file.open(QIODevice::ReadOnly)) {
                bool cut = false;
                const QString text = peek::truncateText(file.read(peek::maxTextBytes), file.size(), peek::maxTextBytes, &cut);
                out[QStringLiteral("text")] = text.isEmpty() ? QStringLiteral(" ") : text;
                out[QStringLiteral("truncated")] = cut;
            }
        }
        QMetaObject::invokeMethod(
            qApp,
            [self, path, out] {
                if (self) {
                    emit self->peekReady(path, out);
                }
            },
            Qt::QueuedConnection);
    });
}

// ------------------------------------------------------------- misc --

QString FileOps::formatSize(double bytes) const
{
    return ::formatSize(qint64(bytes));
}

QStringList FileOps::subfolders(const QString& path, bool hidden) const
{
    QDir::Filters filters = QDir::Dirs | QDir::NoDotAndDotDot;
    if (hidden) {
        filters |= QDir::Hidden;
    }
    QStringList names = QDir(path).entryList(filters);
    QCollator collator;
    if (collator.locale() == QLocale::c()) {
        collator.setLocale(QLocale(QLocale::English));
    }
    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    std::sort(names.begin(), names.end(), collator);
    return names;
}

QString FileOps::resolve(const QString& text, const QString& base) const
{
    QString path = text.trimmed();
    if (path.startsWith(QLatin1String("file://"))) {
        path = QUrl(path).toLocalFile();
    }
    if (path == QLatin1String("~") || path.startsWith(QLatin1String("~/"))) {
        path = QDir::homePath() + path.mid(1);
    }
    if (!path.startsWith(u'/')) {
        path = QDir(base.startsWith(u'/') ? base : QDir::homePath()).filePath(path);
    }
    const QFileInfo info(path);
    return info.isDir() ? info.absoluteFilePath() : QString();
}

/** Open another Files window, forwarding an absolute initial location when supplied. */
bool FileOps::newWindow(const QString& location) const
{
    QStringList args;
    if (location.startsWith(u'/')) {
        if (!QFileInfo(location).isDir()) {
            return false;
        }
        args.append(location);
    } else if (location == QLatin1String("thispc:")) {
        args.append(QStringLiteral("--this-pc"));
    }
    return vela::process::startDetached(QCoreApplication::applicationFilePath(), args);
}
