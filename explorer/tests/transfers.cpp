// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Tests of Explorer's copies and moves, without a UI: the cases where a
// file manager must never lose data. Each test works in a temporary directory
// of its own.
//
//   ctest --test-dir build -R files-copies   (or build/explorer/vela-files-test)

#include "appmodel.h"
#include "../../common/filetransferrequest.h"
#include "fileops.h"
#include "permanentremoval.h"
#include "../../common/tests/fakeinhibitors.h"
#include "systemactions.h"
#include "../src/transferlocks.h"

#include <QClipboard>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QSemaphore>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStorageInfo>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <csignal>
#include <fcntl.h>
#include <functional>
#include <memory>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

namespace {

std::atomic<int> exchangeError { 0 };
int pauseExchange = 0; // child process only: 1 before exchange, 2 after

struct SyncGate {
    QSemaphore waiting;
    QSemaphore resume;
    std::atomic<int> arrivals { 0 };
    std::atomic<bool> timedOut { false };
};

// Configured before submitting jobs, inspected after their completion.
struct TransferFault {
    QByteArray crossDeviceSource;
    QByteArray nestedDevice;
    QByteArray bindMount;
    QByteArray competingDestination;
    QByteArray lateSource;
    QByteArray editSource;
    QByteArray editDuringCleanup;
    QByteArray redirectDirectory;
    QByteArray redirectTarget;
    QByteArray editDestination;
    QByteArray oldLookup;
    std::function<bool()> onLookup;
    QByteArray substituteDirectory;
    int lookupCountdown = 1;
    QByteArray publishedChild;
    QByteArray scanPrefix;
    std::unique_ptr<SyncGate> scan;
    std::shared_ptr<const std::atomic_bool> scanStop;
    std::unique_ptr<SyncGate> gate;
    std::unique_ptr<SyncGate> cleanup;
    std::function<void(const char*)> beforeStat;
    std::function<void(struct statx&)> adjustStatx;
    std::function<void()> beforePublication;
    std::function<void(const char*)> beforeClaim;
    std::function<bool(const char*)> beforeUnlink;
    std::function<void(const char*, const char*, unsigned)> afterRename;
    std::function<bool()> onSync;
    std::function<int(int)> beforeDataSync;
    bool crossMountTemp = false;
    QByteArray firstTemp;
    bool claimStage = false;
    QByteArray substitutePath;
    bool substituteChild = false;
    bool competingFolder = false;
    bool addAfterExchange = false;
    int linkError = 0;
    int failSync = 0;
    int syncs = 0;
    bool inserted = false;
    bool swapped = false;
    QString originalStage;
};

TransferFault& transferFault()
{
    static TransferFault state;
    return state;
}

bool createConcurrentFile(const QByteArray& name)
{
    QFile file(QFile::decodeName(name));
    return file.open(QIODevice::WriteOnly | QIODevice::NewOnly) && file.write("concurrent") == 10 && file.flush();
}

bool editKeepingMtime(const QByteArray& name)
{
    struct stat st { };
    if (::stat(name.constData(), &st) != 0) {
        return false;
    }
    const timespec times[] = { st.st_atim, st.st_mtim };
    QTest::qSleep(10);
    QFile file(QFile::decodeName(name));
    return file.open(QIODevice::WriteOnly) && file.write("edited") == 6 && file.flush()
        && ::futimens(file.handle(), times) == 0;
}

bool interceptRename(const char* from, const char* to)
{
    auto& fault = transferFault();
    if (fault.crossDeviceSource == from) {
        errno = EXDEV;
        return true;
    }
    if (!fault.inserted && fault.competingDestination == to) {
        fault.inserted =
            fault.competingFolder ? ::mkdir(to, 0700) == 0 : createConcurrentFile(fault.competingDestination);
    }
    return false;
}

void pauseAtExchange(int phase)
{
    if (pauseExchange == phase) {
        constexpr char marker[] = "exchange-boundary\n";
        ::write(STDOUT_FILENO, marker, sizeof(marker) - 1);
        ::raise(SIGSTOP);
    }
}

} // namespace

extern "C" int __real_renameat2(int oldfd, const char* from, int newfd, const char* to, unsigned int flags);
extern "C" int __real_rename(const char* from, const char* to);
extern "C" int __real_syncfs(int fd);
extern "C" int __real_unlinkat(int fd, const char* name, int flags);
extern "C" int __real_fdatasync(int fd);
extern "C" int __real_lstat(const char* path, struct stat* st);

static void observeScan(const char* path)
{
    auto& fault = transferFault();
    const bool match = fault.oldLookup == path && !fault.inserted;
    if (match) {
        --fault.lookupCountdown;
    }
    if (match && fault.lookupCountdown == 0) {
        if (fault.onLookup) {
            fault.inserted = fault.onLookup();
        } else if (fault.substituteDirectory.isEmpty()) {
            fault.inserted = editKeepingMtime(fault.publishedChild);
        } else {
            fault.inserted =
                __real_renameat2(AT_FDCWD, fault.substituteDirectory.constData(), AT_FDCWD, path, RENAME_EXCHANGE) == 0;
        }
    }
    if (!fault.substitutePath.isEmpty() && !fault.inserted
        && (fault.substituteChild ? QByteArrayView(path).endsWith("/newdir")
                                  : QByteArrayView(path).contains(".vela-copy-"))) {
        // Swap in the competing entry before Files first inspects the new entry.
        // Both names must exist and neither is ever vacant.
        fault.inserted =
            __real_renameat2(AT_FDCWD, fault.substitutePath.constData(), AT_FDCWD, path, RENAME_EXCHANGE) == 0;
    }
    if (fault.scan && QByteArrayView(path).startsWith(fault.scanPrefix) && ++fault.scan->arrivals == 1) {
        fault.scan->waiting.release();
        // The destructor joins this worker. Wait only for its stop
        // request, with a bound in case shutdown stops setting the flag.
        QDeadlineTimer deadline(5000);
        while (!fault.scanStop->load() && !deadline.hasExpired()) {
            QTest::qSleep(1);
        }
    }
}

// Simulate mount boundaries without mounting anything on the host.
extern "C" int __real_statx(int fd, const char* path, int flags, unsigned mask, struct statx* info);
extern "C" int __wrap_statx(int fd, const char* path, int flags, unsigned mask, struct statx* info)
{
    if (transferFault().beforeStat && !transferFault().inserted) {
        transferFault().beforeStat(path);
    }
    const int result = __real_statx(fd, path, flags, mask, info);
    if (result == 0 && transferFault().adjustStatx) {
        transferFault().adjustStatx(*info);
    }
    if (result == 0 && !transferFault().bindMount.isEmpty() && transferFault().bindMount == path) {
        info->stx_attributes |= STATX_ATTR_MOUNT_ROOT;
        info->stx_attributes_mask |= STATX_ATTR_MOUNT_ROOT;
    }
    return result;
}

template <typename Stat> static int reportDevice(const char* path, Stat* st, int result)
{
    const auto& nested = transferFault().nestedDevice;
    if (result == 0 && !nested.isEmpty() && QByteArrayView(path).endsWith(nested)) {
        st->st_dev ^= 1;
    }
    return result;
}

extern "C" int __wrap_lstat(const char* path, struct stat* st)
{
    observeScan(path);
    return reportDevice(path, st, __real_lstat(path, st));
}

#ifdef __GLIBC__
// With _FILE_OFFSET_BITS=64 glibc redirects lstat to the large-file symbol.
extern "C" int __real_lstat64(const char* path, struct stat64* st);
extern "C" int __wrap_lstat64(const char* path, struct stat64* st)
{
    observeScan(path);
    return reportDevice(path, st, __real_lstat64(path, st));
}
#endif

extern "C" int __wrap_unlinkat(int fd, const char* name, int flags)
{
    auto& fault = transferFault();
    if (fault.beforeUnlink && !fault.beforeUnlink(name)) {
        errno = EACCES;
        return -1;
    }
    const int result = __real_unlinkat(fd, name, flags);
    if (result == 0 && fault.cleanup && ++fault.cleanup->arrivals == 1) {
        fault.cleanup->waiting.release();
        fault.inserted = fault.cleanup->resume.tryAcquire(1, 10000);
    }
    if (result == 0 && !fault.editDuringCleanup.isEmpty() && !fault.inserted) {
        fault.inserted = editKeepingMtime(fault.editDuringCleanup);
    }
    return result;
}

extern "C" int __wrap_fdatasync(int fd)
{
    auto& fault = transferFault();
    if (fault.beforeDataSync) {
        return fault.beforeDataSync(fd);
    }
    if (!fault.editDestination.isEmpty() && !fault.inserted) {
        QFile file(QFile::decodeName(fault.editDestination));
        fault.inserted = file.open(QIODevice::WriteOnly) && file.write("saved") == 5 && file.flush();
    }
    return __real_fdatasync(fd);
}

extern "C" int __wrap_rename(const char* from, const char* to)
{
    return interceptRename(from, to) ? -1 : __real_rename(from, to);
}

extern "C" int __wrap_syncfs(int fd)
{
    auto& fault = transferFault();
    if (fault.onSync && !fault.inserted) {
        fault.inserted = fault.onSync();
    }
    if (fault.gate && ++fault.gate->arrivals <= 4) {
        fault.gate->waiting.release();
        if (!fault.gate->resume.tryAcquire(1, 10000)) {
            fault.gate->timedOut = true;
            errno = ETIMEDOUT;
            return -1;
        }
    }
    if (!fault.redirectDirectory.isEmpty() && !fault.inserted) {
        fault.inserted =
            __real_rename(fault.redirectDirectory.constData(), (fault.redirectDirectory + ".old").constData()) == 0
            && ::symlink(fault.redirectTarget.constData(), fault.redirectDirectory.constData()) == 0;
    }
    if (!fault.editSource.isEmpty() && !fault.inserted) {
        QTest::qSleep(10); // Let the filesystem clock advance past publication.
        QFile file(QFile::decodeName(fault.editSource));
        fault.inserted = file.open(QIODevice::Append) && file.write(" edit") == 5 && file.flush();
    }
    if (!fault.lateSource.isEmpty() && !fault.inserted) {
        fault.inserted = createConcurrentFile(fault.lateSource);
    }
    if (fault.failSync) {
        ++fault.syncs;
        if (fault.syncs == fault.failSync) {
            errno = EIO;
            return -1;
        }
    }
    return __real_syncfs(fd);
}

extern "C" int __real_linkat(int oldfd, const char* from, int newfd, const char* to, int flags);
extern "C" int __wrap_linkat(int oldfd, const char* from, int newfd, const char* to, int flags)
{
    const auto& cross = transferFault().crossDeviceSource;
    if (!cross.isEmpty()
        && (cross == from
            || ((flags & AT_SYMLINK_FOLLOW)
                && QFile::encodeName(QFile::symLinkTarget(QFile::decodeName(from))) == cross))) {
        errno = EXDEV;
        return -1;
    }
    if (const int failure = transferFault().linkError) {
        transferFault().inserted = true;
        errno = failure;
        return -1;
    }
    return __real_linkat(oldfd, from, newfd, to, flags);
}

extern "C" int __wrap_renameat2(int oldfd, const char* from, int newfd, const char* to, unsigned int flags)
{
    auto& state = transferFault();
    // Observe the same absolute names for transfers published relative
    // to the pinned destination. Removal tests use two distinct dirfds.
    const bool relative = newfd != AT_FDCWD && (oldfd == newfd || oldfd == AT_FDCWD);
    const auto base = relative ? QFile::encodeName(QFile::symLinkTarget(QStringLiteral("/proc/self/fd/%1").arg(newfd)))
                               : QByteArray();
    const QByteArray source = relative && oldfd == newfd ? base + '/' + from : QByteArray(from);
    const QByteArray target = relative ? base + '/' + to : QByteArray(to);
    if (oldfd != newfd && oldfd != AT_FDCWD && newfd != AT_FDCWD && flags == RENAME_NOREPLACE) {
        pauseAtExchange(3);
    }
    if (state.beforeClaim && oldfd != AT_FDCWD && newfd != AT_FDCWD && flags == RENAME_NOREPLACE) {
        state.beforeClaim(from);
    }
    if (state.crossMountTemp && !state.inserted && oldfd == AT_FDCWD && newfd != AT_FDCWD
        && flags == RENAME_NOREPLACE) {
        state.firstTemp = QByteArray(from);
        state.inserted = true;
        errno = EXDEV;
        return -1;
    }
    if (state.claimStage && !state.inserted && QByteArrayView(to).contains(".vela-copy-")) {
        if (QFileInfo::exists(QFile::decodeName(target))) {
            __real_rename(target.constData(), (target + ".saved").constData());
        }
        state.inserted = createConcurrentFile(target);
    }
    if (interceptRename(source.constData(), target.constData())) {
        return -1;
    }
    if (flags == RENAME_EXCHANGE) {
        if (const int failure = exchangeError.load()) {
            errno = failure;
            return -1;
        }
        pauseAtExchange(1);
    }
    if (state.beforePublication) {
        state.beforePublication();
    }
    const int result = __real_renameat2(oldfd, from, newfd, to, flags);
    if (result == 0 && transferFault().afterRename) {
        transferFault().afterRename(source.constData(), target.constData(), flags);
    }
    if (flags == RENAME_EXCHANGE && result == 0) {
        pauseAtExchange(2);
        auto& fault = transferFault();
        if (fault.addAfterExchange) {
            fault.inserted = createConcurrentFile(source + "/sub/new");
        }
    }
    return result;
}

namespace {

void write(const QString& path, const QByteArray& data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(file.write(data), data.size());
}

QByteArray read(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray("<illeggibile>");
}

// The copy temporaries (".name.vela-copy-*") left under `dir`.
QStringList leftovers(const QString& dir)
{
    QStringList found;
    QDirIterator it(dir, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
        QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        if (it.fileName().contains(QLatin1String(".vela-copy-"))) {
            found.append(it.filePath());
        }
    }
    return found;
}

} // namespace

class Transfers : public QObject {
    Q_OBJECT

    AppModel m_apps;
    TransferFault& fault = transferFault();
    FileOps* m_ops = nullptr;
    QTemporaryDir* m_dir = nullptr;
    QString m_policy = QStringLiteral("replace"); // the answer to conflicts

    QString path(const QString& relative) const { return m_dir->filePath(relative); }

    // Drags `sources` into `directory` (2 = move, 1 = copy) and waits for the
    // job to finish. Returns the job's error (empty if it went fine).
    QString transfer(const QStringList& sources, const QString& directory, int action)
    {
        QStringList urls;
        for (const QString& source : sources) {
            urls.append(QUrl::fromLocalFile(source).toString());
        }
        const int before = int(m_ops->jobs().size());
        m_ops->drop(urls, directory, action);
        QString error = QStringLiteral("<no job>");
        const bool finished = QTest::qWaitFor(
            [&] {
                const QVariantList jobs = m_ops->jobs();
                if (jobs.size() <= before) {
                    return false;
                }
                const QVariantMap job = jobs.last().toMap();
                if (!job.value(QStringLiteral("finished")).toBool()) {
                    return false;
                }
                error = job.value(QStringLiteral("error")).toString();
                return true;
            },
            30000);
        if (!finished) {
            QTest::qFail("Transfer job did not finish", __FILE__, __LINE__);
        }
        return error;
    }

    QVariantMap jobById(int id) const
    {
        const auto jobs = m_ops->jobs();
        for (const auto& item : jobs) {
            const auto job = item.toMap();
            if (job.value("id").toInt() == id) {
                return job;
            }
        }
        return {};
    }

    static QVariant planFor(const QStringList& paths)
    {
        vela::files::removal::Plan plan;
        for (const QString& path : paths) {
            using namespace vela::files::removal;
            Target item { path, identify(path) };
            if (QFileInfo(path).absolutePath()
                == QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/Trash/files") {
                item.record = trashRecord(path);
            }
            plan.targets.append(item);
        }
        return QVariant::fromValue(plan);
    }

private slots:
    void init()
    {
        fault = {};
        m_dir = new QTemporaryDir;
        QVERIFY(m_dir->isValid());
        m_ops = new FileOps(&m_apps);
        m_policy = QStringLiteral("replace");
        connect(m_ops, &FileOps::conflict, this, [this] { m_ops->resolveConflict(m_policy); });
    }

    void cleanup()
    {
        delete m_ops;
        delete m_dir;
    }

    void copyAsPath()
    {
        const QStringList paths { QStringLiteral("/a b/it's"), QStringLiteral("/$HOME/`name`/\"\\\nλ") };
        m_ops->copyAsPath(paths);
        const QString text = QGuiApplication::clipboard()->text();
        QCOMPARE(text, QStringLiteral("'/a b/it'\\''s' '/$HOME/`name`/\"\\\nλ'"));
        QProcess shell;
        shell.start(QStringLiteral("/bin/sh"), { QStringLiteral("-c"), QStringLiteral("printf '%s\\0' ") + text });
        QVERIFY(shell.waitForFinished());
        QCOMPARE(shell.exitCode(), 0);
        QCOMPARE(shell.readAllStandardOutput(), paths.join(QChar::Null).toUtf8() + '\0');
        m_ops->copyAsPath({});
        QVERIFY(QGuiApplication::clipboard()->text().isEmpty());
    }

    // Space on a FIFO with no writer: answered as "other", never opened
    // (an open would block the worker thread for good).
    void peekFifo()
    {
        const QString fifo = path(QStringLiteral("pipe"));
        QCOMPARE(mkfifo(QFile::encodeName(fifo).constData(), 0600), 0);
        QSignalSpy ready(m_ops, &FileOps::peekReady);
        m_ops->peek(fifo);
        QVERIFY(ready.wait(5000));
        QCOMPARE(ready.first().at(1).toMap().value(QStringLiteral("kind")).toString(), QStringLiteral("other"));
    }

    void shellTransferRequest_data()
    {
        QTest::addColumn<int>("action");
        QTest::newRow("copy") << 1;
        QTest::newRow("move") << 2;
        QTest::newRow("auto") << 0;
    }

    void shellTransferRequest()
    {
        QFETCH(int, action);
        const QString source = path("source/- file with spaces.txt");
        const QString destination = path("destination");
        write(source, "tracked transfer");
        QVERIFY(QDir().mkpath(destination));

        const auto expected = static_cast<vela::files::TransferAction>(action);
        const QStringList args = vela::files::transferArguments(expected, destination, { source });
        QCOMPARE(args.at(0), QStringLiteral("--vela-transfer"));
        QCOMPARE(args.at(3), QStringLiteral("--")); // paths cannot become flags
        vela::files::TransferRequest decoded;
        QVERIFY(vela::files::parseTransferArguments(args, &decoded));
        QCOMPARE(static_cast<int>(decoded.action), action);
        QCOMPARE(decoded.directory, destination);
        QCOMPARE(decoded.sources, QStringList { source });

        // Exactly the path used by Explorer drops and the desktop shell.
        QCOMPARE(transfer(decoded.sources, decoded.directory, static_cast<int>(decoded.action)), QString());
        QCOMPARE(read(path("destination/- file with spaces.txt")), QByteArray("tracked transfer"));
        QCOMPARE(QFileInfo::exists(source), action == 1); // automatic move on the same filesystem
        QCOMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(leftovers(m_dir->path()).isEmpty());
    }

    void destinationWhileLaunching()
    {
        using namespace vela::files;
        const auto source = path("in/note");
        const auto destination = path("out");
        write(source, "unchanged");
        QVERIFY(QDir().mkdir(destination));
        const auto id = removal::directoryKey(removal::directoryObject(destination));
        const auto args = transferArguments(TransferAction::Move, destination, { source }, {}, {}, id);
        TransferRequest request;
        QVERIFY(parseTransferArguments(args, &request));
        QCOMPARE(request.directoryId, id);
        QCOMPARE(request.sources, QStringList { source });
        QVERIFY(QDir().rename(destination, path("previous")));
        QVERIFY(QDir().mkdir(destination));
        QSignalSpy failed(m_ops, &FileOps::failed);
        m_ops->dropFromDesktop(
            { QUrl::fromLocalFile(source).toString() }, request.directory, int(request.action), request.directoryId);
        QCOMPARE(failed.size(), 1);
        QCOMPARE(m_ops->activeJobCount(), 0);
        QCOMPARE(read(source), QByteArray("unchanged"));
    }

    void malformedShellTransferRequest()
    {
        vela::files::TransferRequest request;
        QVERIFY(!vela::files::parseTransferArguments({}, &request));
        QVERIFY(!vela::files::parseTransferArguments(
            { QStringLiteral("--vela-transfer"), QStringLiteral("oops"), path("destination"),
              QStringLiteral("--"), path("source") }, &request));
        QVERIFY(!vela::files::parseTransferArguments(
            { QStringLiteral("--vela-transfer"), QStringLiteral("copy"), path("destination"),
              QStringLiteral("-not-delimiter"), path("source") }, &request));
        QVERIFY(!vela::files::parseTransferArguments(
            { QStringLiteral("--vela-transfer"), QStringLiteral("copy"), path("destination"),
              QStringLiteral("--") }, &request));
    }

    void moveCleanup_data()
    {
        QTest::addColumn<bool>("merge");
        QTest::addColumn<bool>("syncError");
        QTest::newRow("cross-device-late-file") << false << false;
        QTest::newRow("merge-late-file") << true << false;
        QTest::newRow("cross-device-sync-error") << false << true;
        QTest::newRow("merge-sync-error") << true << true;
    }

    void moveCleanup()
    {
        QFETCH(bool, merge);
        QFETCH(bool, syncError);
        const QString source = path("a/tree");
        write(source + "/sub/original", "data");
        QVERIFY(QDir().mkpath(path("b")));
        if (merge) {
            write(path("b/tree/existing"), "existing");
        } else {
            fault.crossDeviceSource = QFile::encodeName(source);
        }
        if (syncError) {
            fault.failSync = 1;
        } else {
            fault.lateSource = QFile::encodeName(source + "/sub/late");
        }
        QSignalSpy created(m_ops, &FileOps::created);
        const QString error = transfer({ source }, path("b"), 2);
        QCOMPARE(read(path("b/tree/sub/original")), "data");
        if (merge) {
            QCOMPARE(read(path("b/tree/existing")), "existing");
        }
        if (syncError) {
            QCOMPARE(fault.syncs, 1);
            QCOMPARE(created.count(), 1);
            QCOMPARE(created.first().first().toString(), path("b/tree"));
        } else {
            QVERIFY(fault.inserted);
            QCOMPARE(read(source + "/sub/late"), "concurrent");
        }
        QCOMPARE(read(source + "/sub/original"), "data");
        QVERIFY(!error.isEmpty());
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void editedSourceDuringSync()
    {
        write(path("a/file"), "original");
        QVERIFY(QDir().mkpath(path("b")));
        fault.crossDeviceSource = QFile::encodeName(path("a/file"));
        fault.editSource = fault.crossDeviceSource;
        const QString error = transfer({ path("a/file") }, path("b"), 2);
        QVERIFY(fault.inserted);
        QCOMPARE(read(path("b/file")), "original");
        QCOMPARE(read(path("a/file")), "original edit");
        QVERIFY(error.contains(path("a/file")));
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void copySyncFailure()
    {
        write(path("a/file"), "original");
        QVERIFY(QDir().mkpath(path("b")));
        fault.failSync = 1;
        const QString error = transfer({ path("a/file") }, path("b"), 1);
        QCOMPARE(fault.syncs, 1);
        QVERIFY(error.contains(path("b")));
        QCOMPARE(read(path("a/file")), "original");
    }

    void competingDestination_data()
    {
        QTest::addColumn<int>("action");
        QTest::addColumn<QString>("kind");
        QTest::newRow("copy") << 1 << QStringLiteral("file");
        QTest::newRow("move") << 2 << QStringLiteral("file");
        QTest::newRow("folder") << 1 << QStringLiteral("folder");
        QTest::newRow("link") << 1 << QStringLiteral("link");
        QTest::newRow("merge") << 2 << QStringLiteral("merge");
    }

    void competingDestination()
    {
        QFETCH(int, action);
        QFETCH(QString, kind);
        const QString source = path("a/item");
        const bool merge = kind == "merge";
        const bool folder = merge || kind == "folder";
        const QString destination = path(merge ? "b/item/file" : "b/item");
        QVERIFY(QDir().mkpath(path("b")));
        if (merge) {
            write(path("b/item/existing"), "existing");
        }
        if (kind == "link") {
            write(path("a/target"), "original");
            QVERIFY(QFile::link(path("a/target"), source));
        } else {
            write(folder ? source + "/file" : source, "original");
        }
        fault.competingDestination = QFile::encodeName(destination);
        fault.competingFolder = kind == "folder";
        const QString error = transfer({ source }, path("b"), action);
        QVERIFY(fault.inserted);
        if (fault.competingFolder) {
            QVERIFY(QDir(destination).exists());
            QVERIFY(QDir(destination).isEmpty());
        } else {
            QCOMPARE(read(destination), "concurrent");
        }
        QCOMPARE(read(folder ? source + "/file" : source), "original");
        QVERIFY(error.contains(destination));
        QVERIFY(m_ops->undoText().isEmpty());
        QVERIFY(leftovers(m_dir->path()).isEmpty());
    }

    void replaceOnlyPromptedNames()
    {
        write(path("a/known"), "updated");
        write(path("a/other"), "new");
        write(path("b/known"), "old");
        // The user approved just the one conflict. A second name appears
        // while the prompt is open, before the worker chooses its targets.
        disconnect(m_ops, &FileOps::conflict, this, nullptr);
        connect(m_ops, &FileOps::conflict, this, [this](int count) {
            QCOMPARE(count, 1);
            write(path("b/other"), "concurrent");
            m_ops->resolveConflict(QStringLiteral("replace"));
        });
        QCOMPARE(transfer({ path("a/known"), path("a/other") }, path("b"), 1), QString());
        QCOMPARE(read(path("b/known")), "updated");
        QCOMPARE(read(path("b/other")), "concurrent");
        QCOMPARE(read(path("b/other (2)")), "new");
    }

    void replaceOncePerName()
    {
        write(path("a/item"), "first");
        write(path("c/item"), "second");
        write(path("b/item"), "old");
        QCOMPARE(transfer({ path("a/item"), path("c/item") }, path("b"), 2), QString());
        QCOMPARE(read(path("b/item")), "first");
        QCOMPARE(read(path("b/item (2)")), "second");
    }

    void mergeConflictDuringPrompt()
    {
        write(path("a/tree/sub/item"), "original");
        write(path("b/tree/sub/other"), "existing");
        disconnect(m_ops, &FileOps::conflict, this, nullptr);
        connect(m_ops, &FileOps::conflict, this, [this] {
            write(path("b/tree/sub/item"), "concurrent");
            m_ops->resolveConflict(QStringLiteral("replace"));
        });
        const QString error = transfer({ path("a/tree") }, path("b"), 2);
        QCOMPARE(read(path("b/tree/sub/item")), "concurrent");
        QCOMPARE(read(path("a/tree/sub/item")), "original");
        QVERIFY(error.contains(path("b/tree/sub/item")));
    }

    void mergedMoveCannotUndoWholeFolder()
    {
        write(path("a/tree/file"), "new");
        write(path("b/tree/other"), "existing");
        QCOMPARE(transfer({ path("a/tree") }, path("b"), 2), QString());
        QCOMPARE(read(path("b/tree/file")), "new");
        QCOMPARE(read(path("b/tree/other")), "existing");
        QVERIFY(!QFileInfo::exists(path("a/tree")));
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void exchangeSyncFailure_data()
    {
        QTest::addColumn<int>("phase");
        QTest::newRow("before") << 1;
        QTest::newRow("after") << 2;
    }

    void exchangeSyncFailure()
    {
        QFETCH(int, phase);
        write(path("a/item"), "new");
        write(path("b/item/file"), "old");
        fault.failSync = phase;
        QSignalSpy created(m_ops, &FileOps::created);
        const QString error = transfer({ path("a/item") }, path("b"), 2);
        QCOMPARE(fault.syncs, phase);
        QVERIFY(!error.isEmpty());
        QCOMPARE(read(path("a/item")), "new");
        const auto staged = leftovers(m_dir->path());
        if (phase == 1) {
            QCOMPARE(created.count(), 0);
            QVERIFY(staged.isEmpty());
            QCOMPARE(read(path("b/item/file")), "old");
        } else {
            QCOMPARE(created.count(), 1);
            QCOMPARE(created.first().first().toString(), path("b/item"));
            QCOMPARE(read(path("b/item")), "new");
            QCOMPARE(staged.size(), 1);
            QVERIFY(error.contains(staged.first()));
            QCOMPARE(read(staged.first() + "/file"), "old");
        }
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void changedDestination_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<int>("action");
        QTest::newRow("copy") << QStringLiteral("file") << 1;
        QTest::newRow("rename") << QStringLiteral("file") << 2;
        QTest::newRow("nested") << QStringLiteral("child") << 2;
        QTest::newRow("merge-root") << QStringLiteral("folder") << 2;
        QTest::newRow("exchange") << QStringLiteral("exchange") << 2;
        QTest::newRow("during-staging") << QStringLiteral("staging") << 2;
        QTest::newRow("during-write") << QStringLiteral("write") << 2;
    }

    void changedDestination()
    {
        QFETCH(QString, kind);
        QFETCH(int, action);
        const QString source = path("a/item");
        const QString dest = path("b/item");
        const bool merge = kind == "child" || kind == "folder";
        const QString original = merge || kind == "exchange" || kind == "staging" ? source + "/file" : source;
        const QString existing = merge ? dest + "/file" : dest;
        write(original, "original");
        write(existing, "old");
        if (kind == "staging") {
            fault.editSource = QFile::encodeName(dest);
        } else if (kind == "write") {
            fault.crossDeviceSource = QFile::encodeName(source);
            fault.editDestination = QFile::encodeName(dest);
        } else {
            disconnect(m_ops, &FileOps::conflict, this, nullptr);
            connect(m_ops, &FileOps::conflict, this, [=, this] {
                if (kind == "folder") {
                    QVERIFY(QDir().rename(dest, dest + ".old"));
                    write(dest + "/other", "saved");
                } else {
                    QVERIFY(QFile::rename(existing, existing + ".old"));
                    write(existing, "saved");
                }
                m_ops->resolveConflict(QStringLiteral("replace"));
            });
        }
        const QString error = transfer({ source }, path("b"), action);
        if (kind == "write" || kind == "staging") {
            QVERIFY(fault.inserted);
        }
        if (kind == "folder") {
            QVERIFY(!QFileInfo::exists(existing));
            QCOMPARE(read(dest + "/other"), "saved");
        } else {
            QCOMPARE(read(existing), kind == "staging" ? "old edit" : "saved");
        }
        QCOMPARE(read(original), "original");
        QVERIFY(error.contains(dest));
        QVERIFY(m_ops->undoText().isEmpty());
        QVERIFY(leftovers(m_dir->path()).isEmpty());
    }

    void replacementAliases_data()
    {
        QTest::addColumn<bool>("alias");
        QTest::newRow("same-inode") << true;
        QTest::newRow("different-inodes") << false;
    }

    void replacementAliases()
    {
        QFETCH(bool, alias);
        write(path("a/note"), "first");
        write(path("c/NOTE"), "second");
        write(path("b/note"), "old");
        if (QFileInfo::exists(path("b/NOTE"))) {
            if (!alias) {
                QSKIP("The destination cannot store case-distinct names");
            }
        } else if (alias) {
            // Exercise the same identity under two spellings without a special mount.
            QCOMPARE(
                ::link(QFile::encodeName(path("b/note")).constData(), QFile::encodeName(path("b/NOTE")).constData()),
                0);
        } else {
            write(path("b/NOTE"), "other");
        }
        QCOMPARE(transfer({ path("a/note"), path("c/NOTE") }, path("b"), 2), QString());
        QCOMPARE(read(path("b/note")), "first");
        QCOMPARE(read(path(alias ? "b/NOTE (2)" : "b/NOTE")), "second");
    }

    void cleanupChecksCtime_data()
    {
        QTest::addColumn<bool>("linked");
        QTest::newRow("independent") << false;
        QTest::newRow("hard-links") << true;
    }

    void cleanupChecksCtime()
    {
        QFETCH(bool, linked);
        write(path("a/tree/a"), "before");
        if (linked) {
            QCOMPARE(::link(QFile::encodeName(path("a/tree/a")).constData(),
                         QFile::encodeName(path("a/tree/z")).constData()),
                0);
        } else {
            write(path("a/tree/z"), "other");
        }
        write(path("b/tree/existing"), "existing");
        fault.editDuringCleanup = QFile::encodeName(path("a/tree/a"));
        const QString error = transfer({ path("a/tree") }, path("b"), 2);
        QVERIFY(fault.inserted);
        QCOMPARE(read(path("a/tree/a")), "edited");
        QCOMPARE(read(path("b/tree/a")), "before");
        QVERIFY(!error.isEmpty());
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void changedAtPublication_data()
    {
        QTest::addColumn<QString>("kind");
        for (const char* kind : { "same-size", "resized", "symlink", "exchange", "merge", "merge-resized" }) {
            QTest::newRow(kind) << QString::fromLatin1(kind);
        }
    }

    void changedAtPublication()
    {
        QFETCH(QString, kind);
        const QString source = path("a/item");
        const QString dest = path("b/item");
        const QString suffix = kind.startsWith("merge") ? "/child" : "";
        QVERIFY(QDir().mkpath(path("b")));
        if (kind == "symlink") {
            write(path("a/before"), "target");
            QVERIFY(QFile::link(QStringLiteral("before"), source));
        } else {
            write(source + suffix, "before");
        }
        if (kind == "exchange" || !suffix.isEmpty()) {
            write(dest + "/keep", "old");
        }
        fault.crossDeviceSource = QFile::encodeName(source);
        const QByteArray target = QFile::encodeName(dest + suffix);
        fault.afterRename = [this, target, kind](const char*, const char* to, unsigned) {
            if (target != to) {
                return;
            }
            if (kind == "symlink") {
                fault.inserted =
                    __real_rename(to, (target + ".saved").constData()) == 0 && ::symlink("edited", to) == 0;
            } else {
                QFile file(QFile::decodeName(to));
                const QByteArray bytes = kind.endsWith("resized") ? "longer!" : "edited";
                fault.inserted = file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.flush();
            }
        };
        QSignalSpy created(m_ops, &FileOps::created);
        const QString error = transfer({ source }, path("b"), 2);
        QVERIFY(fault.inserted);
        QVERIFY(!error.isEmpty());
        QVERIFY(m_ops->undoText().isEmpty());
        if (kind == "symlink") {
            QCOMPARE(QFileInfo(source).readSymLink(), QStringLiteral("before"));
            QCOMPARE(QFileInfo(dest).readSymLink(), QStringLiteral("edited"));
        } else {
            QCOMPARE(read(source + suffix), "before");
            QCOMPARE(read(dest + suffix), kind.endsWith("resized") ? "longer!" : "edited");
        }
        QCOMPARE(created.count(), 1);
        QCOMPARE(created.first().first().toString(), dest);
        if (kind == "resized" || kind == "symlink") {
            QVERIFY(created.first().at(3).toString().isEmpty());
        }
        if (kind == "exchange") {
            const auto staged = leftovers(path("b"));
            QCOMPARE(staged.size(), 1);
            QCOMPARE(read(staged.first() + "/keep"), "old");
        }
    }

    void changedPublishedFile_data()
    {
        QTest::addColumn<QString>("phase");
        for (const char* phase : { "sync", "cleanup", "exchange" }) {
            QTest::newRow(phase) << QString::fromLatin1(phase);
        }
    }

    void changedPublishedFile()
    {
        QFETCH(QString, phase);
        const bool merge = phase == "cleanup";
        const QString source = path(merge ? "a/item/a" : "a/item");
        const QString dest = path(merge ? "b/item/a" : "b/item");
        write(source, "before");
        QVERIFY(QDir().mkpath(path("b")));
        if (merge) {
            write(path("a/item/z"), "other");
            write(path("b/item/existing"), "existing");
            // Same length and restored mtime after the first unlink.
            fault.editDuringCleanup = QFile::encodeName(dest);
        } else {
            if (phase == "exchange") {
                write(dest + "/inside", "old");
            }
            fault.crossDeviceSource = QFile::encodeName(source);
            fault.editSource = QFile::encodeName(dest);
        }
        const QString error = transfer({ path("a/item") }, path("b"), 2);
        QVERIFY(fault.inserted);
        QCOMPARE(read(dest), merge ? "edited" : "before edit");
        QCOMPARE(read(source), "before");
        QVERIFY(!error.isEmpty());
        QVERIFY(m_ops->undoText().isEmpty());
        if (phase == "exchange") {
            const auto staged = leftovers(m_dir->path());
            QCOMPARE(staged.size(), 1);
            QCOMPARE(read(staged.first() + "/inside"), "old");
        }
    }

    void cleanupHardLinkedSymlinks()
    {
        QVERIFY(QDir().mkpath(path("a/tree")));
        QVERIFY(QFile::link(QStringLiteral("../missing"), path("a/tree/a")));
        QCOMPARE(
            ::link(QFile::encodeName(path("a/tree/a")).constData(), QFile::encodeName(path("a/tree/b")).constData()),
            0);
        write(path("b/tree/existing"), "existing");
        QCOMPARE(transfer({ path("a/tree") }, path("b"), 2), QString());
        QCOMPARE(QFileInfo(path("b/tree/a")).readSymLink(), QStringLiteral("../missing"));
        QCOMPARE(QFileInfo(path("b/tree/b")).readSymLink(), QStringLiteral("../missing"));
        QVERIFY(!QFileInfo::exists(path("a/tree")));
    }

    void cleanupAllowsOwnHardLinkChanges_data()
    {
        QTest::addColumn<bool>("existingLink");
        QTest::newRow("fresh") << false;
        QTest::newRow("existing") << true;
    }

    void cleanupAllowsOwnHardLinkChanges()
    {
        QFETCH(bool, existingLink);
        write(path("a/tree/a"), "data");
        QCOMPARE(
            ::link(QFile::encodeName(path("a/tree/a")).constData(), QFile::encodeName(path("a/tree/b")).constData()),
            0);
        write(path("b/tree/existing"), "existing");
        if (existingLink) {
            QCOMPARE(::link(QFile::encodeName(path("a/tree/a")).constData(),
                         QFile::encodeName(path("b/tree/a")).constData()),
                0);
        }
        QCOMPARE(transfer({ path("a/tree") }, path("b"), 2), QString());
        QCOMPARE(read(path("b/tree/a")), "data");
        QCOMPARE(read(path("b/tree/b")), "data");
        QVERIFY(!QFileInfo::exists(path("a/tree")));
    }

    void mergeExistingHardLink_data()
    {
        QTest::addColumn<bool>("syncError");
        QTest::newRow("success") << false;
        QTest::newRow("sync-failure") << true;
    }

    void mergeExistingHardLink()
    {
        QFETCH(bool, syncError);
        const QString source = path("a/tree/file");
        const QString dest = path("b/tree/file");
        write(source, "original");
        QVERIFY(QDir().mkpath(path("b/tree")));
        QCOMPARE(::link(QFile::encodeName(source).constData(), QFile::encodeName(dest).constData()), 0);
        struct stat before { };
        QCOMPARE(::stat(QFile::encodeName(dest).constData(), &before), 0);
        fault.failSync = syncError ? 1 : 0;
        const QString error = transfer({ path("a/tree") }, path("b"), 2);
        struct stat after { };
        QCOMPARE(::stat(QFile::encodeName(dest).constData(), &after), 0);
        QCOMPARE(after.st_ino, before.st_ino);
        QCOMPARE(read(dest), "original");
        QCOMPARE(!error.isEmpty(), syncError);
        QCOMPARE(QFileInfo::exists(source), syncError);
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void copyIntoWriteOnlyDirectory_data() { mergeExistingHardLink_data(); }

    void copyIntoWriteOnlyDirectory()
    {
        QFETCH(bool, syncError);
        if (::geteuid() == 0) {
            QSKIP("Root can read a write-only directory");
        }
        write(path("a/item"), "source");
        QVERIFY(QDir().mkpath(path("b")));
        QVERIFY(QFile::setPermissions(path("b"), QFile::WriteOwner | QFile::ExeOwner));
        fault.failSync = syncError ? 1 : 0;
        const QString error = transfer({ path("a/item") }, path("b"), 1);
        QVERIFY(QFile::setPermissions(path("b"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        QCOMPARE(read(path("b/item")), "source");
        QCOMPARE(read(path("a/item")), "source");
        QCOMPARE(!error.isEmpty(), syncError);
        QCOMPARE(fault.syncs, syncError ? 1 : 0);
    }

    void destinationRedirectedDuringSync_data()
    {
        QTest::addColumn<QString>("kind");
        for (const char* kind : { "cross-device", "same-device", "merge-child", "folder", "symlink" }) {
            QTest::newRow(kind) << QString::fromLatin1(kind);
        }
    }

    void destinationRedirectedDuringSync()
    {
        QFETCH(QString, kind);
        const bool cross = kind == "cross-device";
        const bool merge = kind == "merge-child";
        const bool folder = kind == "folder";
        const bool link = kind == "symlink";
        QTemporaryDir other(cross ? QStringLiteral("/dev/shm/vela-transfer-XXXXXX") : path("other-XXXXXX"));
        if (cross
            && (!other.isValid() || QStorageInfo(other.path()).device() == QStorageInfo(m_dir->path()).device())) {
            QSKIP("Needs a second filesystem");
        }
        QVERIFY(other.isValid());
        const QString file = merge ? "item/sub/file" : folder ? "item/file" : "item";
        if (link) {
            write(path("target"), "source");
            QVERIFY(QDir().mkpath(path("a")));
            QVERIFY(QFile::link(path("target"), path("a/item")));
        } else {
            write(path("a/") + file, "source");
        }
        if (merge) {
            write(path("b/item/sub/existing"), "existing");
        }
        const QString redirected = merge ? "file" : file;
        write(other.filePath(redirected), "other");
        QVERIFY(QDir().mkpath(path("b")));
        fault.crossDeviceSource = QFile::encodeName(path("a/item"));
        const QString directory = path(merge ? "b/item/sub" : "b");
        fault.redirectDirectory = QFile::encodeName(directory);
        fault.redirectTarget = QFile::encodeName(other.path());
        const QString error = transfer({ path("a/item") }, path("b"), 2);
        QVERIFY(fault.inserted);
        QCOMPARE(read(directory + ".old/" + redirected), "source");
        QCOMPARE(read(path("a/") + file), "source");
        QCOMPARE(read(other.filePath(redirected)), "other");
        QVERIFY(!error.isEmpty());
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void stopConflictScanOnShutdown()
    {
        for (int i = 0; i < 10; ++i) {
            write(path("a/tree/" + QString::number(i)), "source");
        }
        QVERIFY(QDir().mkpath(path("b/tree")));
        fault.scanPrefix = QFile::encodeName(path("b/tree/"));
        fault.scan = std::make_unique<SyncGate>();
        fault.scanStop = m_ops->m_stopConflictScan;
        m_ops->drop({ QUrl::fromLocalFile(path("a/tree")).toString() }, path("b"), 1);
        QVERIFY(fault.scan->waiting.tryAcquire(1, 5000));
        delete m_ops;
        m_ops = nullptr;
        QVERIFY(fault.scanStop->load());
        QCOMPARE(fault.scan->arrivals.load(), 1);
    }

    void mergePromptWhileTransfersBusy()
    {
        write(path("a/tree/file"), "new");
        write(path("b/tree/file"), "old");
        for (int i = 0; i < 4; ++i) {
            write(path("a/file" + QString::number(i)), "data");
        }
        fault.gate = std::make_unique<SyncGate>();
        for (int i = 0; i < 4; ++i) {
            const QString source = path("a/file" + QString::number(i));
            m_ops->drop({ QUrl::fromLocalFile(source).toString() }, path("b"), 1);
        }
        const bool busy = fault.gate->waiting.tryAcquire(4, 5000);
        m_policy = QStringLiteral("cancel");
        QSignalSpy prompts(m_ops, &FileOps::conflict);
        m_ops->drop({ QUrl::fromLocalFile(path("a/tree")).toString() }, path("b"), 1);
        const bool prompted = QTest::qWaitFor([&] { return !prompts.isEmpty(); }, 2000);
        fault.gate->resume.release(4);
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(!fault.gate->timedOut.load());
        QCOMPARE(fault.gate->arrivals.load(), 4);
        QVERIFY(busy);
        QVERIFY(prompted);
    }

    // The computer doesn't suspend by itself during a job, nor stays awake
    // after it, canceled or not.
    void keepsAwakeWhileWorking()
    {
        if (!qEnvironmentVariableIsSet("VELA_TEST_PRIVATE_BUS")) {
            QSKIP("needs a private bus");
        }
        FakeInhibitors logind;
        QVERIFY(logind.start());
        write(path("a/file"), "new");
        write(path("b/file"), "old");
        fault.gate = std::make_unique<SyncGate>();
        m_policy = QStringLiteral("replace");
        m_ops->drop({ QUrl::fromLocalFile(path("a/file")).toString() }, path("b"), 1);
        QVERIFY(QTest::qWaitFor([&] { return fault.gate->waiting.tryAcquire(); }, 5000));
        QTRY_COMPARE(logind.held(), 1);
        QCOMPARE(logind.requests.constFirst().constFirst(), QStringLiteral("idle"));
        QVERIFY(!logind.requests.constFirst().join(u' ').contains(m_dir->path()));
        fault.gate->resume.release(4);
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QTRY_COMPARE(logind.held(), 0);
        QCOMPARE(read(path("b/file")), "new");

        // The confirmation worker hands the approved items to a different
        // pool. The hold must cover removal there, through the last unlink.
        fault.cleanup = std::make_unique<SyncGate>();
        const auto unblock = qScopeGuard([&] { fault.cleanup->resume.release(); });
        m_ops->deletePermanently(planFor({ path("b/file") }));
        QTRY_VERIFY(fault.cleanup->waiting.available() > 0);
        QTRY_COMPARE(logind.held(), 1);
        QVERIFY(!logind.requests.constLast().join(u' ').contains(m_dir->path()));
        fault.cleanup->resume.release();
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QTRY_COMPARE(logind.held(), 0);
        QVERIFY(!QFileInfo::exists(path("b/file")));

        if (QStandardPaths::findExecutable(QStringLiteral("bsdtar")).isEmpty()) {
            return;
        }
        const QString archive = path("waiting.tar");
        QCOMPARE(::mkfifo(QFile::encodeName(archive).constData(), 0600), 0);
        m_ops->extractAll(archive);
        QTRY_COMPARE(logind.held(), 1);
        m_ops->cancelJob(m_ops->jobs().constLast().toMap().value(QStringLiteral("id")).toInt());
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QTRY_COMPARE(logind.held(), 0);
    }

    void copyNewFile()
    {
        write(path("a/photo.jpg"), "content");
        QDir().mkpath(path("b"));
        QCOMPARE(transfer({ path("a/photo.jpg") }, path("b"), 1), QString());
        QCOMPARE(read(path("b/photo.jpg")), QByteArray("content"));
        QCOMPARE(read(path("a/photo.jpg")), QByteArray("content"));
        QVERIFY(leftovers(m_dir->path()).isEmpty());
    }

    void replaceKeepsMetadata()
    {
        write(path("a/doc.txt"), "new");
        write(path("b/doc.txt"), "old");
        const QDateTime when = QDateTime::fromSecsSinceEpoch(1700000000);
        QFile source(path("a/doc.txt"));
        QVERIFY(source.open(QIODevice::ReadWrite));
        QVERIFY(source.setFileTime(when, QFileDevice::FileModificationTime));
        source.close();
        QFile::setPermissions(path("a/doc.txt"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);

        QCOMPARE(transfer({ path("a/doc.txt") }, path("b"), 1), QString());
        QCOMPARE(read(path("b/doc.txt")), QByteArray("new"));
        QCOMPARE(QFileInfo(path("b/doc.txt")).lastModified(), when);
        QVERIFY(QFileInfo(path("b/doc.txt")).permissions() & QFile::ExeOwner);
        QVERIFY(leftovers(m_dir->path()).isEmpty());
    }

    // The case from the review: "Replace" with the disk filling up halfway
    // through the copy. The old file must stay intact and the temporary
    // disappear.
    void diskFullKeepsOldFile()
    {
        write(path("a/big.bin"), QByteArray(3 << 20, 'n'));
        write(path("b/big.bin"), "old");
        // Above 1 MB writes fail (EFBIG), as with a full disk.
        rlimit old {};
        getrlimit(RLIMIT_FSIZE, &old);
        rlimit small = old;
        small.rlim_cur = 1 << 20;
        signal(SIGXFSZ, SIG_IGN);
        QCOMPARE(setrlimit(RLIMIT_FSIZE, &small), 0);
        const QString error = transfer({ path("a/big.bin") }, path("b"), 1);
        setrlimit(RLIMIT_FSIZE, &old);

        QVERIFY2(!error.isEmpty(), "the copy should have failed");
        QCOMPARE(read(path("b/big.bin")), QByteArray("old"));
        QVERIFY(leftovers(m_dir->path()).isEmpty());
    }

    // A new folder that can't be copied entirely: no half tree in the
    // destination.
    void failedFolderLeavesNothing()
    {
        write(path("a/folder/small.txt"), "ok");
        write(path("a/folder/sub/big.bin"), QByteArray(3 << 20, 'g'));
        QDir().mkpath(path("b"));
        rlimit old {};
        getrlimit(RLIMIT_FSIZE, &old);
        rlimit small = old;
        small.rlim_cur = 1 << 20;
        signal(SIGXFSZ, SIG_IGN);
        QCOMPARE(setrlimit(RLIMIT_FSIZE, &small), 0);
        const QString error = transfer({ path("a/folder") }, path("b"), 1);
        setrlimit(RLIMIT_FSIZE, &old);

        QVERIFY(!error.isEmpty());
        QVERIFY(!QFileInfo::exists(path("b/folder")));
        QVERIFY(leftovers(m_dir->path()).isEmpty());
    }

    void ejectPendingRefusesNewTransfer()
    {
        write(path("source/file.bin"), "copy me");
        QDir().mkpath(path("target"));
        m_ops->setEjectGuard([](const QStringList&, const QString&) { return true; });
        QSignalSpy failed(m_ops, &FileOps::failed);
        QVERIFY(!m_ops->drop({ QUrl::fromLocalFile(path("source/file.bin")).toString() }, path("target"), 1));
        QCOMPARE(failed.size(), 1);
        QCOMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(!QFileInfo::exists(path("target/file.bin")));
    }

    void parseFileMounts()
    {
        const auto table = path("mounts");
        write(table,
            "tmpfs /dev/shm tmpfs rw 0 0\n"
            "/dev/mapper/archive\\040disk /dev/shm/a\\040file\\011\\043\\134040 ext4 rw,bind 0 0\n"
            "/dev/other /dev/shm/next\\012line ext4 ro,bind 0 0\n");
        const auto mounts = vela::files::mountedDevices(table);
        QCOMPARE(mounts.size(), 3);
        QCOMPARE(mounts.value("/dev/shm"), QStringLiteral("tmpfs"));
        QCOMPARE(mounts.value("/dev/shm/a file\t#\\040"), QStringLiteral("/dev/mapper/archive disk"));
        QCOMPARE(mounts.value("/dev/shm/next\nline"), QStringLiteral("/dev/other"));
    }

    void transferIncludesFileMount()
    {
        using namespace vela::files;
        const auto file = path("source/mounted");
        const auto other = path("source/mounted-too");
        const auto link = path("alias");
        const auto target = path("target");
        write(file, "item");
        write(other, "another");
        QVERIFY(QDir().mkpath(target));
        QVERIFY(QFile::link(file, link));
        const QString device = path("mock-device");
        const QMultiMap<QString, QString> mounts { { QFileInfo(file).canonicalFilePath(), device } };

        QVERIFY(transferDevices({ file }, target, mounts).contains(device));
        QVERIFY(transferDevices({ path("source") }, target, mounts).contains(device));
        QVERIFY(!transferDevices({ other }, target, mounts).contains(device));
        QVERIFY(!transferDevices({ link }, target, mounts).contains(device));
        const auto fifo = path("pipe");
        QCOMPARE(::mkfifo(QFile::encodeName(fifo).constData(), 0600), 0);
        QVERIFY(!transferDevices({ fifo }, target, mounts).contains(device));
    }

    void detectsFilesystemsMountedBelowCopiedFolders()
    {
        const QStorageInfo outer(QStringLiteral("/"));
        if (!outer.isValid()) {
            QSKIP("Root filesystem not available");
        }
        for (const QStorageInfo& mount : QStorageInfo::mountedVolumes()) {
            if (!mount.isValid() || mount.device().isEmpty()
                || mount.rootPath() == QLatin1String("/")
                || mount.device() == outer.device()) {
                continue;
            }
            const QString device = QFile::decodeName(mount.device());
            QVERIFY2(FileOps::pathsOnDevice({ QStringLiteral("/") }, path("target"), device),
                "Recursive transfer of / must detect a nested mounted filesystem");
            return;
        }
        QSKIP("No second mounted filesystem available");
    }

    void desktopCompression()
    {
        using namespace vela::files;
        using namespace vela::files::removal;
        if (QStandardPaths::findExecutable(QStringLiteral("bsdtar")).isEmpty()) {
            QSKIP("bsdtar not available");
        }
        const auto location = path("Desktop");
        const auto source = location + "/-note.txt";
        write(source, "source");
        const auto keys = QStringList { entryKey(source) };
        TransferRequest request;
        for (auto format : { "zip", "7z", "tar" }) {
            const auto args = transferArguments(TransferAction::Compress, location, { source }, format, keys);
            QVERIFY(parseTransferArguments(args, &request));
            QCOMPARE(request.format, QString::fromLatin1(format));
            QCOMPARE(request.action, TransferAction::Compress);
            QCOMPARE(request.sourceKeys, keys);
            QCOMPARE(request.sources, QStringList { source });
            QVERIFY(!parseTransferArguments(args.mid(0, args.size() - 1), &request));
            auto wrong = args;
            wrong[2] = location + "/another";
            QVERIFY(!parseTransferArguments(wrong, &request));
        }
        QVERIFY(transferArguments(TransferAction::Compress, location, { source }, "zip", {}).isEmpty());
        QVERIFY(transferArguments(TransferAction::Compress, location, { source }, "other", keys).isEmpty());

        const auto previous = qgetenv("WAYLAND_DISPLAY");
        const auto restore = qScopeGuard([&] { qputenv("WAYLAND_DISPLAY", previous); });
        const QByteArray display = "archive-" + QFileInfo(m_dir->path()).fileName().toUtf8();
        qputenv("WAYLAND_DISPLAY", display);
        QLocalServer server;
        server.setSocketOptions(QLocalServer::UserAccessOption);
        QVERIFY(server.listen(QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation) + "/vela-shell-"
            + QString::fromUtf8(display) + ".sock"));
        const auto output = location + "/-note.tar";
        m_ops->compressFromDesktop(request.sources, request.format, request.sourceKeys);
        QCOMPARE(m_ops->activeJobCount(), 1);
        QVERIFY(!server.hasPendingConnections());
        QTRY_VERIFY(server.hasPendingConnections());
        auto* socket = server.nextPendingConnection();
        QTRY_VERIFY(socket->canReadLine());
        const auto message = socket->readLine();
        QVERIFY(message.startsWith("desktop-transfer-undo "));
        const auto object = QJsonDocument::fromJson(message.mid(sizeof("desktop-transfer-undo ") - 1)).object();
        QVERIFY(QFileInfo(output).size() > 0);
        QCOMPARE(object["selectKey"].toString(), entryKey(output));
        QCOMPARE(object["entries"].toObject().value(output).toString(), publication(output).undo);
        QVERIFY(QFile::rename(source, location + "/old"));
        write(source, "new");
        m_ops->compressFromDesktop(request.sources, request.format, request.sourceKeys);
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(!server.hasPendingConnections());
        QVERIFY(!QFileInfo::exists(location + "/-note (2).tar"));
    }

    void desktopUndoReportsCommittedConflictNames()
    {
        const QString original = path("in/note.txt");
        const QString destination = path("out");
        write(original, "new");
        write(destination + "/note.txt", "old");
        m_policy = QStringLiteral("keep");

        const QByteArray previousDisplay = qgetenv("WAYLAND_DISPLAY");
        const QByteArray display = "vela-files-test-" + QFileInfo(m_dir->path()).fileName().toUtf8();
        qputenv("WAYLAND_DISPLAY", display);
        const QString socketPath = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation)
            + QStringLiteral("/vela-shell-") + QString::fromUtf8(display) + QStringLiteral(".sock");
        QLocalServer server;
        server.setSocketOptions(QLocalServer::UserAccessOption);
        const bool listening = server.listen(socketPath);
        // Restore the surrounding test environment even on setup failure.
        if (!listening) {
            qputenv("WAYLAND_DISPLAY", previousDisplay);
            QFAIL("Cannot listen for desktop Undo events");
        }

        m_ops->dropFromDesktop({ QUrl::fromLocalFile(original).toString() }, destination, 1);
        const bool received = QTest::qWaitFor([&] { return server.hasPendingConnections(); }, 30000);
        QByteArray message;
        if (received) {
            QLocalSocket* peer = server.nextPendingConnection();
            const bool ready = QTest::qWaitFor([&] { return peer->canReadLine(); }, 3000);
            if (ready) {
                message = peer->readLine().trimmed();
            }
            peer->deleteLater();
        }
        server.close();
        qputenv("WAYLAND_DISPLAY", previousDisplay);
        QVERIFY2(received, "a desktop transfer must send its Undo step to the shell");
        QVERIFY(message.startsWith("desktop-transfer-undo "));
        const auto document = QJsonDocument::fromJson(message.mid(sizeof("desktop-transfer-undo ") - 1));
        QVERIFY(document.isObject());
        QCOMPARE(document.object().value(QStringLiteral("created")).toArray().at(0).toString(),
            path("out/note (2).txt"));
        QCOMPARE(read(path("out/note.txt")), QByteArray("old"));
        QCOMPARE(read(path("out/note (2).txt")), QByteArray("new"));
    }

    void interprocessEjectLock()
    {
        // A separate Explorer must not eject a filesystem being copied to.
        const QString device = QStringLiteral("/dev/vela-test-") + QFileInfo(m_dir->path()).fileName();
        QProcess child;
        child.start(QCoreApplication::applicationFilePath(),
            { QStringLiteral("--transfer-lock-child"), device });
        QVERIFY(child.waitForStarted());
        QVERIFY2(child.waitForReadyRead(5000), child.readAllStandardError().constData());
        QCOMPARE(child.readAllStandardOutput(), QByteArray("lock-ready\n"));

        vela::files::DeviceLocks eject;
        QVERIFY(!eject.acquire({ device }, vela::files::DeviceLocks::Mode::Exclusive));
        // An exclusive eject lock also prevents new transfers, until release.
        child.write("x");
        QVERIFY(child.waitForBytesWritten(5000));
        QVERIFY(child.waitForFinished(5000));
        QCOMPARE(child.exitCode(), 0);
        QVERIFY(eject.acquire({ device }, vela::files::DeviceLocks::Mode::Exclusive));
        vela::files::DeviceLocks transfer;
        QVERIFY(!transfer.acquire({ device }, vela::files::DeviceLocks::Mode::Shared));
        eject.release();
        QVERIFY(transfer.acquire({ device }, vela::files::DeviceLocks::Mode::Shared));
    }

    void sameDeviceMoveAvoidsRecursiveEstimate()
    {
        const QString source = path("from/tree");
        for (int i = 0; i < 200; ++i) {
            write(source + QStringLiteral("/file-%1").arg(i), "content");
        }
        QVERIFY(QDir().mkpath(path("to")));
        QCOMPARE(transfer({ source }, path("to"), 2), QString());
        const QVariantList jobs = m_ops->jobs();
        const QVariantMap job = jobs.constLast().toMap();
        // A rename is one unit regardless of the number of descendants.
        QCOMPARE(job.value(QStringLiteral("total")).toDouble(), 1.0);
        QCOMPARE(job.value(QStringLiteral("done")).toDouble(), 1.0);
        QVERIFY(QFileInfo::exists(path("to/tree/file-199")));
    }

    void recursiveTransferWorkCountsDirectoriesAndLinks()
    {
        write(path("tree/file.bin"), QByteArray(7, 'a'));
        QDir().mkpath(path("tree/empty/child/grandchild"));
        QVERIFY(QFile::link(QStringLiteral("file.bin"), path("tree/link")));
        // Four directories (including the root), one link, seven bytes.
        QCOMPARE(transferWorkUnits(path("tree")), qint64(12));
        QCOMPARE(transferWorkUnits(path("tree/link")), qint64(1));
        QDir().mkpath(path("out"));
        QCOMPARE(transfer({ path("tree") }, path("out"), 1), QString());
        QCOMPARE(read(path("out/tree/file.bin")), QByteArray(7, 'a'));
    }

    void copyFolderTree()
    {
        write(path("a/project/one.txt"), "1");
        write(path("a/project/sub/two.txt"), "2");
        QVERIFY(QFile::link(QStringLiteral("one.txt"), path("a/project/link")));
        QDir().mkpath(path("b"));
        QCOMPARE(transfer({ path("a/project") }, path("b"), 1), QString());
        QCOMPARE(read(path("b/project/one.txt")), QByteArray("1"));
        QCOMPARE(read(path("b/project/sub/two.txt")), QByteArray("2"));
        QCOMPARE(QFileInfo(path("b/project/link")).symLinkTarget(), path("b/project/one.txt"));
        QVERIFY(leftovers(m_dir->path()).isEmpty());
    }

    void changedMergeDirectory_data() { fileReplacesFolder_data(); }

    void changedMergeDirectory()
    {
        QFETCH(int, action);
        write(path("a/tree/sub/new"), "source");
        write(path("b/tree/sub/keep"), "original");
        write(path("other/keep"), "other");
        // Change the nested directory after the scan and approval check,
        // just before the worker records the inode used for child writes.
        fault.oldLookup = QFile::encodeName(path("b/tree/sub"));
        fault.lookupCountdown = 3;
        fault.substituteDirectory = QFile::encodeName(path("other"));
        QSignalSpy created(m_ops, &FileOps::created);
        const auto error = transfer({ path("a/tree") }, path("b"), action);
        QVERIFY(fault.inserted);
        QVERIFY(!error.isEmpty());
        QCOMPARE(read(path("a/tree/sub/new")), "source");
        QCOMPARE(read(path("other/keep")), "original");
        QCOMPARE(read(path("b/tree/sub/keep")), "other");
        QVERIFY(!QFileInfo::exists(path("b/tree/sub/new")));
        QCOMPARE(created.count(), 0);
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void copyCannotReplaceItsSource_data()
    {
        QTest::addColumn<QString>("relative");
        QTest::newRow("parent alias") << QStringLiteral("a/note");
        QTest::newRow("containing folder") << QStringLiteral("a/note/note");
        QTest::newRow("ancestor") << QStringLiteral("a/note/sub/note");
    }

    void copyCannotReplaceItsSource()
    {
        QFETCH(QString, relative);
        const auto source = path(relative);
        write(source, "keep");
        QVERIFY(QFile::link(path("a"), path("alias")));
        const auto file = QFile::encodeName(source);
        struct stat before { };
        QCOMPARE(::lstat(file.constData(), &before), 0);
        QSignalSpy created(m_ops, &FileOps::created);
        const auto error = transfer({ source }, path("alias"), 1);
        struct stat after { };
        QCOMPARE(::lstat(file.constData(), &after), 0);
        QCOMPARE(after.st_ino, before.st_ino);
        QCOMPARE(read(source), "keep");
        QVERIFY(!error.isEmpty());
        QCOMPARE(created.count(), 0);
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void copyCannotReplaceAnotherSource_data()
    {
        QTest::addColumn<QString>("input");
        QTest::addColumn<QString>("other");
        QTest::newRow("containing folder") << QStringLiteral("a/note") << QStringLiteral("b/note/sub/keep");
        QTest::newRow("missing identity") << QStringLiteral("a/note") << QStringLiteral("b/note/sub/keep\ufffd");
        QTest::newRow("merge") << QStringLiteral("a/note/keep") << QStringLiteral("b/note/keep");
        QTest::newRow("nested merge") << QStringLiteral("a/note/sub/keep") << QStringLiteral("b/note/sub/keep");
    }

    void copyCannotReplaceAnotherSource()
    {
        QFETCH(QString, input);
        QFETCH(QString, other);
        write(path(input), "new");
        write(path(other), "original");
        const auto error = transfer({ path("a/note"), path(other) }, path("b"), 1);
        QVERIFY(!error.isEmpty());
        QCOMPARE(read(path(input)), "new");
        QCOMPARE(read(path(other)), "original");
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void copyCannotReplaceInsideSelectedDirectory()
    {
        write(path("a/note"), "new");
        write(path("b/sub/note"), "original");
        QVERIFY(QFile::link(path("b/sub"), path("alias")));
        const auto error = transfer({ path("a/note"), path("b") }, path("alias"), 1);
        QVERIFY(!error.isEmpty());
        QCOMPARE(read(path("a/note")), "new");
        QCOMPARE(read(path("b/sub/note")), "original");
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void copyOverDistinctHardLink()
    {
        write(path("a/note"), "keep");
        QVERIFY(QDir().mkpath(path("b")));
        QCOMPARE(
            ::link(QFile::encodeName(path("a/note")).constData(), QFile::encodeName(path("b/note")).constData()), 0);
        QCOMPARE(transfer({ path("a/note") }, path("b"), 1), QString());
        QCOMPARE(read(path("a/note")), "keep");
        QCOMPARE(read(path("b/note")), "keep");
    }

    void mergeIntoSelfViaAlias_data() { fileReplacesFolder_data(); }

    void mergeIntoSelfViaAlias()
    {
        QFETCH(int, action);
        QVERIFY(QDir().mkpath(path("a/tree")));
        QVERIFY(QFile::link(QStringLiteral("missing"), path("a/tree/link")));
        QVERIFY(QFile::link(path("a"), path("alias")));
        const auto link = QFile::encodeName(path("a/tree/link"));
        struct stat before { };
        QCOMPARE(::lstat(link.constData(), &before), 0);
        QSignalSpy created(m_ops, &FileOps::created);
        QVERIFY(!transfer({ path("a/tree") }, path("alias"), action).isEmpty());
        struct stat after { };
        QCOMPARE(::lstat(link.constData(), &after), 0);
        QCOMPARE(after.st_ino, before.st_ino);
        QCOMPARE(created.count(), 0);
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void mergeExistingHardLinkedSymlink_data() { mergeExistingHardLink_data(); }

    void mergeExistingHardLinkedSymlink()
    {
        QFETCH(bool, syncError);
        QVERIFY(QDir().mkpath(path("a/tree")));
        QVERIFY(QDir().mkpath(path("b/tree")));
        const auto source = QFile::encodeName(path("a/tree/link"));
        const auto dest = QFile::encodeName(path("b/tree/link"));
        QCOMPARE(::symlink("../missing", source.constData()), 0);
        QCOMPARE(::link(source.constData(), dest.constData()), 0);
        struct stat before { };
        QCOMPARE(::lstat(dest.constData(), &before), 0);
        fault.failSync = syncError ? 1 : 0;
        const auto error = transfer({ path("a/tree") }, path("b"), 2);
        QCOMPARE(!error.isEmpty(), syncError);
        struct stat after { };
        QCOMPARE(::lstat(dest.constData(), &after), 0);
        QCOMPARE(after.st_ino, before.st_ino);
        QCOMPARE(QFileInfo(path("b/tree/link")).readSymLink(), QStringLiteral("../missing"));
        QCOMPARE(QFileInfo(path("a/tree/link")).isSymLink(), syncError);
        QCOMPARE(QFileInfo::exists(path("a/tree")), syncError);
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void mergeHardLinkedTargets_data()
    {
        QTest::addColumn<int>("action");
        QTest::addColumn<bool>("edit");
        QTest::newRow("copy") << 1 << false;
        QTest::newRow("move") << 2 << false;
        QTest::newRow("edit-copy") << 1 << true;
        QTest::newRow("edit-move") << 2 << true;
    }

    void mergeHardLinkedTargets()
    {
        QFETCH(int, action);
        QFETCH(bool, edit);
        write(path("a/tree/a"), "first");
        write(path("a/tree/b"), "second");
        write(path("b/tree/a"), "before");
        const auto first = QFile::encodeName(path("b/tree/a"));
        const auto second = QFile::encodeName(path("b/tree/b"));
        QCOMPARE(::link(first.constData(), second.constData()), 0);
        if (edit) {
            fault.afterRename = [this, first, second](const char*, const char* to, unsigned) {
                if (first == to) {
                    fault.inserted = editKeepingMtime(second);
                }
            };
        }
        const auto error = transfer({ path("a/tree") }, path("b"), action);
        QCOMPARE(fault.inserted, edit);
        QCOMPARE(!error.isEmpty(), edit);
        QCOMPARE(read(path("b/tree/a")), "first");
        QCOMPARE(read(path("b/tree/b")), edit ? "edited" : "second");
        QCOMPARE(QFileInfo::exists(path("a/tree/b")), edit || action == 1);
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void mergeHardLinksAcrossFolders_data() { fileReplacesFolder_data(); }

    void mergeHardLinksAcrossFolders()
    {
        QFETCH(int, action);
        write(path("a/one/item"), "first");
        write(path("a/two/item"), "second");
        write(path("b/one/item"), "before");
        QVERIFY(QDir().mkpath(path("b/two")));
        QCOMPARE(::link(QFile::encodeName(path("b/one/item")).constData(),
                     QFile::encodeName(path("b/two/item")).constData()),
            0);
        QCOMPARE(transfer({ path("a/one"), path("a/two") }, path("b"), action), QString());
        QCOMPARE(read(path("b/one/item")), "first");
        QCOMPARE(read(path("b/two/item")), "second");
        QCOMPARE(QFileInfo::exists(path("a/two/item")), action == 1);
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void copyIntoDropFolder_data()
    {
        QTest::addColumn<bool>("folder");
        QTest::addColumn<bool>("fileFirst");
        QTest::addColumn<bool>("syncError");
        QTest::newRow("link-first") << false << false << false;
        QTest::newRow("file-link") << false << true << false;
        QTest::newRow("folder-first") << true << false << false;
        QTest::newRow("file-folder") << true << true << false;
        QTest::newRow("link-sync-error") << false << false << true;
        QTest::newRow("folder-sync-error") << true << false << true;
    }

    void copyIntoDropFolder()
    {
        QFETCH(bool, folder);
        QFETCH(bool, fileFirst);
        QFETCH(bool, syncError);
        if (::geteuid() == 0) {
            QSKIP("Root can read a write-only directory");
        }
        write(path("a/plain"), "plain");
        if (folder) {
            write(path("a/item/child"), "source");
        } else {
            QVERIFY(QFile::link(QStringLiteral("plain"), path("a/item")));
        }
        QVERIFY(QDir().mkpath(path("b")));
        if (!fileFirst) {
            const auto directory = QFile::encodeName(path("b"));
            const int fd = ::open(directory.constData(), O_TMPFILE | O_WRONLY | O_EXCL | O_CLOEXEC, 0600);
            if (fd < 0 && (errno == EOPNOTSUPP || errno == EISDIR || errno == EINVAL)) {
                QSKIP("The destination filesystem does not support O_TMPFILE");
            }
            QVERIFY(fd >= 0);
            ::close(fd);
        }
        QVERIFY(QFile::setPermissions(path("b"), QFile::WriteOwner | QFile::ExeOwner));
        QStringList sources { path("a/item"), path("a/plain") };
        if (fileFirst) {
            sources.swapItemsAt(0, 1);
        }
        fault.failSync = syncError ? 1 : 0;
        const auto error = transfer(sources, path("b"), 1);
        QVERIFY(QFile::setPermissions(path("b"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        QCOMPARE(!error.isEmpty(), syncError);
        QCOMPARE(fault.syncs, syncError ? 1 : 0);
        QCOMPARE(read(path("b/plain")), "plain");
        if (folder) {
            QCOMPARE(read(path("b/item/child")), "source");
        } else {
            QCOMPARE(QFileInfo(path("b/item")).readSymLink(), QStringLiteral("plain"));
        }
        QVERIFY(leftovers(path("b")).isEmpty());
    }

    void changedBeforeStagingRecord_data()
    {
        QTest::addColumn<bool>("folder");
        QTest::addColumn<int>("action");
        QTest::newRow("file-copy") << false << 1;
        QTest::newRow("tree-copy") << true << 1;
        QTest::newRow("file-move") << false << 2;
        QTest::newRow("tree-move") << true << 2;
    }

    void changedBeforeStagingRecord()
    {
        QFETCH(bool, folder);
        QFETCH(int, action);
        const auto source = path(folder ? "a/item/sub/child" : "a/item");
        const auto old = path(folder ? "b/item" : "b/item/keep");
        write(source, "source");
        write(old, "old");
        fault.afterRename = [this](const char*, const char* to, unsigned flags) {
            if (flags != RENAME_EXCHANGE && QByteArrayView(to).contains(".vela-copy-") && !fault.inserted) {
                fault.inserted = editKeepingMtime(to);
            }
        };
        const auto error = transfer({ path("a/item") }, path("b"), action);
        QVERIFY(fault.inserted);
        const auto retained = leftovers(path("b"));
        QCOMPARE(retained.size(), 1);
        QVERIFY(error.contains(retained.first()));
        QCOMPARE(read(source), "source");
        if (action == 1) {
            QCOMPARE(read(old), "old");
            QCOMPARE(read(retained.first() + (folder ? "/sub/child" : "")), "edited");
        } else {
            QCOMPARE(read(retained.first() + (folder ? "" : "/keep")), "old");
        }
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void mergeFolders()
    {
        QSignalSpy created(m_ops, &FileOps::created);
        fault.afterRename = [](const char*, const char*, unsigned) { QTest::qSleep(12); };
        write(path("a/photo/new.jpg"), "new");
        write(path("a/photo/common.jpg"), "updated");
        write(path("b/photo/old.jpg"), "old");
        write(path("b/photo/common.jpg"), "original");
        QCOMPARE(transfer({ path("a/photo") }, path("b"), 1), QString());
        QCOMPARE(read(path("b/photo/new.jpg")), QByteArray("new"));
        QCOMPARE(read(path("b/photo/old.jpg")), QByteArray("old"));
        QCOMPARE(read(path("b/photo/common.jpg")), QByteArray("updated"));
        QCOMPARE(created.size(), 1);
        QCOMPARE(created.first().at(3).toString(), vela::files::removal::entryKey(path("b/photo")));
        QVERIFY(leftovers(m_dir->path()).isEmpty());
    }

    void partialMergeArrival_data()
    {
        QTest::addColumn<bool>("existing");
        QTest::newRow("created") << false;
        QTest::newRow("existing") << true;
    }

    void partialMergeArrival()
    {
        QFETCH(bool, existing);
        QVERIFY(QDir().mkpath(path("a/item/sub")));
        QVERIFY(QDir().mkpath(path(existing ? "b/item/sub" : "b/item")));
        QCOMPARE(::mkfifo(QFile::encodeName(path("a/item/sub/pipe")).constData(), 0600), 0);
        QSignalSpy created(m_ops, &FileOps::created);
        QVERIFY(!transfer({ path("a/item") }, path("b"), 1).isEmpty());
        QVERIFY(QFileInfo(path("b/item/sub")).isDir());
        QCOMPARE(created.count(), existing ? 0 : 1);
        if (!existing) {
            QCOMPARE(created.first().first().toString(), path("b/item"));
        }
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void unreadableSourceTree_data() { fileReplacesFolder_data(); }

    void unreadableSourceTree()
    {
        QFETCH(int, action);
        if (::geteuid() == 0) {
            QSKIP("Root can enumerate a mode-000 directory");
        }
        write(path("a/item/sub/child"), "source");
        write(path("b/item"), "old");
        QVERIFY(QFile::setPermissions(path("a/item/sub"), {}));
        QSignalSpy created(m_ops, &FileOps::created);
        const auto error = transfer({ path("a/item") }, path("b"), action);
        QVERIFY(QFile::setPermissions(path("a/item/sub"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        QCOMPARE(read(path("a/item/sub/child")), "source");
        QCOMPARE(read(path("b/item")), "old");
        QVERIFY(!error.isEmpty());
        QCOMPARE(created.count(), 0);
        QVERIFY(m_ops->undoText().isEmpty());
        QVERIFY(leftovers(path("b")).isEmpty());
    }

    void redirectedMerge_data() { fileReplacesFolder_data(); }

    void redirectedMerge()
    {
        QFETCH(int, action);
        write(path("a/item/a"), "first");
        write(path("a/item/z"), "second");
        write(path("b/item/keep"), "existing");
        QVERIFY(QDir().mkpath(path("other")));
        const auto dest = QFile::encodeName(path("b/item"));
        const auto other = QFile::encodeName(path("other"));
        fault.afterRename = [this, dest, other](const char*, const char* to, unsigned) {
            if (dest + "/a" == to) {
                fault.inserted = __real_rename(dest.constData(), (dest + ".old").constData()) == 0
                    && ::symlink(other.constData(), dest.constData()) == 0;
            }
        };
        const auto error = transfer({ path("a/item") }, path("b"), action);
        QVERIFY(fault.inserted);
        QVERIFY(!QFileInfo::exists(path("other/z")));
        QCOMPARE(read(path("b/item.old/keep")), "existing");
        QCOMPARE(read(path("a/item/z")), "second");
        QVERIFY(!error.isEmpty());
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void claimedTemporary_data()
    {
        QTest::addColumn<QString>("phase");
        for (const char* phase : { "publish", "failure", "edit", "stage", "link", "link-lookup" }) {
            QTest::newRow(phase) << QString::fromLatin1(phase);
        }
    }

    void claimedTemporary()
    {
        QFETCH(QString, phase);
        const bool link = phase.startsWith("link");
        const bool stage = phase == "stage" || link;
        const QString old = path(stage ? "b/item/keep" : "b/item");
        write(old, "old");
        if (link) {
            write(path("a/target"), "source");
            QVERIFY(QFile::link(QStringLiteral("target"), path("a/item")));
        } else {
            write(path("a/item"), "source");
        }
        if (phase == "link-lookup") {
            write(path("b/substitute"), "concurrent");
            fault.substitutePath = QFile::encodeName(path("b/substitute"));
        } else if (stage) {
            fault.claimStage = true;
        } else {
            fault.beforeDataSync = [this, phase](int fd) {
                const auto name = QFile::encodeName(QFileInfo("/proc/self/fd/" + QString::number(fd)).symLinkTarget());
                if (phase == "edit") {
                    fault.inserted = editKeepingMtime(name);
                    return __real_fdatasync(fd);
                }
                fault.inserted = !name.isEmpty() && __real_rename(name.constData(), (name + ".saved").constData()) == 0
                    && createConcurrentFile(name);
                if (phase == "failure") {
                    errno = EIO;
                    return -1;
                }
                return __real_fdatasync(fd);
            };
        }
        QSignalSpy created(m_ops, &FileOps::created);
        const auto error = transfer({ path("a/item") }, path("b"), 1);
        QVERIFY(fault.inserted);
        if (phase == "link-lookup") {
            QCOMPARE(QFileInfo(path("b/substitute")).readSymLink(), QStringLiteral("target"));
        }
        QCOMPARE(read(old), "old");
        bool retained = false;
        const auto remaining = leftovers(path("b"));
        for (const auto& file : remaining) {
            if (read(file) == (phase == "edit" ? "edited" : "concurrent")) {
                QVERIFY(error.contains(file));
                retained = true;
            }
        }
        QVERIFY(retained);
        QVERIFY(!error.isEmpty());
        QCOMPARE(created.count(), 0);
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void stagedLinkTarget_data()
    {
        QTest::addColumn<int>("action");
        QTest::addColumn<bool>("substitute");
        QTest::newRow("copy") << 1 << true;
        QTest::newRow("move") << 2 << true;
        QTest::newRow("dangling") << 1 << false;
    }

    void stagedLinkTarget()
    {
        QFETCH(int, action);
        QFETCH(bool, substitute);
        write(path("b/item/keep"), "old");
        // The relative link becomes dangling in b. Its bytes must not change.
        write(path("a/target"), "source");
        QVERIFY(QFile::link(QStringLiteral("target"), path("a/item")));
        if (substitute) {
            QVERIFY(QFile::link(QStringLiteral("otherX"), path("b/substitute")));
            fault.substitutePath = QFile::encodeName(path("b/substitute"));
        }
        const auto error = transfer({ path("a/item") }, path("b"), action);
        QCOMPARE(fault.inserted, substitute);
        const auto retained = leftovers(path("b"));
        if (substitute) {
            QCOMPARE(QFileInfo(path("b/substitute")).readSymLink(), QStringLiteral("target"));
            QCOMPARE(read(path("b/item/keep")), "old");
            QCOMPARE(retained.size(), 1);
            QCOMPARE(QFileInfo(retained.first()).readSymLink(), QStringLiteral("otherX"));
            QVERIFY(error.contains(retained.first()));
            QVERIFY(m_ops->undoText().isEmpty());
        } else {
            QCOMPARE(error, QString());
            QCOMPARE(QFileInfo(path("b/item")).readSymLink(), QStringLiteral("target"));
            QVERIFY(retained.isEmpty());
        }
        QCOMPARE(QFileInfo(path("a/item")).readSymLink(), QStringLiteral("target"));
    }

    void restrictedStagedFile()
    {
        write(path("a/item"), "source");
        write(path("b/item/keep"), "old");
        // Deny reopening for read while keeping the fixture private.
        fault.afterRename = [this](const char*, const char* to, unsigned flags) {
            if (flags != RENAME_EXCHANGE && QByteArrayView(to).contains(".vela-copy-")) {
                fault.inserted = ::chmod(to, 0200) == 0;
            }
        };
        const auto error = transfer({ path("a/item") }, path("b"), 1);
        QVERIFY(fault.inserted);
        QCOMPARE(error, QString());
        struct stat st { };
        QFile item(path("b/item"));
        QVERIFY(item.open(QIODevice::WriteOnly | QIODevice::ExistingOnly | QIODevice::Append));
        QCOMPARE(::fstat(item.handle(), &st), 0);
        QCOMPARE(st.st_mode & 0777, 0200);
        QCOMPARE(::fchmod(item.handle(), 0600), 0);
        item.close();
        QCOMPARE(read(path("b/item")), "source");
        QVERIFY(leftovers(path("b")).isEmpty());
    }

    void cancelStagingVerification()
    {
        write(path("a/item"), "source");
        write(path("b/item/keep"), "old");
        fault.gate = std::make_unique<SyncGate>();
        fault.afterRename = [this](const char*, const char*, unsigned flags) {
            if (flags != RENAME_EXCHANGE) {
                fault.gate->waiting.release();
                fault.inserted = fault.gate->resume.tryAcquire(1, 10000);
            }
        };
        m_ops->drop({ QUrl::fromLocalFile(path("a/item")).toString() }, path("b"), 1);
        QVERIFY(QTest::qWaitFor([this] { return fault.gate->waiting.tryAcquire(); }, 5000));
        m_ops->cancelJob(m_ops->jobs().constLast().toMap().value("id").toInt());
        fault.gate->resume.release(2);
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(fault.inserted);
        QCOMPARE(read(path("b/item/keep")), "old");
        const auto retained = leftovers(path("b"));
        QCOMPARE(retained.size(), 1);
        const auto error = m_ops->jobs().constLast().toMap().value("error").toString();
        QVERIFY(error.startsWith(QCoreApplication::translate("Files", "Canceled")));
        QVERIFY(error.contains(retained.first()));
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void cancelBeforePublication()
    {
        write(path("a/item"), "source");
        write(path("b/item"), "old");
        fault.gate = std::make_unique<SyncGate>();
        fault.beforeDataSync = [this](int fd) {
            fault.gate->waiting.release();
            fault.inserted = fault.gate->resume.tryAcquire(1, 10000);
            return __real_fdatasync(fd);
        };
        QSignalSpy created(m_ops, &FileOps::created);
        m_ops->drop({ QUrl::fromLocalFile(path("a/item")).toString() }, path("b"), 1);
        QVERIFY(QTest::qWaitFor([this] { return fault.gate->waiting.tryAcquire(); }, 5000));
        m_ops->cancelJob(m_ops->jobs().constLast().toMap().value("id").toInt());
        fault.gate->resume.release(2);
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(fault.inserted);
        QCOMPARE(read(path("b/item")), "old");
        QCOMPARE(created.count(), 0);
        QVERIFY(leftovers(path("b")).isEmpty());
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void moveOntoOwnHardLink()
    {
        write(path("a/item"), "source");
        QVERIFY(QDir().mkpath(path("b")));
        QCOMPARE(
            ::link(QFile::encodeName(path("a/item")).constData(), QFile::encodeName(path("b/item")).constData()), 0);
        QSignalSpy created(m_ops, &FileOps::created);
        const QString error = transfer({ path("a/item") }, path("b"), 2);
        QVERIFY(error.contains(path("b/item")));
        QCOMPARE(read(path("a/item")), "source");
        QCOMPARE(read(path("b/item")), "source");
        QCOMPARE(created.count(), 0);
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void mergeIntoSameDeviceMount()
    {
        write(path("a/tree/item"), "source");
        write(path("b/tree/keep"), "original");
        fault.bindMount = QFile::encodeName(path("b/tree"));
        QCOMPARE(transfer({ path("a/tree") }, path("b"), 2), QString());
        QCOMPARE(read(path("b/tree/item")), "source");
        QCOMPARE(read(path("b/tree/keep")), "original");
        QVERIFY(!QFileInfo::exists(path("a/tree")));
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void nestedDeviceInReplacedFolder_data()
    {
        QTest::addColumn<bool>("bind");
        QTest::newRow("device") << false;
        QTest::newRow("bind") << true;
    }

    void nestedDeviceInReplacedFolder()
    {
        QFETCH(bool, bind);
        write(path("a/item"), "source");
        write(path("b/item/mounted/keep"), "original");
        if (bind) {
            fault.bindMount = QFile::encodeName(path("b/item/mounted"));
        } else {
            fault.nestedDevice = "/mounted";
        }
        QSignalSpy created(m_ops, &FileOps::created);
        const QString error = transfer({ path("a/item") }, path("b"), 2);
        QVERIFY(!error.isEmpty());
        QCOMPARE(created.count(), 0);
        QCOMPARE(read(path("a/item")), "source");
        QCOMPARE(read(path("b/item/mounted/keep")), "original");
        QVERIFY(leftovers(path("b")).isEmpty());
    }

    void unreadableReplacement_data()
    {
        QTest::addColumn<bool>("folder");
        QTest::newRow("repeated-links") << true;
        QTest::newRow("regular-file") << false;
    }

    void unreadableReplacement()
    {
        if (::geteuid() == 0) {
            QSKIP("Root can read mode-000 files");
        }
        QFETCH(bool, folder);
        const auto old = path(folder ? "b/item/a" : "b/item");
        const auto source = path(folder ? "a/item" : "a/item/new");
        write(source, "source");
        write(old, "old");
        if (folder) {
            QCOMPARE(::link(QFile::encodeName(old).constData(), QFile::encodeName(path("b/item/z")).constData()), 0);
        }
        QVERIFY(QFile::setPermissions(old, {}));
        QSignalSpy created(m_ops, &FileOps::created);
        const QString error = transfer({ path("a/item") }, path("b"), 2);
        QCOMPARE(created.count(), 0);
        QVERIFY(!error.isEmpty());
        QVERIFY(QFile::setPermissions(old, QFile::ReadOwner | QFile::WriteOwner));
        QCOMPARE(read(old), "old");
        QCOMPARE(read(source), "source");
        QVERIFY(leftovers(path("b")).isEmpty());
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void replacedBeforeStagingLookup_data()
    {
        QTest::addColumn<bool>("symlink");
        QTest::newRow("file") << false;
        QTest::newRow("symlink") << true;
    }

    void replacedBeforeStagingLookup()
    {
        QFETCH(bool, symlink);
        write(path("b/item/inside"), "old");
        if (symlink) {
            write(path("a/target"), "source");
            QVERIFY(QFile::link(QStringLiteral("target"), path("a/item")));
        } else {
            write(path("a/item"), "source");
        }
        fault.afterRename = [this, saved = QFile::encodeName(path("b/saved"))](
                                const char*, const char* to, unsigned flags) {
            if (flags != RENAME_EXCHANGE && !fault.inserted) {
                fault.inserted = __real_rename(to, saved.constData()) == 0 && createConcurrentFile(to);
            }
        };
        QSignalSpy created(m_ops, &FileOps::created);
        const auto error = transfer({ path("a/item") }, path("b"), 1);
        QVERIFY(fault.inserted);
        QCOMPARE(created.count(), 0);
        QCOMPARE(read(path("b/item/inside")), "old");
        const auto staged = leftovers(path("b"));
        QCOMPARE(staged.size(), 1);
        QVERIFY(error.contains(staged.first()));
        QCOMPARE(read(staged.first()), "concurrent");
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void missingStagedChild()
    {
        write(path("a/item/sub/child"), "source");
        write(path("b/item"), "old");
        fault.failSync = 1;
        fault.onSync = [dir = path("b")] {
            const auto staged = leftovers(dir);
            if (staged.size() != 1) {
                return false;
            }
            return QFile::remove(staged.first() + "/sub/child");
        };
        const auto error = transfer({ path("a/item") }, path("b"), 1);
        QVERIFY(fault.inserted);
        QVERIFY(!error.isEmpty());
        QVERIFY(!error.contains(".vela-copy-"));
        QVERIFY(leftovers(path("b")).isEmpty());
        QCOMPARE(read(path("b/item")), "old");
        QCOMPARE(read(path("a/item/sub/child")), "source");
    }

    void failedStagingPreservesNewChildren_data() { fileReplacesFolder_data(); }

    void failedStagingPreservesNewChildren()
    {
        QFETCH(int, action);
        write(path("a/item/sub/child"), "source");
        write(path("b/item"), "old");
        fault.failSync = 1;
        fault.onSync = [dir = path("b")] {
            const auto staged = leftovers(dir);
            return staged.size() == 1 && createConcurrentFile(QFile::encodeName(staged.first() + "/sub/new"));
        };
        QSignalSpy created(m_ops, &FileOps::created);
        const auto error = transfer({ path("a/item") }, path("b"), action);
        QVERIFY(fault.inserted);
        QCOMPARE(created.count(), 0);
        QCOMPARE(read(path("b/item")), "old");
        QCOMPARE(read(path("a/item/sub/child")), "source");
        const auto staged = leftovers(path("b"));
        QCOMPARE(staged.size(), 1);
        QVERIFY(error.contains(staged.first()));
        QCOMPARE(read(staged.first() + "/sub/new"), "concurrent");
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void replacedStagingName_data()
    {
        QTest::addColumn<int>("action");
        QTest::addColumn<bool>("failSync");
        QTest::newRow("move") << 2 << false;
        QTest::newRow("copy") << 1 << false;
        QTest::newRow("sync-error") << 2 << true;
    }

    void replacedStagingName()
    {
        QFETCH(int, action);
        QFETCH(bool, failSync);
        write(path("a/item"), "source");
        write(path("b/item/inside"), "old");
        fault.failSync = failSync ? 1 : 0;
        fault.onSync = [dir = path("b")] {
            const auto staged = leftovers(dir);
            if (staged.size() != 1) {
                return false;
            }
            const auto name = QFile::encodeName(staged.first());
            return __real_rename(name.constData(), QFile::encodeName(dir + "/saved").constData()) == 0
                && ::mkdir(name.constData(), 0700) == 0 && createConcurrentFile(name + "/unrelated");
        };
        QSignalSpy created(m_ops, &FileOps::created);
        const QString error = transfer({ path("a/item") }, path("b"), action);
        QVERIFY(fault.inserted);
        QCOMPARE(created.count(), 0);
        QCOMPARE(read(path("a/item")), "source");
        QCOMPARE(read(path("b/item/inside")), "old");
        const auto staged = leftovers(path("b"));
        QCOMPARE(staged.size(), 1);
        QCOMPARE(read(staged.first() + "/unrelated"), "concurrent");
        QVERIFY(error.contains(staged.first()));
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void changedDuringFolderCleanup_data()
    {
        QTest::addColumn<int>("action");
        QTest::addColumn<QString>("phase");
        for (const char* phase : { "scan", "digest", "between", "rmdir" }) {
            QTest::newRow(qPrintable(QStringLiteral("copy-") + phase)) << 1 << QString::fromLatin1(phase);
            QTest::newRow(qPrintable(QStringLiteral("move-") + phase)) << 2 << QString::fromLatin1(phase);
        }
    }

    void changedDuringFolderCleanup()
    {
        QFETCH(int, action);
        QFETCH(QString, phase);
        write(path("a/item"), "source");
        write(path("b/item/z"), "before");
        if (phase != "rmdir") {
            QCOMPARE(::link(QFile::encodeName(path("b/item/z")).constData(),
                         QFile::encodeName(path("b/item/a")).constData()),
                0);
        }
        const bool beforeRemoval = phase == "scan" || phase == "digest";
        fault.afterRename = [this, phase, beforeRemoval](const char* from, const char* to, unsigned flags) {
            if (flags != RENAME_EXCHANGE) {
                return;
            }
            if (beforeRemoval) {
                fault.oldLookup = QByteArray(from) + "/z";
                // Scan, pre-read lookup, then the check after reading the hard link.
                fault.lookupCountdown = phase == "scan" ? 1 : 3;
                fault.publishedChild = to;
            } else {
                fault.editDuringCleanup = to;
            }
        };
        const auto error = transfer({ path("a/item") }, path("b"), action);
        QVERIFY(fault.inserted);
        const auto retained = leftovers(path("b"));
        QCOMPARE(retained.size(), 1);
        QVERIFY(error.contains(retained.first()));
        QCOMPARE(QFileInfo::exists(retained.first() + "/z"), beforeRemoval);
        if (phase != "rmdir") {
            QCOMPARE(read(retained.first() + "/a"), "before");
        }
        QCOMPARE(read(path("b/item")), "edited");
        QCOMPARE(read(path("a/item")), "source");
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void changedWhileCheckingOldFile_data() { fileReplacesFolder_data(); }

    void changedWhileCheckingOldFile()
    {
        QFETCH(int, action);
        write(path("a/item/sub/child"), "source");
        write(path("b/item"), "before");
        fault.afterRename = [this](const char* from, const char* to, unsigned flags) {
            if (flags == RENAME_EXCHANGE) {
                fault.publishedChild = QByteArray(to) + "/sub/child";
                // Change a child as the worker starts checking the old
                // file after sync, before it reads that file's bytes.
                fault.onSync = [this, old = QByteArray(from)] {
                    fault.oldLookup = old;
                    return false;
                };
            }
        };
        const auto error = transfer({ path("a/item") }, path("b"), action);
        QVERIFY(fault.inserted);
        const auto staged = leftovers(path("b"));
        QCOMPARE(staged.size(), 1);
        QVERIFY(error.contains(staged.first()));
        QCOMPARE(read(staged.first()), "before");
        QCOMPARE(read(path("b/item/sub/child")), "edited");
        QCOMPARE(read(path("a/item/sub/child")), "source");
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void redirectedCleanupParent_data()
    {
        QTest::addColumn<QString>("phase");
        for (const auto* phase : { "old", "staged", "source", "destination" }) {
            QTest::newRow(phase) << QString::fromLatin1(phase);
        }
    }

    void redirectedCleanupParent()
    {
        QFETCH(QString, phase);
        const auto source = path("a/item");
        const auto dest = path("b/item");
        const auto tree = phase == "old" ? dest : source;
        write(tree + "/sub/one", "one");
        write(tree + "/sub/two", "two");
        if (phase == "old") {
            write(source, "new");
        } else if (phase == "staged") {
            write(dest, "old");
            fault.failSync = 1;
        } else {
            QVERIFY(QDir().mkpath(path("b")));
            fault.crossDeviceSource = QFile::encodeName(source);
        }
        // The link points to itself until the exchange puts the directory at its target.
        const auto saved = path("saved");
        const auto encoded = QFile::encodeName(saved);
        QCOMPARE(::symlink(encoded.constData(), encoded.constData()), 0);
        fault.cleanup = std::make_unique<SyncGate>();
        m_ops->drop({ QUrl::fromLocalFile(source).toString() }, path("b"), 2);
        QVERIFY(QTest::qWaitFor([this] { return fault.cleanup->waiting.tryAcquire(); }, 5000));
        const auto staged = leftovers(path("b"));
        const auto root = phase == "source" ? source : phase == "destination" ? dest : staged.value(0);
        const bool changed = !root.isEmpty()
            && __real_renameat2(AT_FDCWD, encoded.constData(), AT_FDCWD, QFile::encodeName(root + "/sub").constData(),
                   RENAME_EXCHANGE)
                == 0;
        fault.cleanup->resume.release();
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(changed);
        QVERIFY(fault.inserted);
        QVERIFY(!m_ops->jobs().constLast().toMap().value("error").toString().isEmpty());
        // The second name must survive even though it still resolves to
        // exactly the same inode through the new symlink.
        const auto kept = phase == "destination" ? source + "/sub" : saved;
        QCOMPARE(QDir(kept).entryList(QDir::Files).size(), 1);
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void swappedCleanupRoot_data() { fileReplacesFolder_data(); }

    void swappedCleanupRoot()
    {
        QFETCH(int, action);
        write(path("a/item"), "source");
        write(path("b/item/last"), "old");
        QVERIFY(QDir().mkpath(path("b/spare")));
        // After the last child is removed, an unrelated empty directory
        // has exactly the same inventory as the displaced folder.
        fault.cleanup = std::make_unique<SyncGate>();
        m_ops->drop({ QUrl::fromLocalFile(path("a/item")).toString() }, path("b"), action);
        QVERIFY(QTest::qWaitFor([this] { return fault.cleanup->waiting.tryAcquire(); }, 5000));
        const auto staged = leftovers(path("b"));
        const bool swapped = staged.size() == 1
            && __real_renameat2(AT_FDCWD, QFile::encodeName(path("b/spare")).constData(), AT_FDCWD,
                   QFile::encodeName(staged.first()).constData(), RENAME_EXCHANGE)
                == 0;
        fault.cleanup->resume.release();
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(swapped);
        QVERIFY(fault.inserted);
        QVERIFY(QFileInfo(staged.first()).isDir());
        QVERIFY(QFileInfo(path("b/spare")).isDir());
        const auto error = m_ops->jobs().constLast().toMap().value("error").toString();
        QVERIFY(!error.isEmpty());
        QVERIFY(!error.contains(staged.first()));
        QCOMPARE(read(path("a/item")), "source");
        QCOMPARE(read(path("b/item")), "source");
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void movedDuringExchangeSync_data()
    {
        QTest::addColumn<bool>("substitute");
        QTest::newRow("gone") << false;
        QTest::newRow("reclaimed") << true;
    }

    void movedDuringExchangeSync()
    {
        QFETCH(bool, substitute);
        write(path("a/item"), "source");
        write(path("b/item/keep"), "old");
        fault.failSync = 2;
        const auto saved = QFile::encodeName(path("b/saved"));
        fault.afterRename = [this, saved, substitute](const char* from, const char*, unsigned flags) {
            if (flags == RENAME_EXCHANGE) {
                fault.onSync = [old = QByteArray(from), saved, substitute] {
                    return __real_rename(old.constData(), saved.constData()) == 0
                        && (!substitute || createConcurrentFile(old));
                };
            }
        };
        const auto error = transfer({ path("a/item") }, path("b"), 2);
        QVERIFY(fault.inserted);
        QCOMPARE(fault.syncs, 2);
        QVERIFY(!error.isEmpty());
        QVERIFY(!error.contains(".vela-copy-"));
        QCOMPARE(read(path("b/saved/keep")), "old");
        QCOMPARE(read(path("a/item")), "source");
        QCOMPARE(read(path("b/item")), "source");
        const auto staged = leftovers(path("b"));
        QCOMPARE(staged.size(), substitute ? 1 : 0);
        if (substitute) {
            QCOMPARE(read(staged.first()), "concurrent");
        }
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void newFolderInDrop_data()
    {
        QTest::addColumn<bool>("crossMount");
        QTest::newRow("temp") << false;
        QTest::newRow("sibling") << true;
    }

    void newFolderInDrop()
    {
        QFETCH(bool, crossMount);
        if (::geteuid() == 0) {
            QSKIP("Root can read a write-only directory");
        }
        const auto drop = path("drop");
        QVERIFY(QDir().mkpath(drop));
        QVERIFY(QFile::setPermissions(drop, QFile::WriteOwner | QFile::ExeOwner));
        const auto restore =
            qScopeGuard([&] { QFile::setPermissions(drop, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner); });
        // Use the kernel's normal creation mode as the control, without
        // changing the umask shared with other test workers.
        const auto control = path("ordinary");
        QVERIFY(QDir().mkdir(control));
        struct stat expected { };
        QCOMPARE(::stat(QFile::encodeName(control).constData(), &expected), 0);
        fault.crossMountTemp = crossMount;
        bool privateStage = false;
        fault.afterRename = [&](const char* from, const char*, unsigned) {
            struct stat stage { };
            const auto parent = QFile::encodeName(QFileInfo(QFile::decodeName(from)).absolutePath());
            privateStage = ::stat(parent.constData(), &stage) == 0 && (stage.st_mode & 0777) == 0700;
        };
        const auto folder = m_ops->createFolder(drop);
        fault.afterRename = {};
        QVERIFY(!folder.isEmpty());
        QCOMPARE(fault.inserted, crossMount);
        QVERIFY(privateStage);
        struct stat created { };
        QCOMPARE(::stat(QFile::encodeName(folder).constData(), &created), 0);
        QCOMPARE(created.st_mode & 0777, expected.st_mode & 0777);
        QVERIFY(leftovers(m_dir->path()).isEmpty());
    }

    void dropFolderOnDifferentMount()
    {
        if (::geteuid() == 0) {
            QSKIP("Root can read a write-only directory");
        }
        write(path("a/file"), "first");
        write(path("a/item/child"), "source");
        QVERIFY(QDir().mkpath(path("b")));
        QVERIFY(QFile::setPermissions(path("b"), QFile::WriteOwner | QFile::ExeOwner));
        fault.crossMountTemp = true;
        const auto error = transfer({ path("a/file"), path("a/item") }, path("b"), 1);
        QVERIFY(QFile::setPermissions(path("b"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        QVERIFY(fault.inserted);
        QVERIFY(!fault.firstTemp.isEmpty());
        QVERIFY(!QFileInfo::exists(QFile::decodeName(fault.firstTemp)));
        QCOMPARE(error, QString());
        QCOMPARE(read(path("b/item/child")), "source");
        QVERIFY(leftovers(m_dir->path()).isEmpty());
    }

    void changedBeforeDirectoryRecord_data()
    {
        QTest::addColumn<QString>("kind");
        QTest::newRow("root") << QStringLiteral("root");
        QTest::newRow("cleanup") << QStringLiteral("cleanup");
        QTest::newRow("child") << QStringLiteral("child");
        QTest::newRow("merge") << QStringLiteral("merge");
    }

    void changedBeforeDirectoryRecord()
    {
        QFETCH(QString, kind);
        const bool child = kind == "child" || kind == "merge";
        const auto source = path("a/tree");
        const auto other = path("b/other");
        QVERIFY(QDir().mkpath(other));
        if (kind == "cleanup") {
            QVERIFY(QDir().mkpath(source));
            QCOMPARE(::mkfifo(QFile::encodeName(source + "/pipe").constData(), 0600), 0);
        } else {
            write(source + (child ? "/newdir/file" : "/file"), "source");
        }
        if (kind == "merge") {
            write(path("b/tree/keep"), "original");
        }
        fault.substitutePath = QFile::encodeName(other);
        fault.substituteChild = child;
        QSignalSpy created(m_ops, &FileOps::created);
        const auto error = transfer({ source }, path("b"), 1);
        QVERIFY(fault.inserted);
        QVERIFY(!error.isEmpty());
        QCOMPARE(created.count(), 0);
        QVERIFY(QFileInfo(other).isDir());
        QString retained;
        if (kind == "merge") {
            retained = path("b/tree/newdir");
            QCOMPARE(read(path("b/tree/keep")), "original");
        } else {
            QVERIFY(!QFileInfo::exists(path("b/tree")));
            const auto staged = leftovers(path("b"));
            QCOMPARE(staged.size(), 1);
            retained = staged.first() + (child ? "/newdir" : "");
        }
        QVERIFY(error.contains(retained));
        QVERIFY(QFileInfo(retained).isDir());
        QVERIFY(QDir(retained).isEmpty());
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void changedBeforeSameDeviceRename()
    {
        write(path("a/item"), "source");
        write(path("b/item"), "before");
        write(path("other"), "writer");
        // The worker checks the source device twice, then looks up the
        // source inode after the initial destination approval check.
        fault.oldLookup = QFile::encodeName(path("a/item"));
        fault.lookupCountdown = 3;
        fault.onLookup = [other = QFile::encodeName(path("other")), dest = QFile::encodeName(path("b/item"))] {
            return __real_rename(other.constData(), dest.constData()) == 0;
        };
        QSignalSpy created(m_ops, &FileOps::created);
        QVERIFY(!transfer({ path("a/item") }, path("b"), 2).isEmpty());
        QVERIFY(fault.inserted);
        QCOMPARE(read(path("a/item")), "source");
        QCOMPARE(read(path("b/item")), "writer");
        QCOMPARE(created.count(), 0);
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void redirectedPublishedFolder_data() { fileReplacesFolder_data(); }

    void redirectedPublishedFolder()
    {
        QFETCH(int, action);
        write(path("a/item/child"), "source");
        write(path("b/item"), "before");
        const auto saved = QFile::encodeName(path("saved"));
        QCOMPARE(::symlink(saved.constData(), saved.constData()), 0);
        fault.afterRename = [this, action, saved](const char*, const char* to, unsigned flags) {
            if (flags == RENAME_EXCHANGE) {
                fault.oldLookup = QByteArray(to) + "/child";
                // A move checks the bytes first. Redirect the folder only
                // during the final metadata pass, after it checked the root.
                fault.lookupCountdown = action == 2 ? 2 : 1;
                fault.onLookup = [root = QByteArray(to), saved] {
                    return __real_renameat2(AT_FDCWD, root.constData(), AT_FDCWD, saved.constData(), RENAME_EXCHANGE)
                        == 0;
                };
            }
        };
        const auto error = transfer({ path("a/item") }, path("b"), action);
        QVERIFY(fault.inserted);
        const auto staged = leftovers(path("b"));
        QCOMPARE(staged.size(), 1);
        QVERIFY(error.contains(staged.first()));
        QCOMPARE(read(staged.first()), "before");
        QVERIFY(QFileInfo(path("b/item")).isSymLink());
        QCOMPARE(read(path("saved/child")), "source");
        QCOMPARE(read(path("a/item/child")), "source");
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void cancelDuringCleanupLookup_data()
    {
        QTest::addColumn<QString>("phase");
        for (const char* phase : { "source", "child", "root" }) {
            QTest::newRow(phase) << QString::fromLatin1(phase);
        }
    }

    void cancelDuringCleanupLookup()
    {
        QFETCH(QString, phase);
        write(path("a/item"), "source");
        const auto waiting = std::make_shared<SyncGate>();
        fault.onLookup = [waiting] {
            waiting->waiting.release();
            return waiting->resume.tryAcquire(1, 10000);
        };
        const bool moving = phase == "source";
        if (moving) {
            QVERIFY(QDir().mkpath(path("b")));
            fault.crossDeviceSource = QFile::encodeName(path("a/item"));
            // The final source check now uses a pinned descriptor. Pause
            // when its name is about to be claimed, before any unlink.
            fault.beforeClaim = [this](const char* name) {
                if (!fault.inserted && QByteArrayView(name) == "item") {
                    fault.inserted = fault.onLookup();
                }
            };
        } else {
            QVERIFY(QDir().mkpath(path("b/item")));
            if (phase == "child") {
                write(path("b/item/child"), "keep");
            }
            fault.afterRename = [this](const char*, const char* to, unsigned flags) {
                if (flags == RENAME_EXCHANGE) {
                    fault.onSync = [this, target = QByteArray(to)] {
                        fault.oldLookup = target;
                        // Two digest checks, then one check after the scan
                        // and one immediately before unlink or rmdir.
                        fault.lookupCountdown = 4;
                        return false;
                    };
                }
            };
        }
        m_ops->drop({ QUrl::fromLocalFile(path("a/item")).toString() }, path("b"), moving ? 2 : 1);
        QVERIFY(QTest::qWaitFor([&] { return waiting->waiting.tryAcquire(); }, 5000));
        m_ops->cancelJob(m_ops->jobs().constLast().toMap().value("id").toInt());
        waiting->resume.release();
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(fault.inserted);
        QCOMPARE(read(path("a/item")), "source");
        QCOMPARE(read(path("b/item")), "source");
        if (!moving) {
            const auto staged = leftovers(path("b"));
            QCOMPARE(staged.size(), 1);
            QVERIFY(QFileInfo(staged.first()).isDir());
            if (phase == "child") {
                QCOMPARE(read(staged.first() + "/child"), "keep");
            }
        }
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void changedAfterExchange_data()
    {
        QTest::addColumn<QString>("kind");
        for (const char* kind : { "old", "old-same-size", "old-before-stat", "child", "copy-child", "staged-child",
                 "hard-link", "copy-root", "copy-root-sync" }) {
            QTest::newRow(kind) << QString::fromLatin1(kind);
        }
    }

    void changedAfterExchange()
    {
        QFETCH(QString, kind);
        const bool linked = kind == "hard-link";
        const bool copyRoot = kind.startsWith("copy-root");
        const QString source = path(linked || copyRoot ? "a/item" : "a/item/sub/child");
        write(source, "source");
        if (linked) {
            write(path("b/item/a"), "before");
            QCOMPARE(::link(QFile::encodeName(path("b/item/a")).constData(),
                         QFile::encodeName(path("b/item/z")).constData()),
                0);
        } else if (copyRoot) {
            write(path("b/item/keep"), "old");
        } else {
            write(path("b/item"), "before");
        }
        fault.afterRename = [this, kind](const char* from, const char* to, unsigned flags) {
            if (flags == RENAME_EXCHANGE) {
                if (kind == "copy-root") {
                    fault.inserted = editKeepingMtime(to);
                } else if (kind == "copy-root-sync") {
                    fault.onSync = [name = QByteArray(to)] { return editKeepingMtime(name); };
                } else if (kind == "old") {
                    fault.editSource = from;
                } else if (kind == "old-same-size") {
                    fault.onSync = [name = QByteArray(from)] { return editKeepingMtime(name); };
                } else if (kind == "old-before-stat") {
                    fault.inserted = editKeepingMtime(from);
                } else if (kind == "child" || kind == "copy-child") {
                    fault.editSource = QByteArray(to) + "/sub/child";
                } else if (kind == "hard-link") {
                    fault.editDuringCleanup = QByteArray(from) + "/a";
                }
            } else if (kind == "staged-child") {
                fault.editSource = to;
            }
        };
        const QString error = transfer({ path("a/item") }, path("b"), kind.startsWith("copy-") ? 1 : 2);
        QVERIFY(fault.inserted);
        const auto staged = leftovers(path("b"));
        QCOMPARE(staged.size(), 1);
        QVERIFY(error.contains(staged.first()));
        QCOMPARE(read(source), "source");
        if (copyRoot) {
            QCOMPARE(read(staged.first() + "/keep"), "old");
            QCOMPARE(read(path("b/item")), "edited");
        } else if (linked) {
            QCOMPARE(read(staged.first() + "/a"), "edited");
            QVERIFY(!QFileInfo::exists(staged.first() + "/z"));
        } else {
            QCOMPARE(read(staged.first()),
                kind == "old"                 ? "before edit"
                    : kind.startsWith("old-") ? "edited"
                                              : "before");
        }
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void cancelOldFolderCleanup_data()
    {
        QTest::addColumn<bool>("last");
        QTest::newRow("between-children") << false;
        QTest::newRow("before-rmdir") << true;
    }

    void cancelOldFolderCleanup()
    {
        QFETCH(bool, last);
        write(path("a/item"), "source");
        write(path("b/item/z"), "old");
        if (!last) {
            write(path("b/item/a"), "keep");
        }
        fault.cleanup = std::make_unique<SyncGate>();
        m_ops->drop({ QUrl::fromLocalFile(path("a/item")).toString() }, path("b"), 2);
        QVERIFY(QTest::qWaitFor([this] { return fault.cleanup->waiting.tryAcquire(); }, 5000));
        const int id = m_ops->jobs().constLast().toMap().value("id").toInt();
        m_ops->cancelJob(id);
        fault.cleanup->resume.release();
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(fault.inserted);
        const auto staged = leftovers(path("b"));
        QCOMPARE(staged.size(), 1);
        QVERIFY(m_ops->jobs().constLast().toMap().value("error").toString().contains(staged.first()));
        if (!last) {
            QCOMPARE(read(staged.first() + "/a"), "keep");
        }
        QCOMPARE(read(path("a/item")), "source");
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void changedReplacedFolder_data()
    {
        QTest::addColumn<QString>("phase");
        for (const char* phase : { "prompt", "staging", "exchanged" }) {
            QTest::newRow(phase) << QString::fromLatin1(phase);
        }
    }

    void changedReplacedFolder()
    {
        QFETCH(QString, phase);
        const QString dest = path("b/item");
        write(path("a/item"), "source");
        write(dest + "/sub/.old", "old");
        if (phase == "prompt") {
            disconnect(m_ops, &FileOps::conflict, this, nullptr);
            connect(m_ops, &FileOps::conflict, this, [this, dest] {
                write(dest + "/sub/.old", "changed");
                m_ops->resolveConflict(QStringLiteral("replace"));
            });
        } else if (phase == "staging") {
            fault.lateSource = QFile::encodeName(dest + "/sub/new");
        } else {
            fault.addAfterExchange = true;
        }
        const QString error = transfer({ path("a/item") }, path("b"), 2);
        const auto staged = leftovers(m_dir->path());
        QString retained = dest;
        if (phase == "exchanged") {
            QCOMPARE(read(dest), "source");
            QCOMPARE(staged.size(), 1);
            retained = staged.first();
            QVERIFY(error.contains(retained));
        } else {
            QVERIFY(staged.isEmpty());
            QVERIFY(error.contains(dest));
        }
        if (phase != "prompt") {
            QVERIFY(fault.inserted);
            QCOMPARE(read(retained + "/sub/new"), "concurrent");
        }
        QCOMPARE(read(retained + "/sub/.old"), phase == "prompt" ? "changed" : "old");
        QCOMPARE(read(path("a/item")), "source");
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void fileReplacesFolder_data()
    {
        QTest::addColumn<int>("action");
        QTest::newRow("copy") << 1;
        QTest::newRow("move") << 2;
    }

    void fileReplacesFolder()
    {
        QFETCH(int, action);
        write(path("a/item"), "file");
        write(path("b/item/inside.txt"), "folder");
        write(path("outside/keep"), "keep");
        QVERIFY(QDir().mkpath(path("b/item/sub")));
        QVERIFY(QFile::link(path("outside"), path("b/item/sub/link")));
        QCOMPARE(::link(QFile::encodeName(path("b/item/sub/link")).constData(),
                     QFile::encodeName(path("b/item/other-link")).constData()),
            0);
        QCOMPARE(::link(QFile::encodeName(path("b/item/inside.txt")).constData(),
                     QFile::encodeName(path("b/item/sub/second")).constData()),
            0);
        QCOMPARE(transfer({ path("a/item") }, path("b"), action), QString());
        QVERIFY(QFileInfo(path("b/item")).isFile());
        QCOMPARE(read(path("b/item")), QByteArray("file"));
        QCOMPARE(read(path("outside/keep")), "keep");
        QCOMPARE(QFileInfo::exists(path("a/item")), action == 1);
        QVERIFY(leftovers(m_dir->path()).isEmpty());
    }

    void folderReplacesFile_data() { fileReplacesFolder_data(); }

    void folderReplacesFile()
    {
        QFETCH(int, action);
        write(path("a/item/inside.txt"), "folder");
        write(path("b/item"), "file");
        QCOMPARE(transfer({ path("a/item") }, path("b"), action), QString());
        QVERIFY(QFileInfo(path("b/item")).isDir());
        QCOMPARE(read(path("b/item/inside.txt")), QByteArray("folder"));
        QCOMPARE(QFileInfo::exists(path("a/item")), action == 1);
        QVERIFY(leftovers(m_dir->path()).isEmpty());
    }

    void linkReplacesFolder()
    {
        write(path("a/target.txt"), "target");
        QVERIFY(QFile::link(QStringLiteral("target.txt"), path("a/item")));
        write(path("b/item/inside.txt"), "old");
        write(path("b/target.txt"), "keep");
        QCOMPARE(transfer({ path("a/item") }, path("b"), 1), QString());
        QVERIFY(QFileInfo(path("b/item")).isSymLink());
        QCOMPARE(QFileInfo(path("b/item")).symLinkTarget(), path("b/target.txt"));
        QCOMPARE(read(path("b/target.txt")), QByteArray("keep"));
        QVERIFY(leftovers(m_dir->path()).isEmpty());
    }

    void folderReplacesLinkToFolder()
    {
        write(path("a/item/inside.txt"), "new");
        write(path("outside/keep.txt"), "keep");
        QDir().mkpath(path("b"));
        QVERIFY(QFile::link(path("outside"), path("b/item")));
        QCOMPARE(transfer({ path("a/item") }, path("b"), 1), QString());
        QVERIFY(!QFileInfo(path("b/item")).isSymLink());
        QCOMPARE(read(path("b/item/inside.txt")), QByteArray("new"));
        QCOMPARE(read(path("outside/keep.txt")), QByteArray("keep"));
        QVERIFY(leftovers(m_dir->path()).isEmpty());
    }

    void failedExchangeKeepsBothItems_data()
    {
        QTest::addColumn<bool>("sourceIsDir");
        QTest::addColumn<int>("action");
        QTest::addColumn<int>("failure");
        for (bool sourceIsDir : { false, true }) {
            for (int action : { 1, 2 }) {
                for (int failure : { ENOSYS, EINVAL, EACCES }) {
                    const QByteArray name = QByteArray::number(sourceIsDir) + '-'
                        + QByteArray::number(action) + '-' + QByteArray::number(failure);
                    QTest::newRow(name.constData()) << sourceIsDir << action << failure;
                }
            }
        }
    }

    void failedExchangeKeepsBothItems()
    {
        QFETCH(bool, sourceIsDir);
        QFETCH(int, action);
        QFETCH(int, failure);
        const QString source = path("a/item");
        const QString destination = path("b/item");
        write(sourceIsDir ? source + "/inside.txt" : source, "new");
        write(sourceIsDir ? destination : destination + "/inside.txt", "old");

        exchangeError = failure;
        QSignalSpy created(m_ops, &FileOps::created);
        const QString error = transfer({ source }, path("b"), action);
        exchangeError = 0;

        QCOMPARE(created.count(), 0);
        QVERIFY2(!error.isEmpty(), "a failed exchange must be reported");
        QCOMPARE(read(sourceIsDir ? source + "/inside.txt" : source), QByteArray("new"));
        QCOMPARE(read(sourceIsDir ? destination : destination + "/inside.txt"), QByteArray("old"));
        QCOMPARE(QFileInfo(destination).isDir(), !sourceIsDir);
        QVERIFY(leftovers(m_dir->path()).isEmpty());
    }

    void interruptedReplacementKeepsBothItems_data()
    {
        QTest::addColumn<bool>("files");
        QTest::addColumn<bool>("sourceIsDir");
        QTest::addColumn<int>("action");
        QTest::addColumn<int>("phase");
        for (bool sourceIsDir : { false, true }) {
            for (int action : { 1, 2 }) {
                for (int phase : { 1, 2 }) {
                    const QByteArray name = QByteArray::number(sourceIsDir) + '-'
                        + QByteArray::number(action) + '-' + QByteArray::number(phase);
                    QTest::newRow(name.constData()) << false << sourceIsDir << action << phase;
                }
            }
        }
        for (int phase : { 1, 2, 3 }) {
            QTest::newRow(qPrintable(QStringLiteral("files-%1").arg(phase))) << true << false << 2 << phase;
        }
    }

    void interruptedReplacementKeepsBothItems()
    {
        QFETCH(bool, files);
        QFETCH(bool, sourceIsDir);
        QFETCH(int, action);
        QFETCH(int, phase);
        const QString source = path("a/item");
        const QString destination = path("b/item");
        write(sourceIsDir ? source + "/inside.txt" : source, "new");
        write(sourceIsDir || files ? destination : destination + "/inside.txt", "old");
        struct stat original { };
        QCOMPARE(::lstat(QFile::encodeName(source).constData(), &original), 0);

        // Stop a separate Explorer worker at the actual syscall boundary,
        // then kill it: neither Qt cleanup nor error recovery can run.
        QProcess child;
        child.start(QCoreApplication::applicationFilePath(),
            { QStringLiteral("--replacement-child"), QString::number(phase), source, path("b"), QString::number(action) });
        QVERIFY(child.waitForStarted());
        QByteArray output;
        const bool stopped = QTest::qWaitFor([&] {
            output += child.readAllStandardOutput();
            return output.contains("exchange-boundary\n") || child.state() == QProcess::NotRunning;
        }, 30000);
        child.kill();
        QVERIFY(child.waitForFinished());
        QVERIFY2(stopped && output.contains("exchange-boundary\n"), child.readAllStandardError().constData());
        QCOMPARE(child.exitStatus(), QProcess::CrashExit);

        QCOMPARE(read(sourceIsDir ? source + "/inside.txt" : source), QByteArray("new"));
        if (files) {
            struct stat item { };
            QCOMPARE(::lstat(QFile::encodeName(source).constData(), &item), 0);
            QCOMPARE(item.st_ino, original.st_ino);
            QCOMPARE(read(destination), phase == 1 ? QByteArray("old") : QByteArray("new"));
            const auto saved = leftovers(m_dir->path());
            QCOMPARE(saved.size(), phase == 3 ? 0 : 1);
            if (!saved.isEmpty()) {
                QCOMPARE(read(saved.first()), phase == 1 ? QByteArray("new") : QByteArray("old"));
            }
            return;
        }
        const bool committed = phase == 2;
        QCOMPARE(QFileInfo(destination).isDir(), committed ? sourceIsDir : !sourceIsDir);
        QCOMPARE(read(QFileInfo(destination).isDir() ? destination + "/inside.txt" : destination),
            committed ? QByteArray("new") : QByteArray("old"));
        const QStringList staged = leftovers(m_dir->path());
        QCOMPARE(staged.size(), 1);
        const QString retained = staged.first();
        QCOMPARE(QFileInfo(retained).isDir(), committed ? !sourceIsDir : sourceIsDir);
        QCOMPARE(read(QFileInfo(retained).isDir() ? retained + "/inside.txt" : retained),
            committed ? QByteArray("old") : QByteArray("new"));
    }

    void failedOldItemRemovalIsReported()
    {
        if (::geteuid() == 0) {
            QSKIP("permissions do not prevent root from removing files");
        }
        write(path("a/item"), "new");
        write(path("b/item/inside.txt"), "old");
        QVERIFY(QFile::setPermissions(path("b/item"), QFile::ReadOwner | QFile::ExeOwner));

        QSignalSpy created(m_ops, &FileOps::created);
        const QString error = transfer({ path("a/item") }, path("b"), 2);
        const QStringList staged = leftovers(m_dir->path());
        // Restore permissions before assertions so even a failure cleans up.
        for (const QString& item : staged) {
            QFile::setPermissions(item, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        }
        if (QFileInfo(path("b/item")).isDir()) {
            QFile::setPermissions(path("b/item"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        }

        QVERIFY(!error.isEmpty());
        QCOMPARE(created.count(), 1);
        QCOMPARE(created.first().first().toString(), path("b/item"));
        QCOMPARE(read(path("b/item")), QByteArray("new"));
        QCOMPARE(read(path("a/item")), QByteArray("new")); // do not delete the source on an error
        QCOMPARE(staged.size(), 1);
        QVERIFY(error.contains(staged.first()));
        QCOMPARE(read(staged.first() + "/inside.txt"), QByteArray("old"));
    }

    void failedSourceRemovalIsReported()
    {
        if (::geteuid() == 0) {
            QSKIP("permissions do not prevent root from removing files");
        }
        // Different types force the copy path even on the same filesystem.
        write(path("a/item"), "new");
        write(path("b/item/inside.txt"), "old");
        QVERIFY(QFile::setPermissions(path("a"), QFile::ReadOwner | QFile::ExeOwner));
        const QString error = transfer({ path("a/item") }, path("b"), 2);
        QFile::setPermissions(path("a"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);

        QVERIFY(!error.isEmpty());
        QVERIFY(error.contains(path("a/item")));
        QCOMPARE(read(path("b/item")), QByteArray("new"));
        QCOMPARE(read(path("a/item")), QByteArray("new"));
        QVERIFY(leftovers(m_dir->path()).isEmpty());
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void keepBoth()
    {
        m_policy = QStringLiteral("keep");
        write(path("a/note.txt"), "new");
        write(path("b/note.txt"), "old");
        QCOMPARE(transfer({ path("a/note.txt") }, path("b"), 1), QString());
        QCOMPARE(read(path("b/note.txt")), QByteArray("old"));
        QCOMPARE(read(path("b/note (2).txt")), QByteArray("new"));
    }

    void skipExisting()
    {
        m_policy = QStringLiteral("skip");
        write(path("a/note.txt"), "new");
        write(path("b/note.txt"), "old");
        QCOMPARE(transfer({ path("a/note.txt") }, path("b"), 1), QString());
        QCOMPARE(read(path("b/note.txt")), QByteArray("old"));
    }

    void moveReplacesFile()
    {
        write(path("a/note.txt"), "new");
        write(path("b/note.txt"), "old");
        QCOMPARE(transfer({ path("a/note.txt") }, path("b"), 2), QString());
        QCOMPARE(read(path("b/note.txt")), QByteArray("new"));
        QVERIFY(!QFileInfo::exists(path("a/note.txt")));
    }

    void copyIntoSameFolder()
    {
        write(path("a/photo.jpg"), "x");
        QCOMPARE(transfer({ path("a/photo.jpg") }, path("a"), 1), QString());
        QCOMPARE(read(path("a/photo - Copy.jpg")), QByteArray("x"));
    }

    void changedBeforeConfirmation()
    {
        const auto target = path("report");
        write(target, "listed");
        const auto plan = planFor({ target });
        QVERIFY(QFile::rename(target, path("saved")));
        write(target, "keep");
        m_ops->deletePermanently(plan);
        m_ops->deletePermanently(plan); // repeated confirmation
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        const auto jobs = m_ops->jobs();
        QCOMPARE(jobs.size(), 1);
        const auto results = m_ops->deletionResults(jobs.first().toMap().value("id").toInt());
        QCOMPARE(results.size(), 1);
        QCOMPARE(results.first().toMap().value("status").toString(), QStringLiteral("changed"));
        QCOMPARE(read(target), QByteArray("keep"));
        QCOMPARE(read(path("saved")), QByteArray("listed"));
    }

    void confirmationWhileTransfersBusy()
    {
        const auto gate = std::make_shared<SyncGate>();
        const int workers = m_ops->m_transferPool.maxThreadCount();
        for (int i = 0; i < workers; ++i) {
            m_ops->m_transferPool.start([gate] {
                gate->waiting.release();
                if (!gate->resume.tryAcquire(1, 15000)) {
                    gate->timedOut = true;
                }
            });
        }
        const auto resume = qScopeGuard([&] { gate->resume.release(workers); });
        QVERIFY(gate->waiting.tryAcquire(workers, 5000));
        const auto first = path("stale");
        const auto second = path("valid");
        write(first, "one");
        write(second, "two");
        const auto stale = planFor({ first });
        const auto valid = planFor({ second });
        QVERIFY(QFile::rename(first, path("original")));
        write(first, "replaced");
        m_ops->deletePermanently(stale);
        m_ops->deletePermanently(valid);
        QVERIFY(m_ops->m_metadataPool.waitForDone(5000));
        const auto jobs = m_ops->jobs();
        QCOMPARE(jobs.size(), 2);
        const int staleId = jobs.first().toMap().value("id").toInt();
        QTRY_COMPARE(m_ops->deletionResults(staleId).size(), 1);
        QCOMPARE(m_ops->deletionResults(staleId).constFirst().toMap().value("status").toString(), "changed");
        QCOMPARE(m_ops->activeJobCount(), 1);
        QVERIFY(QFile::rename(second, path("original2")));
        write(second, "different");
        gate->resume.release(workers);
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(!gate->timedOut);
        QCOMPARE(read(first), QByteArray("replaced"));
        QCOMPARE(read(second), QByteArray("different"));
        const int validId = jobs.last().toMap().value("id").toInt();
        QCOMPARE(m_ops->deletionResults(validId).constFirst().toMap().value("status").toString(), "changed");
    }

    void recoveryAfterStageRename_data()
    {
        QTest::addColumn<bool>("hasBirth");
        QTest::addColumn<bool>("legacyZero");
        QTest::newRow("with-birth") << true << false;
        QTest::newRow("without-birth") << false << false;
        QTest::newRow("legacy-zero") << false << true;
    }

    void recoveryAfterStageRename()
    {
        QFETCH(bool, hasBirth);
        QFETCH(bool, legacyZero);
        fault.adjustStatx = [hasBirth](struct statx& st) {
            if (!hasBirth) {
                st.stx_mask &= ~STATX_BTIME;
            } else if (!(st.stx_mask & STATX_BTIME)) {
                st.stx_mask |= STATX_BTIME;
                st.stx_btime = { 1, 0, 0 };
            }
        };
        const auto first = path("first");
        const auto moved = path("renamed-stage");
        write(first, "one");
        fault.afterRename = [this, first, moved](const char* from, const char*, unsigned) {
            if (QByteArrayView(from) != "first" || !fault.originalStage.isEmpty()) {
                return;
            }
            const auto matches = QDir(m_dir->path()).entryList({ ".vela-remove-*" }, QDir::Hidden | QDir::Dirs);
            if (matches.size() == 1) {
                fault.originalStage = path(matches.constFirst());
                fault.inserted = QDir().rename(fault.originalStage, moved) && QDir().mkdir(fault.originalStage)
                    && createConcurrentFile(QFile::encodeName(first));
            }
        };
        fault.beforeUnlink = [](const char* name) { return QByteArrayView(name) != "first"; };
        m_ops->deletePermanently(planFor({ first }));
        const auto id = m_ops->jobs().constLast().toMap().value("id").toInt();
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(fault.inserted);
        const auto row = m_ops->deletionResults(id).constFirst().toMap();
        QCOMPARE(row.value("status").toString(), "kept");
        QCOMPARE(read(first), "concurrent");
        QCOMPARE(read(moved + "/files/first"), "one");
        QCOMPARE(row.value("recovery").toString(), moved);
        const auto journal = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
            + "/vela-files/deletion-recovery/" + QFileInfo(fault.originalStage).fileName().mid(13) + ".json";
        auto record = QJsonDocument::fromJson(read(journal)).object();
        QCOMPARE(record.value("folder").toString(), moved);
        if (legacyZero) {
            record.insert("birth", "0");
            write(journal, QJsonDocument(record).toJson());
        } else {
            QCOMPARE(record.contains("birth"), hasBirth);
        }
        const auto recovered = vela::files::removal::recoveryFolders();
        QCOMPARE(recovered.contains(moved), hasBirth);
        QVERIFY(!recovered.contains(fault.originalStage));
        if (!hasBirth) {
            QVERIFY(QDir().rmdir(fault.originalStage));
            QVERIFY(QDir().rename(moved, fault.originalStage));
            record.insert("folder", fault.originalStage);
            write(journal, QJsonDocument(record).toJson());
            QVERIFY(vela::files::removal::recoveryFolders().contains(fault.originalStage));
            for (const char* birth : { "invalid", "1" }) {
                record.insert("birth", birth);
                write(journal, QJsonDocument(record).toJson());
                QVERIFY(!vela::files::removal::recoveryFolders().contains(fault.originalStage));
            }
            return;
        }
        QVERIFY(QDir().rename(moved, path("elsewhere")));
        write(moved + "/files/unrelated", "keep");
        QVERIFY(!vela::files::removal::recoveryFolders().contains(moved));
    }

    void permanentDeletionRace_data()
    {
        QTest::addColumn<QString>("phase");
        for (const char* phase : { "before-claim", "between-items", "cancel", "rollback-collision", "unchanged" }) {
            QTest::newRow(phase) << QString::fromLatin1(phase);
        }
    }

    void permanentDeletionRace()
    {
        QFETCH(QString, phase);
        const auto first = path("first");
        const auto second = path("second");
        write(first, "one");
        write(second, "two");
        const bool between = phase == "between-items" || phase == "cancel";
        (between ? fault.cleanup : fault.gate) = std::make_unique<SyncGate>();
        if (!between) {
            fault.beforeClaim = [this](const char* name) {
                if (QByteArrayView(name) == "first" && ++fault.gate->arrivals == 1) {
                    fault.gate->waiting.release();
                    if (!fault.gate->resume.tryAcquire(1, 10000)) {
                        fault.gate->timedOut = true;
                    }
                }
            };
        }
        if (phase == "rollback-collision") {
            fault.afterRename = [this, first](const char* from, const char*, unsigned) {
                if (QByteArrayView(from) == "first" && !fault.inserted) {
                    fault.inserted = createConcurrentFile(QFile::encodeName(first));
                }
            };
        }
        SyncGate& pause = *(between ? fault.cleanup : fault.gate);
        const auto unblock = qScopeGuard([&] { pause.resume.release(); });
        m_ops->deletePermanently(planFor({ first, second }));
        const auto id = m_ops->jobs().constLast().toMap().value("id").toInt();
        QTRY_VERIFY(pause.waiting.available() > 0);
        if (phase == "cancel") {
            m_ops->cancelJob(id);
        } else if (phase != "unchanged") {
            const QString target = between ? second : first;
            QVERIFY(QFile::rename(target, path("old")));
            write(target, "replaced");
        }
        pause.resume.release();
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(!pause.timedOut);
        const auto results = m_ops->deletionResults(id);
        QCOMPARE(results.size(), 2);
        const auto status = [&](int i) { return results.at(i).toMap().value("status").toString(); };
        if (between) {
            QVERIFY(!QFileInfo::exists(first));
            QCOMPARE(status(0), QStringLiteral("deleted"));
            if (phase == "cancel") {
                QCOMPARE(read(second), QByteArray("two"));
                QCOMPARE(status(1), QStringLiteral("cancelled"));
            } else {
                QCOMPARE(read(second), QByteArray("replaced"));
                QCOMPARE(status(1), QStringLiteral("changed"));
            }
        } else {
            QVERIFY(!QFileInfo::exists(second));
            QCOMPARE(status(1), QStringLiteral("deleted"));
            if (phase == "rollback-collision") {
                QCOMPARE(read(first), QByteArray("concurrent"));
                QCOMPARE(status(0), QStringLiteral("kept"));
                const auto folder = results.first().toMap().value("recovery").toString();
                QVERIFY(vela::files::removal::recoveryFolders().contains(folder));
                QCOMPARE(read(folder + "/files/first"), QByteArray("replaced"));
            } else if (phase == "unchanged") {
                QVERIFY(!QFileInfo::exists(first));
                QCOMPARE(status(0), QStringLiteral("deleted"));
                QCOMPARE(pause.arrivals.load(), 1);
            } else {
                QCOMPARE(read(first), QByteArray("replaced"));
                QCOMPARE(status(0), QStringLiteral("changed"));
            }
        }
    }

    void permanentDeletionHandlesLinksAndNestedSelection()
    {
        write(path("outside/keep"), "outside");
        write(path("folder/one"), "data");
        QVERIFY(QFile::link(path("outside"), path("folder/link")));
        QVERIFY(QFile::link(path("not-there"), path("dangling")));
        QCOMPARE(
            ::link(QFile::encodeName(path("folder/one")).constData(), QFile::encodeName(path("hardlink")).constData()),
            0);
        m_ops->deletePermanently(planFor({ path("folder/one"), path("folder"), path("hardlink"), path("dangling") }));
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        const auto job = m_ops->jobs().constLast().toMap();
        const auto results = m_ops->deletionResults(job.value("id").toInt());
        QCOMPARE(results.size(), 4);
        for (const auto& result : results) {
            QCOMPARE(result.toMap().value("status").toString(), QStringLiteral("deleted"));
        }
        QVERIFY(!QFileInfo::exists(path("folder")));
        QVERIFY(!QFileInfo::exists(path("hardlink")));
        QVERIFY(!QFileInfo(path("dangling")).isSymLink());
        QCOMPARE(read(path("outside/keep")), QByteArray("outside"));
    }

    void replacedNestedSelection()
    {
        using namespace vela::files::removal;
        const QString root = path("Z-match");
        const QString inner = root + "/sub/A-match";
        write(inner + "/original", "original");
        const auto plan = planFor({ inner, root }).value<Plan>();
        std::atomic_bool stop { false };
        bool replaced = false;
        const auto results = execute(confirm(plan, stop), {}, stop, [&](qsizetype, const QString& name) {
            if (!replaced && name == "Z-match") {
                QVERIFY(QDir().rename(inner, path("elsewhere")));
                write(inner + "/new", "replacement");
                replaced = true;
            }
        });
        QVERIFY(replaced);
        QCOMPARE(read(inner + "/new"), QByteArray("replacement"));
        QCOMPARE(results.at(0).status, Status::Changed);
        QCOMPARE(results.at(1).status, Status::Changed);
    }

    void permanentDeletionChecksParent()
    {
        write(path("a/file"), "keep");
        QVERIFY(QDir().mkpath(path("b")));
        QCOMPARE(
            ::link(QFile::encodeName(path("a/file")).constData(), QFile::encodeName(path("b/file")).constData()), 0);
        QVERIFY(QFile::link(path("a"), path("current")));
        const auto plan = planFor({ path("current/file") });
        QVERIFY(QFile::remove(path("current")));
        QVERIFY(QFile::link(path("b"), path("current")));
        m_ops->deletePermanently(plan);
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QCOMPARE(read(path("a/file")), QByteArray("keep"));
        QCOMPARE(read(path("b/file")), QByteArray("keep"));
    }

    void permanentDeletionConcurrentSave()
    {
        write(path("folder/file"), "original");
        write(path("new"), "keep");
        // Like a process whose current directory remains inside the staged folder.
        const int folder = ::open(QFile::encodeName(path("folder")).constData(), O_DIRECTORY | O_PATH | O_CLOEXEC);
        QVERIFY(folder >= 0);
        const auto cleanup = qScopeGuard([&] { ::close(folder); });
        auto save = [this, folder](const char* name) {
            if (!fault.inserted && QByteArrayView(name) == "file") {
                fault.inserted =
                    __real_renameat2(AT_FDCWD, QFile::encodeName(path("new")).constData(), folder, name, 0) == 0;
            }
        };
        fault.beforeClaim = save;
        fault.beforeUnlink = [save](const char* name) {
            save(name);
            return true;
        };
        m_ops->deletePermanently(planFor({ path("folder"), path("folder/file") }));
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(fault.inserted);
        QCOMPARE(read(path("folder/file")), QByteArray("keep"));
    }

    void permanentDeletionRefusesNestedMount()
    {
        write(path("folder/bound/keep"), "keep");
        fault.bindMount = "bound";
        m_ops->deletePermanently(planFor({ path("folder") }));
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QCOMPARE(read(path("folder/bound/keep")), QByteArray("keep"));
        QVERIFY(!m_ops->jobs().constLast().toMap().value("error").toString().isEmpty());
    }

    void permanentDeletionCancelInsideTree()
    {
        write(path("folder/one"), "one");
        write(path("folder/two"), "two");
        fault.cleanup = std::make_unique<SyncGate>();
        const auto resume = qScopeGuard([&] { fault.cleanup->resume.release(); });
        m_ops->deletePermanently(planFor({ path("folder"), path("folder/one"), path("folder/two") }));
        const auto id = m_ops->jobs().constLast().toMap().value("id").toInt();
        QTRY_VERIFY(fault.cleanup->waiting.available() > 0);
        m_ops->cancelJob(id);
        fault.cleanup->resume.release();
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QCOMPARE(QDir(path("folder")).entryList(QDir::Files).size(), 1);
        const auto results = m_ops->deletionResults(id);
        QCOMPARE(results.size(), 3);
        QCOMPARE(results.first().toMap().value("status").toString(), QStringLiteral("partial"));
        const auto remaining = results.mid(1);
        for (const auto& entry : remaining) {
            const auto row = entry.toMap();
            const auto expected = QFileInfo::exists(row.value("path").toString()) ? "cancelled" : "deleted";
            QCOMPARE(row.value("status").toString(), QString::fromLatin1(expected));
        }
    }

    void interruptedRemovalCanBeFound()
    {
        write(path("interrupted"), "intact");
        QProcess child;
        child.start(QCoreApplication::applicationFilePath(), { "--interrupt-removal", path("interrupted") });
        QVERIFY(child.waitForFinished(10000));
        QCOMPARE(child.exitCode(), 71);
        const auto folders = vela::files::removal::recoveryFolders();
        const auto found = std::find_if(folders.cbegin(), folders.cend(),
            [this](const QString& name) { return QFileInfo(name).absolutePath() == m_dir->path(); });
        QVERIFY(found != folders.cend());
        QCOMPARE(read(*found + "/files/interrupted"), QByteArray("intact"));
        QVERIFY(!QFileInfo::exists(path("interrupted")));
        QVERIFY(QFile::rename(*found + "/files/interrupted", path("recovered")));
        QVERIFY(!vela::files::removal::recoveryFolders().contains(*found));
    }

    void nestedTrashFileHasNoTopLevelRecord()
    {
        const auto previous = qgetenv("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            if (previous.isNull()) {
                qunsetenv("XDG_DATA_HOME");
            } else {
                qputenv("XDG_DATA_HOME", previous);
            }
        });
        qputenv("XDG_DATA_HOME", m_dir->path().toUtf8());
        const QString top = path("Trash/files/report.txt");
        const QString nested = path("Trash/files/folder/report.txt");
        const QString record = path("Trash/info/report.txt.trashinfo");
        const QByteArray metadata = "[Trash Info]\nPath=/original/report.txt\n";
        write(top, "keep");
        write(nested, "nested");
        write(record, metadata);
        QCOMPARE(m_ops->originalLocation(top), QStringLiteral("/original/report.txt"));
        // A symlink to the bin must not let Rename detach an entry from its record.
        QVERIFY(QFile::link(path("Trash/files"), path("alias")));
        const auto alias = path("alias/report.txt");
        QVERIFY(m_ops->rename(alias, "lost", vela::files::removal::entryKey(alias)).value("path").toString().isEmpty());
        QCOMPARE(read(top), QByteArray("keep"));
        const QString nestedLocation = m_ops->originalLocation(nested);
        m_ops->deletePermanently(planFor({ nested }));
        QTRY_VERIFY(!QFileInfo::exists(nested) && m_ops->activeJobCount() == 0);
        QCOMPARE(read(top), QByteArray("keep"));
        QCOMPARE(read(record), metadata);
        QVERIFY(nestedLocation.isEmpty());

        m_ops->deletePermanently(planFor({ top }));
        QTRY_VERIFY(!QFileInfo::exists(top) && m_ops->activeJobCount() == 0);
        QVERIFY(!QFileInfo::exists(record));
    }

    void deletionWithRemainingRecord()
    {
        const auto previous = qgetenv("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            if (previous.isNull()) {
                qunsetenv("XDG_DATA_HOME");
            } else {
                qputenv("XDG_DATA_HOME", previous);
            }
        });
        qputenv("XDG_DATA_HOME", m_dir->path().toUtf8());
        const QString file = path("Trash/files/name");
        write(file, "data");
        write(path("Trash/info/name.trashinfo"), "record");
        fault.beforeUnlink = [](const char* name) { return QByteArrayView(name) != "name.trashinfo"; };
        m_ops->deletePermanently(planFor({ file }));
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(!QFileInfo::exists(file));
        const auto job = m_ops->jobs().constLast().toMap();
        const auto row = m_ops->deletionResults(job.value("id").toInt()).constFirst().toMap();
        QCOMPARE(row.value("status").toString(), QStringLiteral("record"));
        QCOMPARE(job.value("done").toInt(), 1);
        QVERIFY(!job.value("error").toString().isEmpty());
        const auto folder = row.value("recovery").toString();
        QVERIFY(vela::files::removal::recoveryFolders().contains(folder));
        QCOMPARE(read(folder + "/info/name.trashinfo"), QByteArray("record"));
    }

    void changedTrashRecord()
    {
        using namespace vela::files::removal;
        const auto trash = path("fake-trash");
        const auto record = trash + "/info/a.trashinfo";
        write(trash + "/files/a", "data");
        write(record, "old");
        std::atomic_bool stop { false };
        auto confirmed = confirm(trashContents(trash), stop);
        QCOMPARE(confirmed.accepted.size(), 1);
        QVERIFY(QFile::rename(record, path("old")));
        write(record, "new");
        const auto results = execute(std::move(confirmed), trash, stop, [](qsizetype, const QString&) {});
        QCOMPARE(results.first().status, Status::Changed);
        QCOMPARE(read(trash + "/files/a"), QByteArray("data"));
        QCOMPARE(read(record), QByteArray("new"));
    }

    void emptyTrashOnlyRemovesConfirmedItems()
    {
        using namespace vela::files::removal;
        const auto trash = path("fake-trash");
        write(trash + "/files/file", "old");
        write(trash + "/info/file.trashinfo", "metadata");
        write(trash + "/info/late.trashinfo", "new record");
        write(trash + "/files/other", "data");
        const auto plan = trashContents(trash);
        std::atomic_bool stop { false };
        auto confirmed = confirm(plan, stop);
        QCOMPARE(confirmed.accepted.size(), 3);
        write(trash + "/files/new", "late arrival");
        write(trash + "/files/late", "late file");
        QVERIFY(QFile::rename(trash + "/files/file", path("elsewhere")));
        write(trash + "/files/file", "replacement");
        execute(std::move(confirmed), trash, stop, [](qsizetype, const QString&) {});
        QCOMPARE(read(trash + "/files/file"), QByteArray("replacement"));
        QCOMPARE(read(trash + "/info/file.trashinfo"), QByteArray("metadata"));
        QCOMPARE(read(trash + "/files/late"), QByteArray("late file"));
        QCOMPARE(read(trash + "/info/late.trashinfo"), QByteArray("new record"));
        QCOMPARE(read(trash + "/files/new"), QByteArray("late arrival"));
        QVERIFY(!QFileInfo::exists(trash + "/files/other"));
    }

    void emptyTrashRemovesFilesAndMetadata()
    {
        const QString trash = path("fake-trash");
        write(trash + "/files/file.txt", "old");
        write(trash + "/files/folder/nested.txt", "old");
        write(trash + "/info/file.txt.trashinfo", "[Trash Info]\\n");
        write(trash + "/info/folder.trashinfo", "[Trash Info]\\n");
        write(trash + "/info/orphan.trashinfo", "[Trash Info]\\n");
        write(path("outside.txt"), "keep");
        QVERIFY(QFile::link(path("outside.txt"), trash + "/files/link"));

        using namespace vela::files::removal;
        const auto plan = trashContents(trash);
        QCOMPARE(plan.targets.size(), 4);
        std::atomic_bool stop { false };
        const auto results = execute(confirm(plan, stop), trash, stop, [](qsizetype, const QString&) {});
        for (const auto& result : results) {
            QCOMPARE(result.status, Status::Deleted);
        }
        QCOMPARE(read(path("outside.txt")), QByteArray("keep"));
        QVERIFY(QDir(trash + "/files").isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden));
        QVERIFY(QDir(trash + "/info").isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden));
        QVERIFY(trashContents(trash).targets.isEmpty());
    }

    // Copying a special file (FIFO) must fail cleanly rather than hanging the worker thread or holding DeviceLocks.
    void copySpecialFileDoesNotHang()
    {
        QVERIFY(QDir().mkpath(path("a/tree")));
        QVERIFY(QDir().mkpath(path("b")));
        const QString fifo = path("a/tree/pipe");
        QCOMPARE(::mkfifo(QFile::encodeName(fifo).constData(), 0600), 0);

        const QString error = transfer({ path("a/tree") }, path("b"), 1);
        QVERIFY2(!error.isEmpty(), "copying a FIFO must fail cleanly");
        QCOMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(leftovers(m_dir->path()).isEmpty());
    }

    void isImageAndLoadPreviewOnFifoDoNotHang()
    {
        const QString fifo = path("pipe");
        QCOMPARE(::mkfifo(QFile::encodeName(fifo).constData(), 0600), 0);
        QVERIFY(!m_ops->isImage(fifo));

        QSignalSpy preview(m_ops, &FileOps::previewReady);
        m_ops->loadPreview(fifo, QStringLiteral("preview"));
        QVERIFY(preview.wait(5000));
        const QVariantMap res = preview.first().at(2).toMap();
        QVERIFY(!res.value(QStringLiteral("isImage")).toBool());
        QVERIFY(res.value(QStringLiteral("text")).toString().isEmpty());

        // Async text preview works on regular text files.
        const QString note = path("note.txt");
        write(note, "hello\tworld\n");
        preview.clear();
        m_ops->loadPreview(note, QStringLiteral("preview"));
        QVERIFY(preview.wait(5000));
        QCOMPARE(
            preview.first().at(2).toMap().value(QStringLiteral("text")).toString(), QStringLiteral("hello    world\n"));
    }

    void symlinkIntoSelfRefused()
    {
        write(path("real/inside.txt"), "data");
        QVERIFY(QDir().mkpath(path("real/sub")));
        QVERIFY(QFile::link(path("real"), path("alias")));

        const QString error = transfer({ path("real") }, path("alias/sub"), 1);
        QVERIFY2(!error.isEmpty(), "copying a folder into itself via a symlink must be refused");
        QVERIFY(!QFileInfo::exists(path("real/sub/real")));
    }

    void brokenSymlinkConflictAndUniqueName()
    {
        write(path("a/item.txt"), "new");
        QVERIFY(QDir().mkpath(path("b")));
        QVERIFY(QFile::link(path("does-not-exist"), path("b/item.txt")));

        // uniqueNameIn must avoid colliding with a broken symlink.
        QCOMPARE(uniqueNameIn(path("b"), QStringLiteral("item.txt")), QStringLiteral("item (2).txt"));

        // requestTransfer must detect the broken symlink as a conflict.
        QSignalSpy conflictSpy(m_ops, &FileOps::conflict);
        m_policy = QStringLiteral("keep");
        QCOMPARE(transfer({ path("a/item.txt") }, path("b"), 1), QString());
        QCOMPARE(conflictSpy.count(), 1);
        QVERIFY(QFileInfo(path("b/item.txt")).isSymLink());
        QCOMPARE(read(path("b/item (2).txt")), QByteArray("new"));
    }

    void cutClipboardKeptOnConflictCancel()
    {
        write(path("a/doc.txt"), "new");
        write(path("b/doc.txt"), "old");

        m_ops->cut({ path("a/doc.txt") });
        QVERIFY(m_ops->canPaste());
        QVERIFY(m_ops->cutPaths().contains(path("a/doc.txt")));

        // Cancelling the conflict dialog must preserve the cut clipboard.
        m_policy = QStringLiteral("cancel");
        QSignalSpy conflictSpy(m_ops, &FileOps::conflict);
        m_ops->paste(path("b"));
        QCOMPARE(conflictSpy.count(), 1);
        QVERIFY(m_ops->canPaste());
        QVERIFY(m_ops->cutPaths().contains(path("a/doc.txt")));
        QCOMPARE(read(path("a/doc.txt")), QByteArray("new"));
        QCOMPARE(read(path("b/doc.txt")), QByteArray("old"));

        // Confirming "replace" clears the cut clipboard and completes the move.
        m_policy = QStringLiteral("replace");
        m_ops->paste(path("b"));
        QTRY_VERIFY(m_ops->activeJobCount() == 0 && !QFileInfo::exists(path("a/doc.txt")));
        QVERIFY(!m_ops->canPaste());
        QCOMPARE(read(path("b/doc.txt")), QByteArray("new"));
    }

    void queuedPasteChecksDestination_data()
    {
        QTest::addColumn<QString>("phase");
        QTest::newRow("prompt") << QStringLiteral("prompt");
        QTest::newRow("queued") << QStringLiteral("queued");
        QTest::newRow("publishing") << QStringLiteral("publishing");
    }

    void queuedPasteChecksDestination()
    {
        QFETCH(QString, phase);
        const auto source = path("source/doc");
        const auto folder = path("target");
        const auto old = path("saved");
        const auto swap = [&] { return QDir().rename(folder, old) && QDir().mkdir(folder); };
        write(source, "source");
        write(folder + "/doc", "old");
        disconnect(m_ops, &FileOps::conflict, this, nullptr);
        QSignalSpy asked(m_ops, &FileOps::conflict);
        QSignalSpy errors(m_ops, &FileOps::failed);
        const bool copy = phase == "publishing";
        if (copy) {
            m_ops->copy({ source });
            fault.beforeDataSync = [&](int fd) {
                fault.inserted = swap();
                return __real_fdatasync(fd);
            };
        } else {
            m_ops->cut({ source });
        }
        m_ops->paste(folder);
        QCOMPARE(asked.size(), 1);
        auto gate = std::make_shared<SyncGate>();
        const auto resume = qScopeGuard([&] { gate->resume.release(); });
        if (phase == "queued") {
            m_ops->m_transferPool.setMaxThreadCount(1);
            m_ops->m_transferPool.start([gate] {
                gate->waiting.release();
                if (!gate->resume.tryAcquire(1, 15000)) {
                    gate->timedOut = true;
                }
            });
            QVERIFY(gate->waiting.tryAcquire(1, 5000));
        } else if (phase == "prompt") {
            QVERIFY(swap());
        }
        m_ops->resolveConflict(QStringLiteral("replace"));
        if (phase == "queued") {
            QVERIFY(swap());
            gate->resume.release();
        }
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(!gate->timedOut);
        QVERIFY(!copy || fault.inserted);
        QCOMPARE(read(source), QByteArray("source"));
        QCOMPARE(read(old + "/doc"), QByteArray("old"));
        QVERIFY(!QFileInfo::exists(folder + "/doc"));
        QVERIFY(!errors.isEmpty()
            || (!m_ops->jobs().isEmpty() && !m_ops->jobs().constLast().toMap().value("error").toString().isEmpty()));
        if (!copy) {
            QVERIFY(m_ops->cutPaths().contains(source));
        }
    }

    void renamedAtPublication()
    {
        const auto source = path("source/doc");
        const auto folder = path("target");
        const auto old = path("saved");
        write(source, "source");
        QVERIFY(QDir().mkdir(folder));
        fault.beforePublication = [this, folder, old] {
            if (!fault.inserted) {
                fault.inserted = QDir().rename(folder, old) && QDir().mkdir(folder)
                    && createConcurrentFile(QFile::encodeName(folder + "/doc"));
            }
        };
        QSignalSpy created(m_ops, &FileOps::created);
        m_ops->cut({ source });
        m_ops->paste(folder);
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(fault.inserted);
        QCOMPARE(read(folder + "/doc"), QByteArray("concurrent"));
        QCOMPARE(read(old + "/doc"), QByteArray("source"));
        QVERIFY(!m_ops->cutPaths().contains(source));
        write(source, "unrelated");
        m_ops->paste(folder);
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QCOMPARE(read(source), QByteArray("unrelated"));
        QCOMPARE(created.size(), 0);
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void swapAfterPublish_data()
    {
        QTest::addColumn<int>("action");
        QTest::addColumn<bool>("batch");
        QTest::newRow("cut") << 2 << false;
        QTest::newRow("copy") << 1 << false;
        QTest::newRow("later-move") << 2 << true;
        QTest::newRow("later-copy") << 1 << true;
    }

    void swapAfterPublish()
    {
        QFETCH(int, action);
        QFETCH(bool, batch);
        const auto first = path("a/file");
        const auto last = path("a/other");
        const auto output = path("b/file");
        write(first, "one");
        write(last, "two");
        QVERIFY(QDir().mkdir(path("b")));
        fault.afterRename = [this, output, batch](const char*, const char* name, unsigned) {
            if (!fault.inserted && QFile::decodeName(name) == (batch ? path("b/other") : output)) {
                fault.inserted =
                    __real_rename(QFile::encodeName(output).constData(), QFile::encodeName(path("saved")).constData())
                        == 0
                    && createConcurrentFile(QFile::encodeName(output));
            }
        };
        QSignalSpy created(m_ops, &FileOps::created);
        QStringList items { first };
        if (batch) items.append(last);
        const QString error = transfer(items, path("b"), action);
        QVERIFY(fault.inserted);
        if (!batch) {
            QVERIFY(!error.isEmpty());
            QVERIFY(m_ops->undoText().isEmpty());
            QCOMPARE(created.size(), 0);
        } else {
            QCOMPARE(created.size(), 1);
            QVERIFY(created.at(0).at(3).toString() != vela::files::removal::entryKey(output));
            m_ops->undo();
            QTRY_COMPARE(m_ops->activeJobCount(), 0);
            QVERIFY(!QFileInfo::exists(path("b/other")));
        }
        QCOMPARE(read(output), "concurrent");
        QCOMPARE(read(path("saved")), "one");
        QCOMPARE(QFileInfo::exists(first), action == 1);
    }

    void swappedMoveSource()
    {
        const auto source = path("a/file");
        write(source, "original");
        QVERIFY(QDir().mkdir(path("b")));
        fault.beforePublication = [this, source] {
            if (!fault.inserted) {
                fault.inserted =
                    __real_rename(QFile::encodeName(source).constData(), QFile::encodeName(path("saved")).constData())
                        == 0
                    && createConcurrentFile(QFile::encodeName(source));
            }
        };
        m_ops->cut({ source });
        m_ops->paste(path("b"));
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(fault.inserted);
        // The syscall succeeded, but ownership cannot be inferred. No
        // second rename may relocate a racing writer at the destination.
        QCOMPARE(read(path("b/file")), "concurrent");
        QCOMPARE(read(path("saved")), "original");
        QVERIFY(!m_ops->jobs().constLast().toMap().value("error").toString().isEmpty());
        QVERIFY(m_ops->undoText().isEmpty());
        QVERIFY(!m_ops->cutPaths().contains(source));
    }

    void partialCutIsRetired()
    {
        const auto source = path("a/folder");
        const auto missing = path("a/file");
        write(source + "/doc", "content");
        write(missing, "other");
        write(path("b/folder/existing"), "keep");
        disconnect(m_ops, &FileOps::conflict, this, nullptr);
        QSignalSpy asked(m_ops, &FileOps::conflict);
        m_ops->cut({ source, missing });
        m_ops->paste(path("b"));
        QTRY_COMPARE(asked.size(), 1);
        QVERIFY(QFile::remove(missing));
        m_ops->resolveConflict("replace");
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QCOMPARE(read(path("b/folder/doc")), "content");
        QVERIFY(!QFileInfo::exists(source));
        QVERIFY(!m_ops->cutPaths().contains(source));
    }

    void latePasteDelivery_data()
    {
        QTest::addColumn<QString>("phase");
        QTest::newRow("queued") << QStringLiteral("queued");
        QTest::newRow("undo") << QStringLiteral("undo");
        QTest::newRow("same-parent") << QStringLiteral("same-parent");
    }

    void latePasteDelivery()
    {
        QFETCH(QString, phase);
        const auto folder = path("target");
        const auto source = path("a/file");
        const auto output = folder + "/file";
        write(source, "source");
        QVERIFY(QDir().mkdir(folder));
        QSignalSpy created(m_ops, &FileOps::created);
        m_ops->copy({ source });
        m_ops->paste(folder);
        if (phase == "queued") {
            QVERIFY(m_ops->m_transferPool.waitForDone(5000));
        } else {
            QTRY_COMPARE(m_ops->activeJobCount(), 0);
            QCOMPARE(created.size(), 1);
            QVERIFY(!m_ops->undoText().isEmpty());
        }
        QCOMPARE(read(output), QByteArray("source"));
        if (phase == "same-parent") {
            QVERIFY(QFile::rename(output, path("saved")));
        } else {
            QVERIFY(QDir().rename(folder, path("saved")));
        }
        write(output, "keep");
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        if (phase == "queued") {
            QCOMPARE(created.size(), 0);
            QVERIFY(m_ops->undoText().isEmpty());
        }
        m_ops->undo();
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QCOMPARE(read(output), QByteArray("keep"));
    }

    void destinationReplacedDuringSourceClaim_data()
    {
        QTest::addColumn<bool>("fallback");
        QTest::newRow("link") << false;
        QTest::newRow("copy") << true;
    }

    void destinationReplacedDuringSourceClaim()
    {
        QFETCH(bool, fallback);
        const auto source = path("a/file");
        const auto output = path("b/file");
        write(source, "source");
        write(output, "old");
        write(path("writer"), "latest save");
        fault.linkError = fallback ? EOPNOTSUPP : 0;
        fault.afterRename = [this, output](const char* from, const char*, unsigned flags) {
            if (flags == RENAME_NOREPLACE && !fault.swapped && QByteArrayView(from) == "file") {
                fault.swapped =
                    __real_rename(QFile::encodeName(path("writer")).constData(), QFile::encodeName(output).constData())
                    == 0;
            }
        };
        const auto error = transfer({ source }, path("b"), 2);
        QVERIFY(fault.swapped);
        QCOMPARE(read(output), "latest save");
        QCOMPARE(read(source), "source");
        QVERIFY(!error.isEmpty());
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void copiedSourceReplacedDuringCleanup_data()
    {
        QTest::addColumn<QString>("phase");
        for (const char* phase : { "before-claim", "before-unlink", "rollback-collision", "unlink-failure" }) {
            QTest::newRow(phase) << QString::fromLatin1(phase);
        }
    }

    void copiedSourceReplacedDuringCleanup()
    {
        QFETCH(QString, phase);
        const auto source = path("a/file");
        const auto output = path("b/file");
        const auto before = QFile::encodeName(source);
        const auto writer = QFile::encodeName(path("writer"));
        write(source, "source");
        write(output, "old");
        write(path("writer"), "latest save");
        fault.linkError = EOPNOTSUPP;
        const auto save = [this, writer, before](const char* name) {
            if (!fault.swapped && (QByteArrayView(name) == "file" || before == name)) {
                fault.swapped = __real_rename(writer.constData(), before.constData()) == 0;
            }
        };
        if (phase == "before-claim" || phase == "rollback-collision") {
            fault.beforeClaim = save;
        }
        if (phase == "rollback-collision") {
            fault.afterRename = [this, before](const char* from, const char*, unsigned) {
                if (fault.swapped && QByteArrayView(from) == "file") {
                    createConcurrentFile(before);
                }
            };
        }
        fault.beforeUnlink = [phase, save, before](const char* name) {
            if (phase == "before-unlink") {
                save(name);
            }
            return phase != "unlink-failure" || (QByteArrayView(name) != "file" && before != name);
        };
        const auto error = transfer({ source }, path("b"), 2);
        QVERIFY(fault.inserted);
        QCOMPARE(read(output), "source");
        if (phase == "rollback-collision") {
            QCOMPARE(read(source), "concurrent");
            const auto folders = vela::files::removal::recoveryFolders();
            const auto stage = std::find_if(
                folders.cbegin(), folders.cend(), [&](const QString& folder) { return folder.startsWith(path("a/")); });
            QVERIFY(stage != folders.cend());
            QCOMPARE(read(*stage + "/files/file"), "latest save");
            QVERIFY(error.contains(*stage));
        } else if (phase == "unlink-failure") {
            QCOMPARE(read(source), "source");
        } else {
            QVERIFY(fault.swapped);
            QCOMPARE(read(source), "latest save");
        }
        QVERIFY(!error.isEmpty());
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void moveReplacingFile_data()
    {
        QTest::addColumn<QString>("kind");
        for (auto kind : { "unreadable", "link", "fifo", "shared", "writer", "source-writer", "two-writers", "fallback",
                 "no-exchange" }) {
            QTest::newRow(kind) << QString::fromLatin1(kind);
        }
    }

    void moveReplacingFile()
    {
        QFETCH(QString, kind);
        const auto source = path("a/file");
        const auto output = path("b/file");
        const auto before = QFile::encodeName(source);
        const auto after = QFile::encodeName(output);
        QVERIFY(QDir().mkpath(path("a")));
        write(output, "old");
        if (kind == "link") {
            QVERIFY(::symlink("../missing", before.constData()) == 0);
        } else if (kind == "fifo") {
            QVERIFY(::mkfifo(before.constData(), 0600) == 0);
        } else {
            write(source, "source");
        }
        bool attribute = false;
        if (kind == "unreadable") {
            attribute = ::setxattr(before.constData(), "user.vela", "ok", 2, 0) == 0;
            QVERIFY(::chmod(before.constData(), 0) == 0);
        } else if (kind == "shared") {
            QVERIFY(::link(before.constData(), QFile::encodeName(path("a/alias")).constData()) == 0);
        } else if (kind == "writer" || kind == "source-writer" || kind == "two-writers") {
            write(path("other"), "writer");
            const auto replace = [this, other = QFile::encodeName(path("other"))](const QByteArray& name) {
                if (!fault.inserted) {
                    fault.inserted = __real_rename(other.constData(), name.constData()) == 0;
                }
            };
            if (kind == "writer") {
                fault.beforePublication = [after, replace] { replace(after); };
            } else {
                fault.beforeClaim = [before, replace](const char* name) {
                    if (QByteArray(name) == "file") {
                        replace(before);
                    }
                };
                if (kind == "two-writers") {
                    fault.afterRename = [before](const char* from, const char*, unsigned) {
                        if (QByteArrayView(from) == "file") {
                            createConcurrentFile(before);
                        }
                    };
                }
            }
        } else if (kind == "fallback") {
            fault.linkError = EOPNOTSUPP;
        } else if (kind == "no-exchange") {
            exchangeError = EINVAL;
        }
        const auto reset = qScopeGuard([] { exchangeError = 0; });
        struct stat original { };
        QCOMPARE(::lstat(before.constData(), &original), 0);
        const QString error = transfer({ source }, path("b"), 2);
        if (kind == "two-writers") {
            QCOMPARE(read(source), "concurrent");
            QCOMPARE(read(output), "source");
            const auto folders = vela::files::removal::recoveryFolders();
            const auto stage = std::find_if(
                folders.cbegin(), folders.cend(), [&](const QString& folder) { return folder.startsWith(path("a/")); });
            QVERIFY(stage != folders.cend());
            QCOMPARE(read(*stage + "/files/file"), "writer");
            QVERIFY(error.contains(*stage));
            QVERIFY(m_ops->undoText().isEmpty());
            return;
        }
        QVERIFY(leftovers(m_dir->path()).isEmpty());
        struct stat item { };
        if (kind == "no-exchange" || kind == "writer") {
            if (kind == "writer") {
                QVERIFY(fault.inserted);
            }
            QVERIFY(!error.isEmpty());
            QCOMPARE(read(output), kind == "writer" ? QByteArray("writer") : QByteArray("old"));
            QCOMPARE(::lstat(before.constData(), &item), 0);
            QVERIFY(m_ops->undoText().isEmpty());
        } else if (kind == "source-writer") {
            QVERIFY(fault.inserted);
            QVERIFY(!error.isEmpty());
            QCOMPARE(read(source), "writer");
            QVERIFY(m_ops->undoText().isEmpty());
            QCOMPARE(::lstat(after.constData(), &item), 0);
        } else {
            QCOMPARE(error, QString());
            QCOMPARE(::lstat(before.constData(), &item), -1);
            QCOMPARE(::lstat(after.constData(), &item), 0);
            if (kind == "fallback") {
                QVERIFY(fault.inserted);
                QCOMPARE(read(output), "source");
                return;
            }
        }
        QCOMPARE(item.st_ino, original.st_ino);
        QCOMPARE(item.st_mode, original.st_mode);
        QCOMPARE(item.st_nlink, original.st_nlink);
        if (!error.isEmpty()) {
            return;
        }
        m_ops->undo();
        QTRY_VERIFY(::lstat(before.constData(), &item) == 0);
        QCOMPARE(item.st_ino, original.st_ino);
        if (attribute) {
            QVERIFY(::chmod(before.constData(), 0600) == 0);
            char bytes[2] = {};
            QCOMPARE(::getxattr(before.constData(), "user.vela", bytes, 2), 2);
            QCOMPARE(QByteArray(bytes, 2), "ok");
        }
    }

    void retainedOldFileIsReported()
    {
        if (::geteuid() == 0) {
            QSKIP("permissions do not prevent root from removing files");
        }
        write(path("a/file"), "source");
        write(path("b/file"), "old");
        const auto folder = QFile::encodeName(path("b"));
        const auto restore = qScopeGuard([&] { ::chmod(folder.constData(), 0700); });
        fault.afterRename = [this, folder](const char*, const char*, unsigned flags) {
            if (flags == RENAME_EXCHANGE) {
                fault.inserted = ::chmod(folder.constData(), 0500) == 0;
            }
        };
        const auto error = transfer({ path("a/file") }, path("b"), 2);
        QVERIFY(fault.inserted);
        const auto retained = leftovers(path("b"));
        QCOMPARE(retained.size(), 1);
        QCOMPARE(error,
            QCoreApplication::translate("Files", "Replaced %1, but couldn't remove the old item at %2")
                .arg(path("b/file"), retained.first()));
        QCOMPARE(read(retained.first()), "old");
        QCOMPARE(read(path("a/file")), "source");
        QCOMPARE(read(path("b/file")), "source");
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void moveRollbackWithoutSource_data()
    {
        QTest::addColumn<bool>("cancel");
        QTest::newRow("cancel") << true;
        QTest::newRow("source-changed") << false;
    }

    void moveRollbackWithoutSource()
    {
        QFETCH(bool, cancel);
        const auto source = path("a/file");
        const auto output = path("b/file");
        write(source, "source");
        write(output, "old");
        write(path("other"), "replacement");
        const auto gate = std::make_shared<SyncGate>();
        fault.afterRename = [this, gate](const char*, const char*, unsigned flags) {
            if (flags == RENAME_EXCHANGE && ++gate->arrivals == 1) {
                gate->waiting.release();
                fault.inserted = gate->resume.tryAcquire(1, 10000);
            }
        };
        const auto unblock = qScopeGuard([gate] { gate->resume.release(); });
        m_ops->drop({ QUrl::fromLocalFile(source).toString() }, path("b"), 2);
        QVERIFY(QTest::qWaitFor([&] { return gate->waiting.tryAcquire(); }, 5000));
        QCOMPARE(__real_rename(QFile::encodeName(path("other")).constData(), QFile::encodeName(source).constData()), 0);
        write(output, "edited");
        if (cancel) {
            m_ops->cancelJob(m_ops->jobs().constLast().toMap().value("id").toInt());
        }
        gate->resume.release();
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(fault.inserted);
        QCOMPARE(read(source), "replacement");
        QCOMPARE(read(output), "old");
        const auto kept = leftovers(m_dir->path());
        QCOMPARE(kept.size(), 1);
        QCOMPARE(read(kept.first()), "edited");
        QVERIFY(m_ops->jobs().constLast().toMap().value("error").toString().contains(kept.first()));
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void cancelFileExchange_data()
    {
        QTest::addColumn<int>("action");
        QTest::addColumn<bool>("edit");
        QTest::newRow("move") << 2 << false;
        QTest::newRow("copy") << 1 << false;
        QTest::newRow("edited-copy") << 1 << true;
    }

    void cancelFileExchange()
    {
        QFETCH(int, action);
        QFETCH(bool, edit);
        write(path("a/file"), "source");
        write(path("b/file"), "old");
        const auto gate = std::make_shared<SyncGate>();
        fault.afterRename = [this, gate](const char*, const char*, unsigned flags) {
            if (flags == RENAME_EXCHANGE && ++gate->arrivals == 1) {
                gate->waiting.release();
                fault.inserted = gate->resume.tryAcquire(1, 10000);
            }
        };
        const auto unblock = qScopeGuard([gate] { gate->resume.release(); });
        m_ops->drop({ QUrl::fromLocalFile(path("a/file")).toString() }, path("b"), action);
        QVERIFY(QTest::qWaitFor([&] { return gate->waiting.tryAcquire(); }, 5000));
        if (edit) {
            write(path("b/file"), "edited");
        }
        m_ops->cancelJob(m_ops->jobs().constLast().toMap().value("id").toInt());
        gate->resume.release();
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(fault.inserted);
        QCOMPARE(read(path("a/file")), "source");
        QCOMPARE(read(path("b/file")), "old");
        const auto kept = leftovers(m_dir->path());
        if (edit) {
            QCOMPARE(kept.size(), 1);
            QCOMPARE(read(kept.first()), "edited");
            QVERIFY(m_ops->jobs().constLast().toMap().value("error").toString().contains(kept.first()));
        } else {
            QVERIFY(kept.isEmpty());
        }
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void replacedAtPublication_data()
    {
        QTest::addColumn<bool>("move");
        QTest::newRow("cut") << true;
        QTest::newRow("copy") << false;
    }

    void replacedAtPublication()
    {
        QFETCH(bool, move);
        const auto source = path("a/file");
        const auto output = path("b/file");
        write(source, "source");
        write(output, "before");
        write(path("other"), "writer");
        fault.beforePublication = [this, output] {
            if (!fault.inserted) {
                fault.inserted =
                    __real_rename(QFile::encodeName(path("other")).constData(), QFile::encodeName(output).constData())
                    == 0;
            }
        };
        QSignalSpy created(m_ops, &FileOps::created);
        const QString error = transfer({ source }, path("b"), move ? 2 : 1);
        QVERIFY(fault.inserted);
        QCOMPARE(read(output), QByteArray("writer"));
        QCOMPARE(read(source), QByteArray("source"));
        QVERIFY(!error.isEmpty());
        QCOMPARE(created.size(), 0);
        QVERIFY(m_ops->undoText().isEmpty());
    }

    void replacedSourceWhileDeciding_data()
    {
        QTest::addColumn<int>("action");
        QTest::addColumn<bool>("replace");
        QTest::addColumn<bool>("nested");
        QTest::newRow("copy") << 1 << true << false;
        QTest::newRow("move") << 2 << true << false;
        QTest::newRow("unchanged-copy") << 1 << false << false;
        QTest::newRow("unchanged-move") << 2 << false << false;
        QTest::newRow("merge-copy") << 1 << true << true;
        QTest::newRow("merge-move") << 2 << true << true;
        QTest::newRow("unchanged-merge-copy") << 1 << false << true;
        QTest::newRow("unchanged-merge-move") << 2 << false << true;
    }

    void replacedSourceWhileDeciding()
    {
        QFETCH(int, action);
        QFETCH(bool, replace);
        QFETCH(bool, nested);
        const auto root = path(nested ? "a/tree" : "a/report");
        const auto source = nested ? path("a/tree/sub/report") : root;
        const auto destination = path(nested ? "b/tree/sub/report" : "b/report");
        write(source, "source");
        write(destination, "original");
        disconnect(m_ops, &FileOps::conflict, this, nullptr);
        QSignalSpy asked(m_ops, &FileOps::conflict);
        m_ops->drop({ QUrl::fromLocalFile(root).toString() }, path("b"), action);
        QTRY_COMPARE(asked.count(), 1);
        if (replace) {
            QVERIFY(QFile::rename(source, path("a/saved")));
            write(source, "replacement");
        }
        m_ops->resolveConflict(QStringLiteral("replace"));
        QTRY_VERIFY(m_ops->activeJobCount() == 0 && m_ops->jobs().size() == 1);
        QCOMPARE(read(destination), replace ? QByteArray("original") : QByteArray("source"));
        QCOMPARE(m_ops->jobs().constFirst().toMap().value("error").toString().isEmpty(), !replace);
        if (replace) {
            QCOMPARE(read(source), QByteArray("replacement"));
            QCOMPARE(read(path("a/saved")), QByteArray("source"));
            QVERIFY(m_ops->undoText().isEmpty());
        } else {
            QCOMPARE(QFile::exists(source), action == 1);
        }
    }

    void staleNewAndPasteDoNotRebind()
    {
        const auto folder = path("folder");
        const auto source = path("file");
        write(source, "source");
        QVERIFY(QDir().mkdir(folder));
        using namespace vela::files::removal;
        const QString key = directoryKey(directoryObject(folder));
        QVERIFY(!key.isEmpty());
        QVERIFY(QDir().rename(folder, path("saved")));
        QVERIFY(QDir().mkdir(folder));
        m_ops->cut({ source });
        m_ops->paste(folder, {}, key);
        m_ops->pasteLinks(folder, {}, key);
        m_ops->createFile(folder, {}, {}, key);
        m_ops->createFolder(folder, {}, key);
        m_ops->drop({ QUrl::fromLocalFile(source).toString() }, folder, 1, {}, key);
        QCOMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(m_ops->cutPaths().contains(source));
        QVERIFY(QDir(folder).isEmpty());
        QVERIFY(!m_ops->createFolder(folder, {}, directoryKey(directoryObject(folder))).isEmpty());
    }

    void confirmedCutPreservesNewClipboard()
    {
        write(path("a/doc.txt"), "new");
        write(path("b/doc.txt"), "old");
        disconnect(m_ops, &FileOps::conflict, this, nullptr);
        m_ops->cut({ path("a/doc.txt") });
        m_ops->paste(path("b"));
        QGuiApplication::clipboard()->setText(QStringLiteral("later"));
        m_ops->resolveConflict(QStringLiteral("replace"));
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QCOMPARE(read(path("b/doc.txt")), QByteArray("new"));
        QCOMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("later"));
    }

    void queuedConflictsBothResolved()
    {
        write(path("a/one.txt"), "new1");
        write(path("a/two.txt"), "new2");
        write(path("b/one.txt"), "old1");
        write(path("b/two.txt"), "old2");

        // Disconnect automatic conflict responder so both transfers queue up.
        disconnect(m_ops, &FileOps::conflict, this, nullptr);
        QSignalSpy conflicts(m_ops, &FileOps::conflict);

        m_ops->drop({ QUrl::fromLocalFile(path("a/one.txt")).toString() }, path("b"), 1);
        m_ops->drop({ QUrl::fromLocalFile(path("a/two.txt")).toString() }, path("b"), 1);
        // Only the first conflict is prompted immediately; the second is queued.
        QCOMPARE(conflicts.count(), 1);
        QCOMPARE(conflicts.at(0).at(1).toString(), QStringLiteral("one.txt"));

        m_ops->resolveConflict(QStringLiteral("replace"));
        // Resolving the first immediately prompts the second.
        QCOMPARE(conflicts.count(), 2);
        QCOMPARE(conflicts.at(1).at(1).toString(), QStringLiteral("two.txt"));

        m_ops->resolveConflict(QStringLiteral("keep"));
        QTRY_VERIFY(m_ops->activeJobCount() == 0 && m_ops->jobs().size() == 2);
        QCOMPARE(read(path("b/one.txt")), QByteArray("new1"));
        QCOMPARE(read(path("b/two.txt")), QByteArray("old2"));
        QCOMPARE(read(path("b/two (2).txt")), QByteArray("new2"));
    }

    void shortcutOwnership_data()
    {
        QTest::addColumn<QString>("what");
        for (auto what : { "batch", "new", "paste" }) {
            QTest::newRow(what) << QString::fromLatin1(what);
        }
    }

    void shortcutOwnership()
    {
        QFETCH(QString, what);
        const auto first = path("source/note.txt");
        const auto folder = what == "paste" ? path("dest") : path("source");
        write(first, "source");
        if (what == "paste") {
            QVERIFY(QDir().mkdir(folder));
        }
        QString originalKey;
        QString shortcut;
        auto replace = [&] {
            const auto contents = QDir(folder).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot);
            for (const auto& file : contents) {
                if (file.isSymLink()) {
                    shortcut = file.absoluteFilePath();
                    originalKey = vela::files::removal::entryKey(shortcut);
                    QVERIFY(QFile::remove(shortcut));
                    write(shortcut + "/mine", "later");
                    return;
                }
            }
            QFAIL("no link");
        };
        QSignalSpy created(m_ops, &FileOps::created);
        if (what == "batch") {
            // The second shortcut exceeds NAME_MAX. A competing writer
            // saves into the first name while the error is displayed.
            const auto second = path("source/") + QString(254, u'x');
            write(second, "also here");
            connect(m_ops, &FileOps::failed, this, replace, Qt::SingleShotConnection);
            m_ops->createLinks({ first, second });
        } else {
            connect(m_ops, &FileOps::undoChanged, this, replace, Qt::SingleShotConnection);
            if (what == "paste") {
                m_ops->copy({ first });
                m_ops->pasteLinks(folder);
            } else {
                m_ops->createLinks({ first });
            }
        }
        QVERIFY(!originalKey.isEmpty());
        QCOMPARE(created.size(), 1);
        m_ops->undo();
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QCOMPARE(read(shortcut + "/mine"), QByteArray("later"));
        QCOMPARE(created.first().at(3).toString(), originalKey);
    }

    void archiveStageChanged()
    {
        const auto input = path("dir/item.txt");
        const auto folder = path("dir");
        write(input, "item");
        fault.beforeStat = [this, folder, input, name = QFile::encodeName(input)](const char* entry) {
            if (name != entry) {
                return;
            }
            const auto paths = QDir(folder).entryList({ ".vela-archive-*" }, QDir::Hidden | QDir::Dirs);
            if (paths.isEmpty()) {
                return;
            }
            const auto stage = folder + "/" + paths.first();
            fault.inserted = QDir().rename(stage, path("previous")) && QFile::rename(input, path("saved"));
            if (fault.inserted) {
                write(stage + "/mine", "unrelated");
            }
        };
        m_ops->compress({ input }, "zip");
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(fault.inserted);
        const auto paths = QDir(folder).entryList({ ".vela-archive-*" }, QDir::Hidden | QDir::Dirs);
        QCOMPARE(paths.size(), 1);
        QCOMPARE(read(folder + "/" + paths.first() + "/mine"), QByteArray("unrelated"));
        QVERIFY(!QFileInfo::exists(path("dir/item.zip")));
    }

    void archivePublishedOnce_data()
    {
        QTest::addColumn<QString>("what");
        for (auto what : { "success", "failure", "cancel", "parent", "source" }) {
            QTest::newRow(what) << QString::fromLatin1(what);
        }
    }

    void archivePublishedOnce()
    {
        if (QStandardPaths::findExecutable(QStringLiteral("bsdtar")).isEmpty()) {
            QSKIP("bsdtar not available");
        }
        QFETCH(QString, what);
        const auto folder = path("dir");
        const auto input = path("dir/item.txt");
        const auto output = path("dir/item.tar");
        write(input, "source");
        auto wait = std::make_shared<QSemaphore>();
        const auto resume = qScopeGuard([&] { wait->release(); });
        m_ops->m_transferPool.setMaxThreadCount(1);
        m_ops->m_transferPool.start([wait] { wait->acquire(); });
        QSignalSpy created(m_ops, &FileOps::created);
        m_ops->compress({ input }, "tar", "menu");
        QCOMPARE(m_ops->activeJobCount(), 1);
        if (what == "parent") {
            QVERIFY(QDir().rename(folder, path("previous")));
            write(input, "another source");
        }
        if (QFileInfo::exists(output)) {
            QVERIFY(QFile::rename(output, path("reserved")));
        }
        write(output, "external save");
        if (what == "source") {
            QVERIFY(QFile::rename(input, path("previous")));
            write(input, "unrelated");
        } else if (what == "failure") {
            QVERIFY(QFile::remove(input));
        } else if (what == "cancel") {
            m_ops->cancelJob(m_ops->jobs().constLast().toMap().value("id").toInt());
        }
        wait->release();
        QTRY_COMPARE_WITH_TIMEOUT(m_ops->activeJobCount(), 0, 10000);
        QCOMPARE(read(output), "external save");
        if (what == "success") {
            QTRY_COMPARE(created.size(), 1);
            const auto archive = created.first().first().toString();
            QVERIFY(archive != output);
            QCOMPARE(created.first().at(2).toString(), "menu");
            QCOMPARE(created.first().at(3).toString(), vela::files::removal::entryKey(archive));
            QVERIFY(QFileInfo(archive).size() > 0);
        } else {
            QCOMPARE(created.size(), 0);
            QVERIFY(m_ops->undoText().isEmpty());
        }
        QTRY_VERIFY(QDir(folder).entryList({ ".vela-archive-*" }, QDir::Hidden | QDir::Dirs).isEmpty());
    }

    void archiveDuplicateNames_data()
    {
        QTest::addColumn<QString>("format");
        for (const char* format : { "zip", "tar", "7z" }) {
            QTest::newRow(format) << QString::fromLatin1(format);
        }
    }

    void archiveDuplicateNames()
    {
        QFETCH(QString, format);
        if (QStandardPaths::findExecutable(QStringLiteral("bsdtar")).isEmpty()) {
            QSKIP("bsdtar not available");
        }
        write(path("one/report.txt"), "first");
        write(path("two/report.txt"), "second");
        QSignalSpy created(m_ops, &FileOps::created);
        m_ops->compress({ path("one/report.txt"), path("two/report.txt") }, format);
        QVERIFY(created.wait(10000));
        const QString archive = created.takeFirst().constFirst().toString();
        write(path("one/report/mine"), "keep");
        m_ops->extractAll(archive);
        QVERIFY(created.wait(10000));
        const QString folder = created.takeFirst().constFirst().toString();
        QCOMPARE(read(folder + "/one/report.txt"), QByteArray("first"));
        QCOMPARE(read(folder + "/two/report.txt"), QByteArray("second"));
        QCOMPARE(read(path("one/report/mine")), QByteArray("keep"));
    }

    void cancelExtractionKeepsUserFiles()
    {
        if (QStandardPaths::findExecutable(QStringLiteral("bsdtar")).isEmpty()) {
            QSKIP("bsdtar not available");
        }
        // A FIFO keeps bsdtar waiting until the test cancels it.
        const QString archive = path("waiting.tar");
        QCOMPARE(::mkfifo(QFile::encodeName(archive).constData(), 0600), 0);
        m_ops->extractAll(archive);
        QTRY_VERIFY(!m_ops->jobs().constLast().toMap().value("current").toString().isEmpty());
        const QVariantMap job = m_ops->jobs().constLast().toMap();
        QCOMPARE(job.value("total").toDouble(), 0.0);
        const auto stages = [&] {
            return QDir(m_dir->path()).entryInfoList({ ".vela-extract-*" }, QDir::Hidden | QDir::Dirs);
        };
        QTRY_COMPARE(stages().size(), 1);
        const auto stage = stages().constFirst().absoluteFilePath();
        QTRY_VERIFY(QFileInfo(stage + "/contents").isDir());
        struct stat info { };
        QCOMPARE(::lstat(QFile::encodeName(stage).constData(), &info), 0);
        QCOMPARE(info.st_mode & (S_IRWXG | S_IRWXO), 0);
        QVERIFY(!QFileInfo::exists(path("waiting")));
        write(path("waiting/mine"), "keep");
        m_ops->cancelJob(job.value("id").toInt());
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QCOMPARE(read(path("waiting/mine")), QByteArray("keep"));
        QTRY_VERIFY(stages().isEmpty());
    }

    void createdKeepsRequestThroughConflictAndWorker()
    {
        QSignalSpy created(m_ops, &FileOps::created);
        const auto first = m_ops->createFolder(m_dir->path(), QStringLiteral("folder"));
        QVERIFY(!first.isEmpty());
        QCOMPARE(created.takeFirst().at(2).toString(), QStringLiteral("folder"));
        write(path("a/input.txt"), "new");
        write(first + QStringLiteral("/input.txt"), "old");
        m_ops->copy({ path("a/input.txt") });
        m_ops->paste(first, QStringLiteral("paste"));
        QTRY_COMPARE(created.size(), 1);
        const auto reply = created.takeFirst();
        QCOMPARE(reply.at(2).toString(), QStringLiteral("paste"));
        QVERIFY(!reply.at(1).toBool());
        QCOMPARE(read(reply.first().toString()), QByteArray("new"));
        m_ops->drop({ QUrl::fromLocalFile(path("a/input.txt")).toString() }, m_dir->path(), 1, QStringLiteral("drop"));
        QTRY_COMPARE(created.size(), 1);
        QCOMPARE(created.takeFirst().at(2).toString(), QStringLiteral("drop"));
    }

    void inlineRename_data()
    {
        QTest::addColumn<QString>("what");
        for (auto what : { "changed", "same-inode-in-new-parent", "link", "ordinary", "race" }) {
            QTest::newRow(what) << QString::fromLatin1(what);
        }
    }

    void inlineRename()
    {
        QFETCH(QString, what);
        using namespace vela::files::removal;
        const auto source = path("dir/file");
        const auto target = path("dir/!important");
        write(path("dir/other"), "content");
        if (what == "link") {
            QVERIFY(QFile::link(path("dir/other"), source));
        } else {
            write(source, "original");
        }
        const auto key = entryKey(source);
        if (what == "changed") {
            QVERIFY(QFile::rename(source, path("saved")));
            write(source, "changed");
        } else if (what == "same-inode-in-new-parent") {
            QVERIFY(QDir().rename(path("dir"), path("saved")));
            QVERIFY(QDir().mkdir(path("dir")));
            QVERIFY(
                ::link(QFile::encodeName(path("saved/file")).constData(), QFile::encodeName(source).constData()) == 0);
        } else if (what == "race") {
            fault.afterRename = [this, target](const char*, const char*, unsigned) {
                if (!fault.inserted) {
                    fault.inserted = __real_rename(QFile::encodeName(target).constData(),
                                         QFile::encodeName(path("saved")).constData())
                        == 0;
                    write(target, "new owner");
                }
            };
        }
        const auto result = m_ops->rename(source, "!important", key);
        if (what == "changed" || what == "same-inode-in-new-parent" || what == "race") {
            QVERIFY(!result.value("error").toString().isEmpty());
            QVERIFY(!result.value("retry").toBool());
            QVERIFY(m_ops->undoText().isEmpty());
            if (what == "race") {
                QVERIFY(fault.inserted);
                QCOMPARE(read(target), "new owner");
                QCOMPARE(read(path("saved")), "original");
            } else {
                QVERIFY(QFileInfo::exists(source));
                QVERIFY(!QFileInfo::exists(target));
            }
            return;
        }
        QCOMPARE(result.value("path").toString(), target);
        QCOMPARE(result.value("key").toString(), entryKey(target));
        QCOMPARE(QFileInfo(target).isSymLink(), what == "link");
        QVERIFY(!QFileInfo::exists(source));
        m_ops->undo();
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(QFileInfo::exists(source));
        QCOMPARE(read(path("dir/other")), "content");
    }

    void newFolderUndo_data()
    {
        QTest::addColumn<QString>("what");
        for (auto what : { "empty-again", "new-child", "replaced-folder" }) {
            QTest::newRow(what) << QString::fromLatin1(what);
        }
    }

    void newFolderUndo()
    {
        QFETCH(QString, what);
        const auto folder = m_ops->createFolder(m_dir->path());
        QVERIFY(!folder.isEmpty());
        QTest::qWait(12);
        const auto child = m_ops->createFile(folder, {});
        QVERIFY(QFileInfo::exists(child));
        m_ops->undo();
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(!QFileInfo::exists(child));
        if (what == "new-child") {
            write(folder + "/.new", "outside");
        } else if (what == "replaced-folder") {
            QVERIFY(QDir().rename(folder, path("previous")));
            QVERIFY(QDir().mkdir(folder));
        }
        m_ops->undo();
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QCOMPARE(QFileInfo::exists(folder), what != "empty-again");
        if (what == "new-child") {
            QCOMPARE(read(folder + "/.new"), "outside");
        }
    }

    void templateJob_data()
    {
        QTest::addColumn<QString>("what");
        for (auto what : { "source", "directory", "destination", "normal" }) {
            QTest::newRow(what) << QString::fromLatin1(what);
        }
    }

    void templateJob()
    {
        QFETCH(QString, what);
        const auto folder = path("destination");
        const auto source = path("source/example");
        const auto result = folder + "/example";
        QVERIFY(QDir().mkdir(folder));
        write(source, "source");
        const auto key = vela::files::removal::entryKey(source);
        auto paused = std::make_shared<QSemaphore>();
        const auto release = qScopeGuard([&] { paused->release(); });
        m_ops->m_metadataPool.start([paused] { paused->acquire(); });
        QSignalSpy created(m_ops, &FileOps::created);
        QSignalSpy failed(m_ops, &FileOps::failed);
        m_ops->createFile(folder, source, "edit", {}, key);
        QCOMPARE(m_ops->activeJobCount(), 1);
        QVERIFY(!QFileInfo::exists(result));
        if (what == "source") {
            QVERIFY(QFile::rename(source, path("previous")));
            write(source, "changed");
        } else if (what == "directory") {
            QVERIFY(QDir().rename(folder, path("previous")));
            QVERIFY(QDir().mkdir(folder));
        } else if (what == "destination") {
            write(result, "other");
        }
        paused->release();
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        if (what == "normal") {
            QCOMPARE(created.size(), 1);
            QCOMPARE(created.first().at(2).toString(), "edit");
            QCOMPARE(read(result), "source");
            QCOMPARE(failed.size(), 0);
        } else {
            QCOMPARE(created.size(), 0);
            QCOMPARE(failed.size(), 1);
            QVERIFY(m_ops->undoText().isEmpty());
            if (what == "destination") {
                QCOMPARE(read(result), "other");
            } else {
                QVERIFY(!QFileInfo::exists(result));
            }
        }
        QCOMPARE(QDir(folder).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden).size(),
            what == "normal" || what == "destination" ? 1 : 0);
    }

    void creationBindsOneEntry_data()
    {
        QTest::addColumn<QString>("kind");
        for (auto kind : { "document", "folder", "template" }) {
            QTest::newRow(kind) << QString::fromLatin1(kind);
        }
    }

    void creationBindsOneEntry()
    {
        QFETCH(QString, kind);
        using namespace vela::files::removal;
        QSignalSpy created(m_ops, &FileOps::created);
        const auto old = path("original");
        const auto source = path("source/example.txt");
        write(source, "from template");
        connect(
            m_ops, &FileOps::undoChanged, this,
            [this, old] {
                if (m_ops->m_undo.isEmpty()) {
                    return;
                }
                const auto original = m_ops->m_undo.constLast().created.constFirst();
                QVERIFY(QDir().rename(original, old));
                write(original, "new owner");
            },
            Qt::SingleShotConnection);
        if (kind == "folder") {
            m_ops->createFolder(m_dir->path());
        } else {
            m_ops->createFile(m_dir->path(), kind == "template" ? source : QString());
        }
        QTRY_COMPARE(created.size(), 1);
        const auto original = created.first().at(0).toString();
        QVERIFY(!original.isEmpty());
        QVERIFY(created.first().at(1).toBool());
        const auto key = created.first().at(3).toString();
        QVERIFY(!key.isEmpty());
        QVERIFY(key != entryKey(original));
        if (kind == "template") {
            QCOMPARE(read(old), "from template");
        }
        m_ops->undo();
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QCOMPARE(read(original), "new owner");
        QVERIFY(QFileInfo::exists(old));
    }

    void consecutiveUndo_data()
    {
        QTest::addColumn<QString>("what");
        for (auto what : { "rename", "trash", "moves", "links", "external-write" }) {
            QTest::newRow(what) << QString::fromLatin1(what);
        }
    }

    void consecutiveUndo()
    {
        QFETCH(QString, what);
        const auto first = m_ops->createFile(m_dir->path(), QString());
        QVERIFY(QFileInfo::exists(first));
        const auto name = QFileInfo(first).fileName();
        QTest::qWait(12);
        if (what == "links" || what == "moves") {
            QVERIFY(QDir().mkdir(path("b")));
            QVERIFY(QDir().mkdir(path("c")));
            QStringList items { first };
            if (what == "links") {
                QVERIFY(
                    ::link(QFile::encodeName(first).constData(), QFile::encodeName(path("alias")).constData()) == 0);
                items.append(path("alias"));
                fault.afterRename = [](const char*, const char*, unsigned) { QTest::qSleep(12); };
            }
            QSignalSpy created(m_ops, &FileOps::created);
            QCOMPARE(transfer(items, path("b"), 2), QString());
            QCOMPARE(created.size(), 1);
            QCOMPARE(created.first().at(3).toString(), vela::files::removal::entryKey(path("b/") + name));
            if (what == "moves") {
                QTest::qWait(12);
                QCOMPARE(transfer({ path("b/") + name }, path("c"), 2), QString());
                m_ops->undo();
            }
        } else if (what == "trash") {
            m_ops->trash({ first });
            QTRY_VERIFY(!QFileInfo::exists(first));
        } else if (what == "external-write") {
            write(first, "edit");
            m_ops->undo();
            QTRY_COMPARE(m_ops->activeJobCount(), 0);
            QCOMPARE(read(first), "edit");
            return;
        } else {
            QCOMPARE(m_ops->rename(first, "renamed", vela::files::removal::entryKey(first)).value("path").toString(),
                path("renamed"));
        }
        QTest::qWait(12);
        m_ops->undo();
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QVERIFY(QFileInfo::exists(first));
        if (what == "links") {
            QVERIFY(QFileInfo::exists(path("alias")));
        } else {
            m_ops->undo();
            QTRY_COMPARE(m_ops->activeJobCount(), 0);
            QVERIFY(!QFileInfo::exists(first));
        }
    }

    void undoOnlyTheOfferedStep()
    {
        const QString first = m_ops->createFolder(m_dir->path());
        const QString offered = m_ops->undoToken();
        const QString label = m_ops->undoText();
        const QString second = m_ops->createFolder(m_dir->path());
        const QString newer = m_ops->undoToken();
        QCOMPARE(m_ops->undoText(), label);
        QVERIFY(offered != newer);
        QVERIFY(!m_ops->undoOffered(offered));
        QCOMPARE(m_ops->undoToken(), newer);
        QVERIFY(m_ops->undoOffered(newer));
        QTRY_VERIFY(!QFileInfo::exists(second));
        QVERIFY(QFileInfo::exists(first));
        QVERIFY(!m_ops->undoOffered(newer));
        m_ops->undo();
        QTRY_VERIFY(!QFileInfo::exists(first));
    }

    void undoWhileTrashQueueChanges()
    {
        const QString folder = m_ops->createFolder(m_dir->path());
        const QString original = m_ops->undoToken();
        m_ops->trash({ path("missing-a") });
        const QString pending = m_ops->undoToken();
        m_ops->trash({ path("missing-b") });
        QVERIFY(!m_ops->undoOffered(original));
        QVERIFY(!m_ops->undoOffered(pending));
        QCOMPARE(m_ops->m_pendingTrash.size(), 2);
        QCOMPARE(m_ops->m_undo.size(), 1);
        QVERIFY(m_ops->undoOffered(m_ops->undoToken()));
        QCOMPARE(m_ops->m_pendingTrash.size(), 1);
        QTRY_VERIFY(m_ops->m_pendingTrash.isEmpty());
        QVERIFY(!m_ops->undoOffered(original));
        QVERIFY(QFileInfo::exists(folder));
        m_ops->undo();
        QTRY_VERIFY(!QFileInfo::exists(folder));
    }

    void failedTrashConsumesImmediateUndo()
    {
        write(path("a.txt"), "a");
        QCOMPARE(m_ops->rename(path("a.txt"), "b.txt", vela::files::removal::entryKey(path("a.txt")))
                     .value("path")
                     .toString(),
            path("b.txt"));
        m_ops->trash({ path("missing.txt") });
        m_ops->undo();
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QCoreApplication::processEvents();
        QCOMPARE(m_ops->undoText(), QStringLiteral("Rename"));
        QCOMPARE(read(path("b.txt")), QByteArray("a"));
    }

    void compressAcrossFoldersAndExtractManagedJob()
    {
        if (QStandardPaths::findExecutable(QStringLiteral("bsdtar")).isEmpty()) {
            QSKIP("bsdtar not available");
        }
        write(path("d1/alpha.txt"), "alpha");
        write(path("d2/beta.txt"), "beta");

        QSignalSpy createdSpy(m_ops, &FileOps::created);
        m_ops->compress({ path("d1/alpha.txt"), path("d2/beta.txt") }, QStringLiteral("tar"));
        QVERIFY(createdSpy.wait(10000));
        const QString archive = createdSpy.first().at(0).toString();
        QVERIFY(QFileInfo::exists(archive));
        QCOMPARE(m_ops->undoText(), QStringLiteral("Compress"));

        createdSpy.clear();
        m_ops->extractAll(archive);
        QVERIFY(createdSpy.wait(10000));
        const QString extracted = createdSpy.first().at(0).toString();
        const auto sibling = m_ops->createFolder(QFileInfo(extracted).absolutePath());
        QVERIFY(!sibling.isEmpty());
        QCOMPARE(QFile::permissions(extracted), QFile::permissions(sibling));
        QCOMPARE(read(extracted + QStringLiteral("/alpha.txt")), QByteArray("alpha"));
        QCOMPARE(read(extracted + QStringLiteral("/beta.txt")), QByteArray("beta"));

        // Corrupt archive fails cleanly and does not leave an empty target directory.
        write(path("bad.zip"), "not-a-zip");
        m_ops->extractAll(path("bad.zip"));
        QVERIFY(!m_ops->jobs().isEmpty());
        const int id = m_ops->jobs().constLast().toMap().value("id").toInt();
        QTRY_VERIFY(jobById(id).value("finished").toBool());
        QVERIFY(!jobById(id).value("error").toString().isEmpty());
        QVERIFY(!QFileInfo::exists(path("bad")));

        // Multi-folder compression with a leading-dash filename must not pass it as a flag.
        write(path("d3/-dash.txt"), "dash");
        write(path("d4/plain.txt"), "plain");
        createdSpy.clear();
        m_ops->compress({ path("d3/-dash.txt"), path("d4/plain.txt") }, QStringLiteral("tar"));
        QVERIFY(createdSpy.wait(10000));
        const QString dashArchive = createdSpy.first().at(0).toString();
        QVERIFY(QFileInfo::exists(dashArchive));
        createdSpy.clear();
        m_ops->extractAll(dashArchive);
        QVERIFY(createdSpy.wait(10000));
        const QString dashOut = createdSpy.first().at(0).toString();
        QCOMPARE(read(dashOut + QStringLiteral("/-dash.txt")), QByteArray("dash"));
        QCOMPARE(read(dashOut + QStringLiteral("/plain.txt")), QByteArray("plain"));
    }

    // Two compressions of the same items started together claim different
    // names, and bsdtar never reads "-C..." or "@..." file names as options.
    void concurrentCompressionsAndOptionLikeNames()
    {
        if (QStandardPaths::findExecutable(QStringLiteral("bsdtar")).isEmpty()) {
            QSKIP("bsdtar not available");
        }
        write(path("same/-Cetc"), "chdir");
        write(path("same/@list"), "at");
        write(path("same/plain"), "plain");
        const QStringList items { path("same/-Cetc"), path("same/@list"), path("same/plain") };

        QSignalSpy createdSpy(m_ops, &FileOps::created);
        m_ops->compress(items, QStringLiteral("tar"));
        m_ops->compress(items, QStringLiteral("tar"));
        QTRY_COMPARE_WITH_TIMEOUT(createdSpy.count(), 2, 10000);
        const QString first = createdSpy.at(0).at(0).toString();
        const QString second = createdSpy.at(1).at(0).toString();
        QVERIFY(first != second);

        for (const QString& archive : { first, second }) {
            createdSpy.clear();
            m_ops->extractAll(archive);
            QVERIFY(createdSpy.wait(10000));
            const QString out = createdSpy.first().at(0).toString();
            QCOMPARE(read(out + QStringLiteral("/-Cetc")), QByteArray("chdir"));
            QCOMPARE(read(out + QStringLiteral("/@list")), QByteArray("at"));
            QCOMPARE(read(out + QStringLiteral("/plain")), QByteArray("plain"));
        }
    }

    void copyOnlyDropNeverTrashes()
    {
        const auto previous = qgetenv("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] {
            if (previous.isNull())
                qunsetenv("XDG_DATA_HOME");
            else
                qputenv("XDG_DATA_HOME", previous);
        });
        qputenv("XDG_DATA_HOME", m_dir->path().toUtf8());
        const QString file = path("source/example");
        const QString bin = path("Trash/files");
        write(file, "keep");
        QVERIFY(QDir().mkpath(bin));
        QVERIFY(!m_ops->drop({ QUrl::fromLocalFile(file).toString() }, bin, 1));
        QVERIFY(!m_ops->drop({ QUrl::fromLocalFile(file).toString(), QUrl::fromLocalFile(path("missing")).toString() },
            m_dir->path(), 1));
        QVERIFY(m_ops->m_pendingTrash.isEmpty());
        QVERIFY(m_ops->jobs().isEmpty());
        QCOMPARE(read(file), QByteArray("keep"));
    }

    void dropModifiersMapToActions()
    {
        QCOMPARE(dropActionForModifiers(Qt::NoModifier), 0);
        QCOMPARE(dropActionForModifiers(Qt::ControlModifier), 1);
        QCOMPARE(dropActionForModifiers(Qt::ShiftModifier), 2);
        QCOMPARE(dropActionForModifiers(Qt::ControlModifier | Qt::ShiftModifier), 1);
        QCOMPARE(dropActionForModifiers(Qt::AltModifier), 0);
    }

    void skipSpecialRecords()
    {
        QTemporaryDir xdg;
        const QByteArray previous = qgetenv("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] { qputenv("XDG_DATA_HOME", previous); });
        qputenv("XDG_DATA_HOME", xdg.path().toUtf8());
        const auto item = xdg.filePath("Trash/files/value");
        const auto record = xdg.filePath("Trash/info/value.trashinfo");
        write(item, "a");
        write(record, "[Trash Info]\nPath=/other\n#" + QByteArray(65536, 'x'));
        using namespace vela::files::removal;
        Identity seen;
        QVERIFY(trashOriginalLocation(item, &seen).isEmpty());
        QCOMPARE(seen, identify(record));
        Plan plan;
        plan.targets.append({ item, identify(item), false, seen });
        std::atomic_bool stop { false };
        QCOMPARE(confirm(plan, stop).accepted.size(), 1);
        QVERIFY(QFile::remove(record));
        QVERIFY(confirm(plan, stop).accepted.isEmpty());
        QVERIFY(::mkfifo(QFile::encodeName(record).constData(), 0600) == 0);
        QVERIFY(m_ops->originalLocation(item).isEmpty());
    }

    void restorePublication_data()
    {
        QTest::addColumn<QString>("what");
        for (auto what :
            { "cross-links", "cross-nested", "cross-payload", "cross-metadata", "record-link", "record-cleanup" }) {
            QTest::newRow(what) << QString::fromLatin1(what);
        }
    }

    void restorePublication()
    {
        QFETCH(QString, what);
        QTemporaryDir xdg;
        QTemporaryDir remote(QStringLiteral("/dev/shm/vela-restore-XXXXXX"));
        const QByteArray previous = qgetenv("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] { qputenv("XDG_DATA_HOME", previous); });
        qputenv("XDG_DATA_HOME", xdg.path().toUtf8());
        const bool cross = what.startsWith("cross-");
        if (cross
            && (!remote.isValid()
                || vela::files::removal::directoryObject(xdg.path()).device
                    == vela::files::removal::directoryObject(remote.path()).device)) {
            QSKIP("requires two filesystems");
        }
        const auto item = xdg.filePath("Trash/files/payload");
        const auto record = xdg.filePath("Trash/info/payload.trashinfo");
        const auto output = (cross ? remote : xdg).filePath("result.txt");
        const auto info = [](const QString& name) {
            return "[Trash Info]\nPath=" + QUrl::toPercentEncoding(name, "/") + "\n";
        };
        const bool nested = what == "cross-nested";
        const auto source = nested ? item + "/child" : item;
        write(source, "original");
        write(record, info(output));
        QStringList selected { item };
        const auto other = item + "-two";
        const auto second = xdg.filePath("Trash/info/payload-two.trashinfo");
        const auto later = xdg.filePath("new");
        if (what == "cross-links" || nested) {
            QVERIFY(::link(QFile::encodeName(source).constData(), QFile::encodeName(other).constData()) == 0);
            write(second, info(output + ".second"));
            selected.append(other);
        } else if (what == "cross-payload") {
            write(later, "replacement");
            fault.oldLookup = QFile::encodeName(item);
            fault.lookupCountdown = 3; // size estimate, move check, first copied source
            fault.substituteDirectory = QFile::encodeName(later);
        } else if (what == "cross-metadata") {
            write(later, info(output + ".second"));
            fault.onSync = [later, record] {
                return __real_rename(QFile::encodeName(later).constData(), QFile::encodeName(record).constData()) == 0;
            };
        } else if (what == "record-link") {
            QVERIFY(QFile::rename(record, later));
            QVERIFY(QFile::link(later, record));
        } else {
            write(xdg.filePath("vela-files"), "not a directory");
            write(output, "already here");
        }

        QSignalSpy failed(m_ops, &FileOps::failed);
        m_ops->restoreFromTrash(selected);
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        if (what == "cross-links" || nested) {
            QCOMPARE(read(nested ? output + "/child" : output), QByteArray("original"));
            QCOMPARE(read(output + ".second"), QByteArray("original"));
            for (const auto& path : { item, other, record, second }) {
                QVERIFY(!QFileInfo::exists(path));
            }
        } else if (what == "cross-payload") {
            QVERIFY(fault.inserted);
            QCOMPARE(read(item), QByteArray("replacement"));
            QVERIFY(!QFileInfo::exists(output));
        } else if (what == "cross-metadata") {
            QVERIFY(fault.inserted);
            QCOMPARE(read(record), info(output + ".second"));
            QCOMPARE(read(item), QByteArray("original"));
        } else if (what == "record-link") {
            QCOMPARE(read(item), QByteArray("original"));
            QVERIFY(!QFileInfo::exists(output));
            QVERIFY(QFileInfo(record).isSymLink());
        } else {
            const auto placed = xdg.filePath("result (2).txt");
            QCOMPARE(read(placed), QByteArray("original"));
            QCOMPARE(read(record), info(output));
            QCOMPARE(failed.size(), 1);
            QVERIFY(failed.first().first().toString().contains(placed));
        }
    }

    void queuedBinCommand_data()
    {
        QTest::addColumn<QString>("what");
        for (auto what : { "delete", "restore", "record", "undo-record", "cross-source", "cross-record", "links" }) {
            QTest::newRow(what) << QString::fromLatin1(what);
        }
    }

    void queuedBinCommand()
    {
        QFETCH(QString, what);
        QTemporaryDir xdg;
        const QByteArray previous = qgetenv("XDG_DATA_HOME");
        const auto restore = qScopeGuard([&] { qputenv("XDG_DATA_HOME", previous); });
        qputenv("XDG_DATA_HOME", xdg.path().toUtf8());
        const auto local = xdg.filePath("chosen");
        const auto other = xdg.filePath("second");
        const auto trashed = xdg.filePath("Trash/files/chosen");
        const auto record = xdg.filePath("Trash/info/chosen.trashinfo");
        const bool cross = what.startsWith("cross-");
        QTemporaryDir remote(QStringLiteral("/dev/shm/vela-restore-XXXXXX"));
        const auto original = cross ? remote.filePath("result") : local;
        if (cross
            && (!remote.isValid()
                || vela::files::removal::directoryObject(xdg.path()).device
                    == vela::files::removal::directoryObject(remote.path()).device)) {
            QSKIP("requires two filesystems");
        }
        const auto displaced = xdg.filePath("previous");
        const auto replace = [&](const QString& name) {
            QVERIFY(QFile::rename(name, displaced));
            write(name,
                name == record ? QByteArray("[Trash Info]\nPath=") + QUrl::toPercentEncoding(original, "/") + "\n#new\n"
                               : QByteArray("new"));
        };
        auto paused = std::make_shared<QSemaphore>();
        const auto release = qScopeGuard([&] { paused->release(); });
        if (what == "links" || what == "undo-record") {
            write(local, "old");
            if (what == "links") {
                QVERIFY(::link(QFile::encodeName(local).constData(), QFile::encodeName(other).constData()) == 0);
                m_ops->trash({ local, other });
                QTRY_COMPARE(m_ops->activeJobCount(), 0);
                QVERIFY(!QFileInfo::exists(local) && !QFileInfo::exists(other));
                m_ops->undo();
                QTRY_COMPARE(m_ops->activeJobCount(), 0);
                QCOMPARE(read(local), QByteArray("old"));
                QCOMPARE(read(other), QByteArray("old"));
                return;
            }
            m_ops->trash({ local });
            QTRY_COMPARE(m_ops->activeJobCount(), 0);
            QVERIFY(QFileInfo::exists(trashed) && QFileInfo::exists(record));
            replace(record);
            m_ops->undo();
        } else {
            auto& pool = cross ? m_ops->m_restorePool : m_ops->m_metadataPool;
            pool.start([paused] { paused->acquire(); });
            if (what == "delete") {
                write(local, "old");
                m_ops->trash({ local });
                replace(local);
            } else {
                write(cross ? trashed + "/inside" : trashed, "old");
                write(record, "[Trash Info]\nPath=" + QUrl::toPercentEncoding(original, "/") + "\n");
                m_ops->restoreFromTrash({ trashed });
                if (cross) {
                    QTRY_COMPARE(m_ops->m_pendingCommands, 0);
                    QCOMPARE(m_ops->activeJobCount(), 1);
                }
                if (what.endsWith("record")) {
                    replace(record);
                } else if (cross) {
                    QVERIFY(QDir().rename(trashed, displaced));
                    write(trashed + "/inside", "new");
                } else {
                    replace(trashed);
                }
            }
            paused->release();
        }
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        if (what == "delete") {
            QCOMPARE(read(local), QByteArray("new"));
            QVERIFY(!QFileInfo::exists(trashed));
        } else {
            QVERIFY(!QFileInfo::exists(original));
            QVERIFY(QFileInfo::exists(record));
            QCOMPARE(read(cross ? trashed + "/inside" : trashed),
                what.endsWith("record") ? QByteArray("old") : QByteArray("new"));
            if (what.endsWith("record")) {
                QVERIFY(read(record).endsWith("#new\n"));
            }
        }
    }

    // Restore between two disks copies a folder back (QFile::rename copies
    // only files): under the name it had, not the one that kept it apart in
    // Trash/files.
    void crossDeviceRestoreUsesOriginalName()
    {
        const auto device = [](const QString& p) {
            struct stat st { };
            return ::stat(QFile::encodeName(p).constData(), &st) == 0 ? st.st_dev : dev_t(-1);
        };
        QTemporaryDir xdg;
        QTemporaryDir other(QStringLiteral("/dev/shm/vela-files-test-XXXXXX"));
        if (!other.isValid() || device(xdg.path()) == device(other.path())) {
            QSKIP("needs two filesystems (/dev/shm and the temporary folder)");
        }
        const QByteArray prevData = qgetenv("XDG_DATA_HOME");
        qputenv("XDG_DATA_HOME", xdg.path().toUtf8());

        const QString trashed = xdg.filePath(QStringLiteral("Trash/files/reports.2"));
        write(trashed + QStringLiteral("/q4.txt"), "report");
        const QString info = xdg.filePath(QStringLiteral("Trash/info/reports.2.trashinfo"));
        const QString original = other.filePath(QStringLiteral("reports"));
        write(info,
            "[Trash Info]\nPath=" + QUrl::toPercentEncoding(original, "/") + "\nDeletionDate=2026-12-11T10:00:00\n");

        const QString second = xdg.filePath(QStringLiteral("Trash/files/reports.3"));
        write(second + QStringLiteral("/q4.txt"), "older");
        const QString secondInfo = xdg.filePath(QStringLiteral("Trash/info/reports.3.trashinfo"));
        write(secondInfo, read(info));
        m_ops->restoreFromTrash({ trashed, second });
        QCOMPARE(m_ops->activeJobCount(), 1);
        QTRY_VERIFY(QFileInfo::exists(original) && m_ops->activeJobCount() == 0);
        QCOMPARE(read(original + QStringLiteral("/q4.txt")), QByteArray("report"));
        QVERIFY(!QFileInfo::exists(other.filePath(QStringLiteral("reports.2"))));
        QCOMPARE(read(other.filePath(QStringLiteral("reports (2)/q4.txt"))), QByteArray("older"));
        QVERIFY(!QFileInfo::exists(second) && !QFileInfo::exists(secondInfo));
        QTRY_VERIFY(!QFileInfo::exists(trashed) && !QFileInfo::exists(info));

        if (prevData.isEmpty()) {
            qunsetenv("XDG_DATA_HOME");
        } else {
            qputenv("XDG_DATA_HOME", prevData);
        }
    }

    // Ctrl+Z right after Delete undoes the deletion, even while it still runs,
    // not the step recorded before it.
    void undoRightAfterTrashUndoesTheTrash()
    {
        QTemporaryDir xdg;
        const QByteArray prevData = qgetenv("XDG_DATA_HOME");
        qputenv("XDG_DATA_HOME", xdg.path().toUtf8());

        write(path("ordered/a.txt"), "a");
        QCOMPARE(m_ops->rename(path("ordered/a.txt"), "b.txt", vela::files::removal::entryKey(path("ordered/a.txt")))
                     .value("path")
                     .toString(),
            path("ordered/b.txt"));
        const QString older = xdg.filePath(QStringLiteral("Trash/files/older"));
        write(older, "old");
        write(xdg.filePath(QStringLiteral("Trash/info/older.trashinfo")),
            "[Trash Info]\nPath=" + QUrl::toPercentEncoding(path("ordered/b.txt"), "/")
                + "\nDeletionDate=2026-12-11T10:00:00\n");
        m_ops->trash({ path("ordered/b.txt") });
        QCOMPARE(m_ops->undoText(), QStringLiteral("Delete"));
        const int id = m_ops->jobs().constLast().toMap().value("id").toInt();
        m_ops->undo();
        QCOMPARE(m_ops->undoText(), QStringLiteral("Rename"));
        QCOMPARE(m_ops->activeJobCount(), 2);
        m_ops->restoreFromTrash({ older });
        QCOMPARE(m_ops->activeJobCount(), 3);
        QTRY_VERIFY(jobById(id).value("finished").toBool());
        QVERIFY(jobById(id).value("error").toString().isEmpty());
        QTRY_COMPARE(m_ops->activeJobCount(), 0);
        QCOMPARE(read(path("ordered/b.txt")), QByteArray("a"));
        QCOMPARE(read(path("ordered/b (2).txt")), QByteArray("old"));
        QVERIFY(!QFileInfo::exists(path("ordered/a.txt")));
        QCOMPARE(m_ops->undoText(), QStringLiteral("Rename"));

        if (prevData.isEmpty()) {
            qunsetenv("XDG_DATA_HOME");
        } else {
            qputenv("XDG_DATA_HOME", prevData);
        }
    }

    void linksSubfoldersAndResolve()
    {
        const QString dir = path("browse");
        QVERIFY(QDir().mkpath(dir + QStringLiteral("/sub10")));
        QVERIFY(QDir().mkpath(dir + QStringLiteral("/sub2")));
        QVERIFY(QDir().mkpath(dir + QStringLiteral("/.hidden")));
        const QString doc = dir + QStringLiteral("/doc.txt");
        write(doc, "hello");

        // subfolders(): natural numeric sort, respects hidden flag.
        QCOMPARE(m_ops->subfolders(dir, false), (QStringList { QStringLiteral("sub2"), QStringLiteral("sub10") }));
        QCOMPARE(m_ops->subfolders(dir, true),
            (QStringList { QStringLiteral(".hidden"), QStringLiteral("sub2"), QStringLiteral("sub10") }));

        // resolve(): relative, file:// URL, home tilde and missing paths.
        QCOMPARE(m_ops->resolve(QStringLiteral("sub2"), dir), dir + QStringLiteral("/sub2"));
        QCOMPARE(m_ops->resolve(QUrl::fromLocalFile(dir).toString(), QString()), dir);
        QCOMPARE(m_ops->resolve(QStringLiteral("~"), dir), QDir::homePath());
        QCOMPARE(m_ops->resolve(QStringLiteral("does-not-exist"), dir), QString());

        // createLinks() and pasteLinks().
        QSignalSpy createdSpy(m_ops, &FileOps::created);
        m_ops->createLinks({ doc });
        QCOMPARE(createdSpy.count(), 1);
        const QString linkPath = createdSpy.first().at(0).toString();
        QVERIFY(m_ops->isLink(linkPath));
        QCOMPARE(m_ops->linkTarget(linkPath), doc);

        m_ops->copy({ doc });
        createdSpy.clear();
        m_ops->pasteLinks(dir + QStringLiteral("/sub2"));
        QCOMPARE(createdSpy.count(), 1);
        const QString pastedLink = createdSpy.first().at(0).toString();
        QVERIFY(m_ops->isLink(pastedLink));
        QCOMPARE(m_ops->linkTarget(pastedLink), doc);
    }

    void createRenameTrashRestoreAndUndo()
    {
        QTemporaryDir xdg;
        const QByteArray prevData = qgetenv("XDG_DATA_HOME");
        qputenv("XDG_DATA_HOME", xdg.path().toUtf8());

        const QString dir = path("work");
        QVERIFY(QDir().mkpath(dir));
        const QString createdFolder = m_ops->createFolder(dir);
        QVERIFY(QFileInfo(createdFolder).isDir());
        const QString createdFile = m_ops->createFile(dir, QString());
        QVERIFY(QFileInfo(createdFile).isFile());

        // Rename rejects slash and broken-symlink collisions.
        const auto key = vela::files::removal::entryKey(createdFile);
        QVERIFY(m_ops->rename(createdFile, QStringLiteral("a/b"), key).value("retry").toBool());
        QVERIFY(QFile::link(path("missing"), dir + QStringLiteral("/taken.txt")));
        QVERIFY(m_ops->rename(createdFile, QStringLiteral("taken.txt"), key).value("retry").toBool());

        const QString renamedPath = dir + QStringLiteral("/renamed.txt");
        QCOMPARE(m_ops->rename(createdFile, "renamed.txt", key).value("path").toString(), renamedPath);
        QVERIFY(QFileInfo::exists(renamedPath));

        // Async undo of rename restores original name.
        m_ops->undo();
        QTRY_VERIFY(QFileInfo::exists(createdFile) && !QFileInfo::exists(renamedPath));

        // Async trash and restoreFromTrash.
        m_ops->trash({ createdFile });
        QTRY_VERIFY(!QFileInfo::exists(createdFile) && m_ops->activeJobCount() == 0);
        const QString trashFiles = xdg.filePath(QStringLiteral("Trash/files"));
        const QStringList trashedEntries = QDir(trashFiles).entryList(QDir::Files | QDir::NoDotAndDotDot);
        QCOMPARE(trashedEntries.size(), 1);
        const QString trashedPath = trashFiles + u'/' + trashedEntries.first();
        QCOMPARE(m_ops->originalLocation(trashedPath), createdFile);

        m_ops->restoreFromTrash({ trashedPath });
        QTRY_VERIFY(QFileInfo::exists(createdFile) && !QFileInfo::exists(trashedPath));

        // Async deletePermanently.
        m_ops->deletePermanently(planFor({ createdFile }));
        QTRY_VERIFY(!QFileInfo::exists(createdFile) && m_ops->activeJobCount() == 0);

        if (prevData.isEmpty()) {
            qunsetenv("XDG_DATA_HOME");
        } else {
            qputenv("XDG_DATA_HOME", prevData);
        }
    }

    void shortcutCarriesOriginalDirectory()
    {
        using namespace vela::files::removal;
        const QByteArray display = "links-" + QFileInfo(m_dir->path()).fileName().toUtf8();
        const auto previous = qgetenv("WAYLAND_DISPLAY");
        const auto restore = qScopeGuard([&] { qputenv("WAYLAND_DISPLAY", previous); });
        qputenv("WAYLAND_DISPLAY", display);
        const auto socketPath = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation)
            + QStringLiteral("/vela-shell-") + QString::fromUtf8(display) + QStringLiteral(".sock");
        QLocalServer server;
        server.setSocketOptions(QLocalServer::UserAccessOption);
        QVERIFY(server.listen(socketPath));
        const auto folder = path("chosen");
        QVERIFY(QDir().mkdir(folder));
        const auto key = directoryKey(directoryObject(folder));
        m_ops->newShortcut(folder, key);
        QTRY_VERIFY(server.hasPendingConnections());
        auto* peer = server.nextPendingConnection();
        QTRY_VERIFY(peer->canReadLine());
        QCOMPARE(peer->readLine(), "ping\n");
        QVERIFY(QDir().rename(folder, path("old")));
        QVERIFY(QDir().mkdir(folder));
        peer->write("2\n");
        QTRY_VERIFY(peer->canReadLine());
        const auto message = peer->readLine();
        QVERIFY(message.startsWith("new-shortcut "));
        const auto request = QJsonDocument::fromJson(message.mid(sizeof("new-shortcut ") - 1)).object();
        QCOMPARE(request.value("paths").toArray().at(0).toString(), folder);
        QCOMPARE(request.value("directoryId").toString(), key);
        QVERIFY(key != directoryKey(directoryObject(folder)));
    }

    void shellDialogDrainsLargeRequest()
    {
        const QByteArray display = "slow-" + QFileInfo(m_dir->path()).fileName().toUtf8();
        const QString socketPath = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation)
            + QStringLiteral("/vela-shell-") + QString::fromUtf8(display) + QStringLiteral(".sock");
        QLocalServer server;
        server.setSocketOptions(QLocalServer::UserAccessOption);
        QVERIFY(server.listen(socketPath));
        const QByteArray previous = qgetenv("WAYLAND_DISPLAY");
        qputenv("WAYLAND_DISPLAY", display);
        QSignalSpy failures(m_ops, &FileOps::failed);
        const QString large(2 * 1024 * 1024, u'a');
        m_ops->showProperties({ large });
        qputenv("WAYLAND_DISPLAY", previous);
        QTRY_VERIFY(server.hasPendingConnections());
        QLocalSocket* peer = server.nextPendingConnection();
        peer->setReadBufferSize(64);
        QTRY_VERIFY(peer->canReadLine());
        QCOMPARE(peer->readLine(), QByteArray("ping\n"));
        peer->write("2\n");
        QTRY_VERIFY(peer->bytesAvailable() > 0);
        QTest::qWait(200); // Hold back reads beyond the old socket lifetime.
        peer->setReadBufferSize(0);
        QByteArray payload;
        QTRY_VERIFY([&] {
            payload += peer->readAll();
            return payload.endsWith('\n');
        }());
        QVERIFY(payload.startsWith("properties "));
        const auto request = QJsonDocument::fromJson(payload.mid(sizeof("properties ") - 1));
        QCOMPARE(request.object().value("paths").toArray().at(0).toString(), large);
        QCOMPARE(failures.count(), 0);
    }

    void shellDialogUnreachableEmitsFailed()
    {
        const QByteArray prevDisplay = qgetenv("WAYLAND_DISPLAY");
        qputenv("WAYLAND_DISPLAY", "vela-missing-shell-test");
        QSignalSpy failedSpy(m_ops, &FileOps::failed);
        m_ops->showProperties({ path("anything") });
        QTRY_VERIFY_WITH_TIMEOUT(failedSpy.count() >= 1, 3000);
        if (prevDisplay.isEmpty()) {
            qunsetenv("WAYLAND_DISPLAY");
        } else {
            qputenv("WAYLAND_DISPLAY", prevDisplay);
        }
    }
};

int main(int argc, char* argv[])
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    // Never the computer's logind: only the fake one, if there is a bus for it.
    qputenv("DBUS_SYSTEM_BUS_ADDRESS",
        qEnvironmentVariableIsSet("VELA_TEST_PRIVATE_BUS") ? qgetenv("DBUS_SESSION_BUS_ADDRESS")
                                                           : QByteArray("unix:path=/nonexistent"));
    QGuiApplication app(argc, argv);
    if (argc == 3 && QByteArray(argv[1]) == "--interrupt-removal") {
        using namespace vela::files::removal;
        const QString path = QString::fromLocal8Bit(argv[2]);
        Plan plan;
        plan.targets.append({ path, identify(path) });
        transferFault().afterRename = [](const char* from, const char*, unsigned) {
            if (QByteArrayView(from) == "interrupted") {
                ::_exit(71);
            }
        };
        std::atomic_bool stop { false };
        execute(confirm(plan, stop), QString(), stop, [](qsizetype, const QString&) {});
        return 2;
    }
    if (argc == 3 && QByteArray(argv[1]) == "--transfer-lock-child") {
        vela::files::DeviceLocks lock;
        if (!lock.acquire({ QString::fromLocal8Bit(argv[2]) }, vela::files::DeviceLocks::Mode::Shared)) {
            return 3;
        }
        constexpr char ready[] = "lock-ready\n";
        ::write(STDOUT_FILENO, ready, sizeof(ready) - 1);
        char byte = 0;
        return ::read(STDIN_FILENO, &byte, 1) == 1 ? 0 : 4;
    }
    if (argc == 6 && QByteArray(argv[1]) == "--replacement-child") {
        pauseExchange = QByteArray(argv[2]).toInt();
        AppModel apps;
        FileOps ops(&apps);
        QObject::connect(&ops, &FileOps::conflict, &ops, [&] { ops.resolveConflict(QStringLiteral("replace")); });
        ops.drop({ QUrl::fromLocalFile(QString::fromLocal8Bit(argv[3])).toString() },
            QString::fromLocal8Bit(argv[4]), QByteArray(argv[5]).toInt());
        // A successful test kills this process at the exchange. Exiting here
        // means that copying failed or never reached the requested boundary.
        const bool finished = QTest::qWaitFor([&] {
            const QVariantList jobs = ops.jobs();
            return !jobs.isEmpty() && jobs.last().toMap().value(QStringLiteral("finished")).toBool();
        }, 30000);
        return finished ? 1 : 2;
    }
    // Undo moves created items to the Recycle Bin. Give these tests a
    // private home bin on the same filesystem as their QTemporaryDir,
    // even when the runner sets TMPDIR independently of XDG_DATA_HOME.
    QTemporaryDir data;
    if (!data.isValid() || !qputenv("XDG_DATA_HOME", QFile::encodeName(data.path()))) {
        qCritical("Cannot set up the private test data directory");
        return 1;
    }
    Transfers test;
    return QTest::qExec(&test, argc, argv);
}

#include "transfers.moc"
