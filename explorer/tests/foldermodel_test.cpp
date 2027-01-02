// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Unit tests for FolderModel: icon resolution and theme invalidation, sorting,
// hidden filtering, recursive search, incremental merges, selection, CutRole
// on construction and Recycle Bin OriginalLocationRole.

#include "foldermodel.h"
#include "permanentremoval.h"

#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QIcon>
#include <QImage>
#include <QMimeData>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThreadPool>
#include <QUrl>

#include <atomic>
#include <fcntl.h>
#include <limits>
#include <sys/stat.h>

namespace {

void writeFile(const QString& path, const QByteArray& content = "x")
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(file.write(content), content.size());
}

void createTheme(const QString& root, const QString& name, const QStringList& iconNames)
{
    const QString theme = root + u'/' + name;
    QVERIFY(QDir().mkpath(theme + QStringLiteral("/16x16")));
    QFile index(theme + QStringLiteral("/index.theme"));
    QVERIFY(index.open(QIODevice::WriteOnly));
    index.write("[Icon Theme]\nName=Vela test\nDirectories=16x16\n\n[16x16]\nSize=16\nType=Fixed\n");
    index.close();
    QImage image(16, 16, QImage::Format_ARGB32);
    image.fill(Qt::red);
    for (const QString& icon : iconNames) {
        QVERIFY(image.save(theme + QStringLiteral("/16x16/") + icon + QStringLiteral(".png")));
    }
}

QStringList namesIn(const FolderModel& model)
{
    QStringList out;
    for (int i = 0; i < model.count(); ++i) {
        out.append(model.data(model.index(i), FolderModel::NameRole).toString());
    }
    return out;
}

struct ListingPause {
    std::atomic<quint64> inode {};
    QSemaphore captured;
    QSemaphore resume;
};

ListingPause& pauseListing()
{
    static ListingPause pause;
    return pause;
}

} // namespace

// Hold the worker immediately after it read the parent identity.
extern "C" int __real_statx(int fd, const char* path, int flags, unsigned mask, struct statx* info);
extern "C" int __wrap_statx(int fd, const char* path, int flags, unsigned mask, struct statx* info)
{
    const int result = __real_statx(fd, path, flags, mask, info);
    if (result == 0 && (flags & AT_EMPTY_PATH) && info->stx_ino != 0 && pauseListing().inode.load()
        && QThread::currentThread() != qApp->thread()) {
        auto expected = quint64(info->stx_ino);
        if (pauseListing().inode.compare_exchange_strong(expected, 0)) {
            pauseListing().captured.release();
            pauseListing().resume.tryAcquire(1, 15000);
        }
    }
    return result;
}

class FolderModelTest : public QObject {
    Q_OBJECT

    QTemporaryDir icons;

private slots:
    void initTestCase()
    {
        createTheme(icons.path(), QStringLiteral("vela-test"), { QStringLiteral("image-png") });
        createTheme(icons.path(), QStringLiteral("vela-test-alt"), { QStringLiteral("text-plain") });
        QIcon::setThemeSearchPaths({ icons.path() });
        QIcon::setThemeName(QStringLiteral("vela-test"));
        QIcon::setFallbackThemeName(QStringLiteral("vela-test")); // never the desktop's
        QVERIFY(QIcon::hasThemeIcon(QStringLiteral("image-png")));
        QVERIFY(!QIcon::hasThemeIcon(QStringLiteral("text-plain")));
    }

    void chooserDetectsPlainText()
    {
        QTemporaryDir root;
        const auto text = root.filePath("notes");
        writeFile(text, "This note has no extension.\n");
        writeFile(root.filePath("blob"), QByteArray(64, '\0'));
        FolderModel model(nullptr, FolderModel::Use::PickOne);
        model.setFileFilter(false, {}, { "text/plain" });
        model.setPath(root.path());
        QTRY_VERIFY(!model.loading());
        QCOMPARE(namesIn(model), QStringList { QStringLiteral("notes") });
    }

    void fileChooserFilters()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        for (const auto* name : { "first.txt", "second.TXT", "third.png", "fourth.jpg", "sub/nested.txt",
                 "sub/nested.pdf", ".hidden.txt" }) {
            writeFile(directory.filePath(QString::fromLatin1(name)));
        }
        FolderModel model(nullptr, FolderModel::Use::PickMany);
        model.setFileFilter(false, { "*.txt" }, { "image/png" });
        model.setPath(directory.path());
        QTRY_VERIFY(!model.loading());
        QCOMPARE(namesIn(model), (QStringList { "sub", "first.txt", "third.png" }));
        model.select(1);
        model.toggle(2);
        QCOMPARE(model.selectionCount(), 2);

        // A later filter must win, including while a previous job is in flight.
        model.setFileFilter(true);
        model.setFileFilter(false, {}, { "image/*" });
        QCOMPARE(model.selectionCount(), 0);
        QTRY_VERIFY(!model.loading());
        QCOMPARE(namesIn(model), (QStringList { "sub", "fourth.jpg", "third.png" }));
        model.setFileFilter(false, { "*.[Tt][Xx][Tt]" });
        model.setSearch("nested");
        QTRY_VERIFY(!model.loading());
        QCOMPARE(namesIn(model), QStringList { "nested.txt" });
        model.setSearch({});
        model.setShowHidden(true);
        QTRY_VERIFY(!model.loading());
        QCOMPARE(model.count(), 4);
        QVERIFY(model.indexOf(directory.filePath(".hidden.txt")) >= 0);
        model.selectAll();
        QCOMPARE(model.selectionCount(), 3); // The fourth entry is navigation only.
        QVERIFY(!model.isSelected(model.indexOf(directory.filePath("sub"))));
        model.setFileFilter(true);
        QTRY_VERIFY(!model.loading());
        QCOMPARE(namesIn(model), QStringList { "sub" });
        QCOMPARE(model.selectionCount(), 0);
        model.selectAll();
        QCOMPARE(model.selectionCount(), 1);
        QVERIFY(model.isSelected(0));
    }

    void singleSelection()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        for (int i = 0; i < 4; ++i) {
            writeFile(directory.filePath(QString::number(i)));
        }
        FolderModel model(nullptr, FolderModel::Use::PickOne);
        model.setPath(directory.path());
        QTRY_VERIFY(!model.loading());
        model.select(0);
        model.toggle(2);
        QCOMPARE(model.selectedRows(), QList<int> { 2 });
        model.selectRange(0, 3, true);
        QCOMPARE(model.selectedRows(), QList<int> { 3 });
        model.selectRows({ 1, 2 }, true);
        QCOMPARE(model.selectedRows(), QList<int> { 2 });
        model.selectAll();
        model.invertSelection();
        QCOMPARE(model.selectedRows(), QList<int> { 2 });
        model.toggle(2);
        QCOMPARE(model.selectionCount(), 0);
    }

    void identityUpdateUnderSort_data()
    {
        QTest::addColumn<int>("column");
        QTest::newRow("date") << 1;
        QTest::newRow("type") << 2;
        QTest::newRow("size") << 3;
    }

    void identityUpdateUnderSort()
    {
        QFETCH(int, column);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath("file.txt");
        writeFile(path);
        FolderModel model;
        model.sortBy(column, false);
        model.setPath(dir.path());
        QTRY_VERIFY(!model.loading() && model.count() == 1);
        model.select(0);
        const auto before = model.deletionPlan({ path }).value<vela::files::removal::Plan>();
        QTest::qWait(12);
        QVERIFY(QFile::setPermissions(path, QFile::ReadOwner));
        model.reload();
        QTRY_VERIFY(!model.loading());
        QCOMPARE(model.selectedPaths(), QStringList { path });
        const auto fresh = model.deletionPlan({ path }).value<vela::files::removal::Plan>();
        QCOMPARE(fresh.targets.size(), 1);
        QVERIFY(fresh.targets.first().identity == vela::files::removal::identify(path));
        QVERIFY(fresh.targets.first().identity != before.targets.first().identity);
    }

    void blockedArrival_data()
    {
        QTest::addColumn<bool>("replace");
        QTest::newRow("replaced") << true;
        QTest::newRow("unchanged") << false;
    }

    void blockedArrival()
    {
        QFETCH(bool, replace);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath("new.txt");
        FolderModel model;
        model.setPath(dir.path());
        QTRY_VERIFY(!model.loading());
        QSignalSpy appeared(&model, &FolderModel::pathAppeared);
        model.setArrivalsBlocked(true);
        writeFile(path);
        model.receiveArrival(path, true, model.expectArrival(), true, vela::files::removal::entryKey(path));
        QTRY_VERIFY(!model.loading() && model.count() == 1);
        QCOMPARE(appeared.size(), 0);
        if (replace) {
            QVERIFY(QFile::rename(path, dir.filePath("saved")));
            writeFile(path);
        }
        // Unblock before the file watcher has delivered its change.
        model.setArrivalsBlocked(false);
        if (replace) {
            QTRY_VERIFY(!model.loading() && model.count() == 2);
            QCOMPARE(appeared.size(), 0);
            QVERIFY(model.selectedPaths().isEmpty());
        } else {
            QTRY_COMPARE(appeared.size(), 1);
            QVERIFY(appeared.first().at(1).toBool());
            QCOMPARE(model.selectedPaths(), QStringList { path });
        }
    }

    void refreshBothViewsAndSelectOnlyInOrigin()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("new.txt"));
        FolderModel origin;
        FolderModel other;
        origin.setPath(dir.path());
        other.setPath(dir.path());
        QTRY_VERIFY(!origin.loading() && !other.loading());
        QSignalSpy appeared(&origin, &FolderModel::pathAppeared);
        QSignalSpy foreign(&other, &FolderModel::pathAppeared);
        const auto token = origin.expectArrival();
        writeFile(path);
        const auto entry = vela::files::removal::entryKey(path);
        origin.receiveArrival(path, true, token, true, entry);
        other.receiveArrival(path, true, token, true, entry);
        QTRY_COMPARE(origin.count(), 1);
        QTRY_COMPARE(other.count(), 1);
        QCOMPARE(origin.selectedPaths(), QStringList { path });
        QCOMPARE(other.selectionCount(), 0);
        QCOMPARE(appeared.size(), 1);
        QVERIFY(appeared.first().at(1).toBool());
        QCOMPARE(foreign.size(), 0);
        const QString later = dir.filePath(QStringLiteral("later.txt"));
        writeFile(later);
        origin.receiveArrival(later, true, origin.expectArrival(), true, vela::files::removal::entryKey(later));
        origin.cancelArrival();
        QTRY_COMPARE(origin.count(), 2);
        QCOMPARE(appeared.size(), 1);
        QCOMPARE(origin.selectedPaths(), QStringList { path });
    }

    void queuedDestinationRejectsReplacement()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("target"));
        QVERIFY(QDir().mkpath(path));
        FolderModel model;
        model.setPath(path);
        const auto key = model.directoryId();
        QVERIFY(model.matchesDirectory(path, key));
        QVERIFY(QDir().rename(path, dir.filePath(QStringLiteral("moved"))));
        QVERIFY(!model.matchesDirectory(path, key));
        QVERIFY(QDir().mkdir(path));
        QVERIFY(!model.matchesDirectory(path, key));
        writeFile(path + "/new");
        model.reload();
        QTRY_VERIFY(!model.loading());
        QCOMPARE(model.count(), 1);
        QVERIFY(model.directoryId() != key);
        QVERIFY(model.matchesDirectory(path, model.directoryId()));
        writeFile(path + "/another");
        QTRY_COMPARE(model.count(), 2);
    }

    void cleanup()
    {
        QIcon::setThemeName(QStringLiteral("vela-test"));
        QIcon::setFallbackThemeName(QStringLiteral("vela-test"));
        QGuiApplication::clipboard()->clear();
    }

    void iconsFromTheThemeAndCacheInvalidation()
    {
        QTemporaryDir folder;
        for (const char* name : { "a.png", "b.png", "notes.txt" }) {
            writeFile(folder.filePath(QLatin1String(name)));
        }
        QVERIFY(QDir(folder.path()).mkdir(QStringLiteral("inside")));

        FolderModel model;
        model.setPath(folder.path());
        QTRY_VERIFY(!model.loading() && model.count() == 4);
        const auto icon = [&](const QString& name) {
            const int row = model.indexOf(folder.filePath(name));
            return row < 0 ? QStringLiteral("<missing>")
                           : model.data(model.index(row), FolderModel::IconRole).toString();
        };
        QCOMPARE(icon(QStringLiteral("a.png")), QStringLiteral("image-png"));
        QCOMPARE(icon(QStringLiteral("b.png")), QStringLiteral("image-png"));
        QCOMPARE(icon(QStringLiteral("notes.txt")), QStringLiteral("text-x-generic"));
        QCOMPARE(icon(QStringLiteral("inside")), QStringLiteral("folder"));

        // Switching the icon theme must invalidate the resolved-icon cache.
        QIcon::setThemeName(QStringLiteral("vela-test-alt"));
        QIcon::setFallbackThemeName(QStringLiteral("vela-test-alt"));
        QCOMPARE(icon(QStringLiteral("notes.txt")), QStringLiteral("text-plain"));
        QCOMPARE(icon(QStringLiteral("a.png")), QStringLiteral("image-x-generic"));
    }

    void sortingAndFoldersFirst()
    {
        QTemporaryDir folder;
        QVERIFY(QDir(folder.path()).mkdir(QStringLiteral("z-dir")));
        QVERIFY(QDir(folder.path()).mkdir(QStringLiteral("a-dir")));
        writeFile(folder.filePath(QStringLiteral("file10.txt")), QByteArray(100, 'a'));
        writeFile(folder.filePath(QStringLiteral("file2.txt")), QByteArray(10, 'b'));
        writeFile(folder.filePath(QStringLiteral("alpha.png")), QByteArray(50, 'c'));

        // Give distinct mtimes so date sorting is deterministic.
        const auto setMtime = [&](const QString& name, qint64 secs) {
            QFile f(folder.filePath(name));
            QVERIFY(f.open(QIODevice::ReadWrite));
            QVERIFY(f.setFileTime(QDateTime::fromSecsSinceEpoch(secs), QFileDevice::FileModificationTime));
        };
        setMtime(QStringLiteral("file10.txt"), 1700000100);
        setMtime(QStringLiteral("file2.txt"), 1700000300);
        setMtime(QStringLiteral("alpha.png"), 1700000200);

        FolderModel model;
        model.setPath(folder.path());
        QTRY_VERIFY(!model.loading() && model.count() == 5);
        // Default: name ascending, numeric collator, folders first.
        QCOMPARE(namesIn(model),
            (QStringList { QStringLiteral("a-dir"), QStringLiteral("z-dir"), QStringLiteral("alpha.png"),
                QStringLiteral("file2.txt"), QStringLiteral("file10.txt") }));

        // Name descending: folders still come first, reversed among themselves.
        model.sortBy(0, true);
        QCOMPARE(namesIn(model),
            (QStringList { QStringLiteral("z-dir"), QStringLiteral("a-dir"), QStringLiteral("file10.txt"),
                QStringLiteral("file2.txt"), QStringLiteral("alpha.png") }));

        // Size ascending.
        model.sortBy(3, false);
        QCOMPARE(namesIn(model).mid(2),
            (QStringList { QStringLiteral("file2.txt"), QStringLiteral("alpha.png"), QStringLiteral("file10.txt") }));

        // Size descending.
        model.sortBy(3, true);
        QCOMPARE(namesIn(model).mid(2),
            (QStringList { QStringLiteral("file10.txt"), QStringLiteral("alpha.png"), QStringLiteral("file2.txt") }));

        // Date modified ascending.
        model.sortBy(1, false);
        QCOMPARE(namesIn(model).mid(2),
            (QStringList { QStringLiteral("file10.txt"), QStringLiteral("alpha.png"), QStringLiteral("file2.txt") }));
    }

    void hiddenFilterAndSelectionPreserved()
    {
        QTemporaryDir folder;
        writeFile(folder.filePath(QStringLiteral(".secret")));
        writeFile(folder.filePath(QStringLiteral("visible-a.txt")));
        writeFile(folder.filePath(QStringLiteral("visible-b.txt")));

        FolderModel model;
        model.setPath(folder.path());
        QTRY_VERIFY(!model.loading() && model.count() == 2);
        model.select(1);
        QCOMPARE(model.selectedPaths(), QStringList { folder.filePath(QStringLiteral("visible-b.txt")) });

        model.setShowHidden(true);
        QCOMPARE(model.count(), 3);
        QCOMPARE(model.selectedPaths(), QStringList { folder.filePath(QStringLiteral("visible-b.txt")) });

        model.setShowHidden(false);
        QCOMPARE(model.count(), 2);
        QCOMPARE(model.selectedPaths(), QStringList { folder.filePath(QStringLiteral("visible-b.txt")) });
    }

    void recursiveSearchAndHiddenDirectories()
    {
        QTemporaryDir folder;
        writeFile(folder.filePath(QStringLiteral("sub/report-2026.txt")));
        writeFile(folder.filePath(QStringLiteral("sub/notes.md")));
        writeFile(folder.filePath(QStringLiteral(".hidden-dir/report-secret.txt")));
        writeFile(folder.filePath(QStringLiteral(".hidden-report.txt")));

        FolderModel model;
        model.setPath(folder.path());
        QTRY_VERIFY(!model.loading());

        // Hidden files and subdirectories are skipped when showHidden is false.
        model.setSearch(QStringLiteral("report"));
        QTRY_VERIFY(!model.loading());
        QCOMPARE(namesIn(model), QStringList { QStringLiteral("report-2026.txt") });

        // Wildcard search.
        model.setSearch(QStringLiteral("*.md"));
        QTRY_VERIFY(!model.loading());
        QCOMPARE(namesIn(model), QStringList { QStringLiteral("notes.md") });

        // With showHidden enabled, hidden matches appear.
        model.setShowHidden(true);
        model.setSearch(QStringLiteral("report*"));
        QTRY_VERIFY(!model.loading());
        QCOMPARE(model.count(), 3);
    }

    void splitPathsUsesCurrentEntriesInRequestOrder()
    {
        QTemporaryDir folder;
        const auto first = folder.filePath(QStringLiteral("a"));
        const auto second = folder.filePath(QStringLiteral("b"));
        const auto dir = folder.filePath(QStringLiteral("dir"));
        writeFile(first);
        writeFile(second);
        QVERIFY(QDir().mkdir(dir));
        FolderModel model;
        model.setPath(folder.path());
        QTRY_VERIFY(!model.loading() && model.count() == 3);
        const QStringList paths { second, dir, first };
        const auto grouped = model.splitPaths(paths);
        QCOMPARE(grouped.value("files").toStringList(), (QStringList { second, first }));
        QCOMPARE(grouped.value("directories").toStringList(), QStringList { dir });

        QVERIFY(QFile::remove(first));
        QVERIFY(QDir().rmdir(dir));
        writeFile(dir);
        model.reload();
        QTRY_VERIFY(!model.loading() && model.count() == 2);
        QCOMPARE(model.splitPaths(paths).value("files").toStringList(), (QStringList { second, dir }));
        QVERIFY(model.splitPaths({ first }).value("files").toStringList().isEmpty());
    }

    void selectionOperationsAndTypeAhead()
    {
        QTemporaryDir folder;
        for (const char* name : { "apple.txt", "apricot.txt", "banana.txt", "cherry.txt" }) {
            writeFile(folder.filePath(QLatin1String(name)), QByteArray(10, 'x'));
        }
        FolderModel model;
        model.setPath(folder.path());
        QTRY_VERIFY(!model.loading() && model.count() == 4);

        model.selectRange(1, 2, false);
        QCOMPARE(model.selectedRows(), (QList<int> { 1, 2 }));
        QCOMPARE(model.selectionCount(), 2);
        QCOMPARE(model.selectionSize(), qint64(20));

        model.toggle(0);
        QCOMPARE(model.selectedRows(), (QList<int> { 0, 1, 2 }));

        model.invertSelection();
        QCOMPARE(model.selectedRows(), (QList<int> { 3 }));

        model.selectAll();
        QCOMPARE(model.selectionCount(), 4);

        model.clearSelection();
        QCOMPARE(model.selectionCount(), 0);

        // Type-ahead prefix search wraps around.
        QCOMPARE(model.find(QStringLiteral("ap"), -1), 0);
        QCOMPARE(model.find(QStringLiteral("ap"), 0), 1);
        QCOMPARE(model.find(QStringLiteral("ch"), 1), 3);
        QCOMPARE(model.find(QStringLiteral("zz"), 0), -1);
        // Continuing an unmatched prefix before the first selection
        // passes currentIndex - 1, i.e. -2.
        QCOMPARE(model.find(QStringLiteral("zz"), -2), -1);
        QCOMPARE(model.find(QStringLiteral("ap"), -2), 0);
        QCOMPARE(model.find(QStringLiteral("ap"), std::numeric_limits<int>::max()), 0);
    }

    void replacedDuringListing()
    {
        using namespace vela::files::removal;
        QTemporaryDir root;
        const auto folder = root.filePath("current");
        const auto path = root.filePath("current/report");
        writeFile(path);
        FolderModel model;
        model.setPath(folder);
        QTRY_VERIFY(!model.loading() && model.count() == 1);
        const auto initial = model.directoryId();

        // Check the first result, before a later watcher refresh could repair it.
        QStringList results;
        connect(&model, &FolderModel::loadingChanged, this, [&] {
            if (!model.loading()) {
                results.append(model.listedKey(path));
            }
        });
        auto& pause = pauseListing();
        pause.inode = directoryObject(folder).inode;
        auto release = qScopeGuard([&] {
            pause.inode = 0;
            pause.resume.release();
        });
        model.reload();
        QVERIFY(pause.captured.tryAcquire(1, 5000));
        QVERIFY(QDir().rename(folder, root.filePath("previous")));
        writeFile(path, "replacement");
        const auto current = entryKey(path);
        QVERIFY(!current.isEmpty());
        release.dismiss();
        pause.resume.release();
        QTRY_VERIFY(!results.isEmpty());
        QCOMPARE(results.constFirst(), current);
        QVERIFY(model.directoryId() != initial);
        QCOMPARE(model.directoryId(), directoryKey(directoryObject(folder)));
    }

    void coalesceChangesDuringListing()
    {
        QTemporaryDir root;
        writeFile(root.filePath(QStringLiteral("first")));
        FolderModel model;
        model.setPath(root.path());
        QTRY_VERIFY(!model.loading() && model.count() == 1);

        // A slow share can take longer than the refresh timer to read.
        // Hold the worker while the real directory watcher sees changes.
        auto* pool = QThreadPool::globalInstance();
        const int threads = pool->maxThreadCount();
        pool->setMaxThreadCount(1);
        QSemaphore started;
        QSemaphore resume;
        const auto restore = qScopeGuard([&] {
            resume.release();
            pool->waitForDone();
            pool->setMaxThreadCount(threads);
        });
        pool->start([&] {
            started.release();
            resume.tryAcquire(1, 15000);
        });
        QVERIFY(started.tryAcquire(1, 5000));

        QSignalSpy changes(&model, &FolderModel::loadingChanged);
        model.reload();
        for (int i = 0; i < 2; ++i) {
            writeFile(root.filePath(QString::number(i)));
            QTest::qWait(360);
        }
        QCOMPARE(changes.size(), 1);
        resume.release();
        QTRY_VERIFY(changes.size() >= 4 && !model.loading());
        QCOMPARE(changes.size(), 4);
        QCOMPARE(model.count(), 3);
    }

    void pendingSelectionExpires_data()
    {
        QTest::addColumn<bool>("manual");
        QTest::newRow("finished scan") << false;
        QTest::newRow("explicit choice") << true;
    }

    void pendingSelectionExpires()
    {
        QFETCH(bool, manual);
        QTemporaryDir root;
        const auto first = root.filePath(QStringLiteral("a"));
        const auto second = root.filePath(QStringLiteral("b"));
        writeFile(second);
        FolderModel model;
        QSignalSpy appeared(&model, &FolderModel::pathAppeared);
        model.setPath(root.path());
        model.selectPath(first);
        if (manual) {
            model.clearSelection();
        }
        QTRY_VERIFY(!model.loading() && model.count() == 1);
        if (manual) {
            model.select(0);
        } else {
            // A missing child in an empty selection changes no choice.
            const auto version = model.selectionVersion();
            model.selectPath(first);
            QCOMPARE(model.selectionVersion(), version);
            // Ctrl+Home can move just the cursor. Retiring it is not
            // an edit of the selected paths, even during a refresh.
            model.setCurrentIndex(0);
            model.selectPath(first);
            QCOMPARE(model.currentIndex(), -1);
            QCOMPARE(model.selectionVersion(), version);
            model.setCurrentIndex(0);
            model.reload();
            model.selectPath(first);
            QCOMPARE(model.currentIndex(), -1);
            QCOMPARE(model.selectionVersion(), version);
            QTRY_VERIFY(!model.loading());
        }
        writeFile(first);
        model.reload();
        QTRY_VERIFY(!model.loading() && model.count() == 2);
        QCOMPARE(appeared.count(), 0);
        QCOMPARE(model.selectedPaths(), manual ? QStringList { second } : QStringList {});

        // Up still highlights the requested child during that visit.
        model.setPath(root.filePath(QStringLiteral("missing")));
        model.setPath(root.path());
        model.selectPath(first);
        QTRY_VERIFY(!model.loading() && model.count() == 2);
        QCOMPARE(appeared.count(), 1);
        QCOMPARE(model.selectedPaths(), QStringList { first });
    }

    void revealAfterListing_data()
    {
        QTest::addColumn<bool>("manual");
        QTest::newRow("final row") << false;
        QTest::newRow("explicit choice") << true;
    }

    void revealAfterListing()
    {
        QFETCH(bool, manual);
        QTemporaryDir root;
        const QString first = root.filePath(QStringLiteral("a"));
        const QString target = root.filePath(QStringLiteral("z"));
        writeFile(first);
        writeFile(target);

        FolderModel model;
        QSignalSpy appeared(&model, &FolderModel::pathAppeared);
        connect(&model, &FolderModel::pathAppeared, &model, [&](int row, bool rename) {
            QVERIFY(!model.loading());
            QCOMPARE(model.count(), 2);
            QCOMPARE(row, 1);
            QVERIFY(!rename);
        });
        // Act on a published row before the visit finishes. This also
        // exercises cancellation when the directory fits in one batch.
        connect(&model, &FolderModel::countChanged, &model, [&] {
            if (manual && model.loading() && model.indexOf(first) >= 0) {
                model.select(model.indexOf(first));
            }
        });
        model.setPath(root.path());
        model.selectPath(target);
        QTRY_VERIFY(!model.loading() && model.count() == 2);
        QCOMPARE(model.selectedPaths(), QStringList { manual ? first : target });
        QCOMPARE(appeared.count(), manual ? 0 : 1);
    }

    void rangeFollowsTheOriginalEntry()
    {
        QTemporaryDir root;
        const auto start = root.filePath(QStringLiteral("b"));
        const auto end = root.filePath(QStringLiteral("d"));
        writeFile(start);
        writeFile(root.filePath(QStringLiteral("c")));
        writeFile(end);
        FolderModel model;
        model.setPath(root.path());
        QTRY_VERIFY(!model.loading() && model.count() == 3);
        model.select(0);
        writeFile(root.filePath(QStringLiteral("a")));
        model.reload();
        QTRY_VERIFY(!model.loading() && model.count() == 4);
        model.extendSelection(model.indexOf(end), false);
        QCOMPARE(model.selectedRows(), (QList<int> { 1, 2, 3 }));
        model.sortBy(0, true);
        model.extendSelection(-1, false);
        model.extendSelection(7, false);
        QCOMPARE(model.selectionCount(), 3);
        model.extendSelection(1, false);
        QCOMPARE(model.selectedRows(), (QList<int> { 1, 2 }));
        model.extendSelection(0, true);
        QCOMPARE(model.selectedRows(), (QList<int> { 0, 1, 2 }));

        // A replacement with the same name must not inherit the anchor.
        QVERIFY(QFile::rename(start, root.filePath(QStringLiteral("old"))));
        writeFile(start);
        model.reload();
        QTRY_VERIFY(!model.loading() && model.count() == 5);
        model.extendSelection(model.indexOf(end), false);
        QCOMPARE(model.selectedPaths(), QStringList { end });
    }

    void listingKeepsLinkAndTargetMetadataSeparate()
    {
        QTemporaryDir directory;
        const auto file = directory.filePath(QStringLiteral("image.png"));
        const auto link = directory.filePath(QStringLiteral("another.png"));
        const auto folder = directory.filePath(QStringLiteral("docs"));
        const auto folderLink = directory.filePath(QStringLiteral("manuals"));
        writeFile(file, "image bytes");
        QVERIFY(QDir().mkdir(folder));
        QVERIFY(QFile::link(file, link));
        QVERIFY(QFile::link(folder, folderLink));
        FolderModel model;
        model.setPath(directory.path());
        QTRY_VERIFY(!model.loading() && model.count() == 4);
        for (const auto& path : { file, link, folder, folderLink }) {
            const auto idx = model.index(model.indexOf(path));
            const QFileInfo original(path);
            QCOMPARE(model.data(idx, FolderModel::IsLinkRole).toBool(), original.isSymLink());
            QCOMPARE(model.data(idx, FolderModel::IsDirRole).toBool(), original.isDir());
            if (!original.isDir()) {
                QCOMPARE(model.data(idx, FolderModel::SizeRole).toLongLong(), original.size());
                QVERIFY(model.data(idx, FolderModel::ThumbnailRole).toBool());
            }
            QCOMPARE(model.data(idx, FolderModel::ModifiedRole).toDateTime(), original.lastModified());
            const auto plan = model.deletionPlan({ path }).value<vela::files::removal::Plan>();
            QCOMPARE(plan.targets.size(), 1);
            QVERIFY(plan.targets.first().identity == vela::files::removal::identify(path));
        }
    }

    void cutRoleReadOnConstruction()
    {
        QTemporaryDir folder;
        const QString file = folder.filePath(QStringLiteral("cut-me.txt"));
        writeFile(file);

        auto* mime = new QMimeData;
        mime->setUrls({ QUrl::fromLocalFile(file) });
        mime->setData(QStringLiteral("application/x-kde-cutselection"), "1");
        QGuiApplication::clipboard()->setMimeData(mime);

        // Model constructed AFTER the cut already occurred must still show CutRole.
        FolderModel model;
        model.setPath(folder.path());
        QTRY_VERIFY(!model.loading() && model.count() == 1);
        QVERIFY(model.data(model.index(0), FolderModel::CutRole).toBool());
    }

    void shiftCurrentAfterRowChanges()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto first = directory.filePath(QStringLiteral("a"));
        const auto current = directory.filePath(QStringLiteral("b"));
        writeFile(current);
        FolderModel model;
        model.setPath(directory.path());
        QTRY_VERIFY(!model.loading() && model.count() == 1);
        model.select(0);
        QStringList events;
        connect(&model, &QAbstractItemModel::rowsInserted, &model, [&] { events.append(QStringLiteral("insert")); });
        connect(&model, &QAbstractItemModel::rowsRemoved, &model, [&] { events.append(QStringLiteral("remove")); });
        connect(&model, &FolderModel::currentIndexChanged, &model, [&] {
            events.append(QStringLiteral("current"));
            QCOMPARE(model.pathAt(model.currentIndex()), current);
        });

        writeFile(first);
        model.reload();
        QTRY_VERIFY(!model.loading() && model.count() == 2);
        QCOMPARE(events, (QStringList { QStringLiteral("insert"), QStringLiteral("current") }));
        QCOMPARE(model.currentIndex(), 1);
        QCOMPARE(model.selectedPaths(), QStringList { current });

        events.clear();
        QVERIFY(QFile::remove(first));
        model.reload();
        QTRY_VERIFY(!model.loading() && model.count() == 1);
        QCOMPARE(events, (QStringList { QStringLiteral("remove"), QStringLiteral("current") }));
        QCOMPARE(model.currentIndex(), 0);
        QCOMPARE(model.selectedPaths(), QStringList { current });
    }

    void removeCurrentRow()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto first = directory.filePath(QStringLiteral("a"));
        const auto middle = directory.filePath(QStringLiteral("b"));
        const auto last = directory.filePath(QStringLiteral("c"));
        writeFile(first);
        writeFile(middle);
        writeFile(last);
        FolderModel model;
        model.setPath(directory.path());
        QTRY_VERIFY(!model.loading() && model.count() == 3);
        QSignalSpy current(&model, &FolderModel::currentIndexChanged);
        QSignalSpy retired(&model, &FolderModel::entryRetiring);
        // Keep the successor, then fall back to the previous row, then none.
        for (const auto& path : { middle, last, first }) {
            model.select(model.indexOf(path));
            current.clear();
            retired.clear();
            const int remaining = model.count() - 1;
            QVERIFY(QFile::remove(path));
            model.reload();
            QTRY_VERIFY(!model.loading() && model.count() == remaining);
            QCOMPARE(retired.size(), 1);
            QCOMPARE(retired.constFirst().constFirst().toString(), path);
            QCOMPARE(current.size(), 1);
            QCOMPARE(model.currentIndex(), remaining - 1);
            if (remaining > 0) {
                QCOMPARE(model.pathAt(model.currentIndex()), remaining == 2 ? last : first);
            }
            QVERIFY(model.selectedPaths().isEmpty());
        }
    }

    void incrementalMergeBatchPreservesOrderAndSelection()
    {
        QTemporaryDir folder;
        writeFile(folder.filePath(QStringLiteral("b.txt")), "1");
        writeFile(folder.filePath(QStringLiteral("d.txt")), "1");

        FolderModel model;
        model.setPath(folder.path());
        QTRY_VERIFY(!model.loading() && model.count() == 2);
        model.select(0); // b.txt

        // Add several files and remove d.txt, then trigger reload() (merge path).
        writeFile(folder.filePath(QStringLiteral("a.txt")), "1");
        writeFile(folder.filePath(QStringLiteral("c.txt")), "1");
        writeFile(folder.filePath(QStringLiteral("e.txt")), "1");
        QVERIFY(QFile::remove(folder.filePath(QStringLiteral("d.txt"))));

        model.reload();
        QTRY_VERIFY(!model.loading() && model.count() == 4);
        QCOMPARE(namesIn(model),
            (QStringList {
                QStringLiteral("a.txt"), QStringLiteral("b.txt"), QStringLiteral("c.txt"), QStringLiteral("e.txt") }));
        QCOMPARE(model.selectedPaths(), QStringList { folder.filePath(QStringLiteral("b.txt")) });
    }

    // More than 32 arrivals in a few runs are inserted, not reset: the views
    // keep their delegates and scroll position. Only a scattered batch resets.
    void largeMergeInsertsRunsWithoutReset()
    {
        QTemporaryDir folder;
        writeFile(folder.filePath(QStringLiteral("m.txt")), "1");
        writeFile(folder.filePath(QStringLiteral("n.txt")), "1");

        FolderModel model;
        model.setPath(folder.path());
        QTRY_VERIFY(!model.loading() && model.count() == 2);
        model.select(1); // n.txt
        model.setCurrentIndex(1);

        for (int i = 0; i < 20; ++i) {
            writeFile(folder.filePath(QStringLiteral("a%1.txt").arg(i, 2, 10, QLatin1Char('0'))), "1");
            writeFile(folder.filePath(QStringLiteral("z%1.txt").arg(i, 2, 10, QLatin1Char('0'))), "1");
        }
        QSignalSpy resets(&model, &QAbstractItemModel::modelReset);
        QSignalSpy inserts(&model, &QAbstractItemModel::rowsInserted);
        model.reload();
        QTRY_VERIFY(!model.loading() && model.count() == 42);
        QCOMPARE(resets.count(), 0);
        QCOMPARE(inserts.count(), 2);
        const QStringList names = namesIn(model);
        QCOMPARE(names.at(19), QStringLiteral("a19.txt"));
        QCOMPARE(names.at(20), QStringLiteral("m.txt"));
        QCOMPARE(names.at(21), QStringLiteral("n.txt"));
        QCOMPARE(names.at(22), QStringLiteral("z00.txt"));
        QCOMPARE(model.selectedPaths(), QStringList { folder.filePath(QStringLiteral("n.txt")) });
        QCOMPARE(model.currentIndex(), 21);

        // Every new file between two old ones: too many runs, one reset.
        QTemporaryDir scattered;
        for (int i = 0; i < 140; i += 2) {
            writeFile(scattered.filePath(QStringLiteral("f%1.txt").arg(i, 3, 10, QLatin1Char('0'))), "1");
        }
        FolderModel many;
        many.setPath(scattered.path());
        QTRY_VERIFY(!many.loading() && many.count() == 70);
        for (int i = 1; i < 140; i += 2) {
            writeFile(scattered.filePath(QStringLiteral("f%1.txt").arg(i, 3, 10, QLatin1Char('0'))), "1");
        }
        QSignalSpy manyResets(&many, &QAbstractItemModel::modelReset);
        many.reload();
        QTRY_VERIFY(!many.loading() && many.count() == 140);
        QCOMPARE(manyResets.count(), 1);
        const QStringList all = namesIn(many);
        for (int i = 0; i < 140; ++i) {
            QCOMPARE(all.at(i), QStringLiteral("f%1.txt").arg(i, 3, 10, QLatin1Char('0')));
        }
    }

    void trashOriginalLocationPreloadedByWorker()
    {
        QTemporaryDir xdg;
        const QByteArray prevData = qgetenv("XDG_DATA_HOME");
        qputenv("XDG_DATA_HOME", xdg.path().toUtf8());

        const QString trashFiles = xdg.filePath(QStringLiteral("Trash/files"));
        const QString trashInfo = xdg.filePath(QStringLiteral("Trash/info"));
        writeFile(trashFiles + QStringLiteral("/old.txt"), "data");
        writeFile(trashInfo + QStringLiteral("/old.txt.trashinfo"),
            "[Trash Info]\nPath=/home/user/Documents/old.txt\nDeletionDate=2026-12-01T10:00:00\n");
        writeFile(trashFiles + QStringLiteral("/rel.txt"), "data");
        writeFile(trashInfo + QStringLiteral("/rel.txt.trashinfo"),
            "[Trash Info]\nPath=Notes/rel.txt\nDeletionDate=2026-12-01T10:00:00\n");

        FolderModel model;
        model.setPath(trashFiles);
        QTRY_VERIFY(!model.loading() && model.count() == 2);

        const int oldRow = model.indexOf(trashFiles + QStringLiteral("/old.txt"));
        QVERIFY(oldRow >= 0);
        QCOMPARE(model.data(model.index(oldRow), FolderModel::OriginalLocationRole).toString(),
            QStringLiteral("/home/user/Documents"));

        const int relRow = model.indexOf(trashFiles + QStringLiteral("/rel.txt"));
        QVERIFY(relRow >= 0);
        QCOMPARE(model.data(model.index(relRow), FolderModel::OriginalLocationRole).toString(),
            xdg.filePath(QStringLiteral("Notes")));

        if (prevData.isEmpty()) {
            qunsetenv("XDG_DATA_HOME");
        } else {
            qputenv("XDG_DATA_HOME", prevData);
        }
    }
};

QTEST_MAIN(FolderModelTest)
#include "foldermodel_test.moc"
