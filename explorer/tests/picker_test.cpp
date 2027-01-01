// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Exercise the same model and asynchronous validation as the dialog.
// None of these operations may create files for the requesting app.
#include "picker.h"
#include "wire.h"

#include <QFile>
#include <QFutureWatcher>
#include <QPointer>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThreadPool>
#include <atomic>
#include <sys/stat.h>
#include <unistd.h>

using vela::files::Picker;

namespace {

void writeFile(const QString& path)
{
    QFile file(path);
    QVERIFY(file.open(QIODevice::NewOnly | QIODevice::WriteOnly));
    QCOMPARE(file.write("before"), 6);
}

QString encoded(const QByteArray& path)
{
    return QString::fromLatin1(path.toBase64());
}

void load(Picker& picker, const QString& directory)
{
    picker.begin();
    QTRY_VERIFY(!picker.busy() && !picker.folder()->loading());
    QCOMPARE(picker.folder()->path(), directory);
    QVERIFY(picker.folder()->exists());
}

QJsonObject result(const QSignalSpy& finished)
{
    return finished.first().first().toJsonObject();
}

} // namespace

// Pause the first read of a chosen directory identity, without hanging
// the test process if a regression puts it back on the GUI thread.
namespace {
std::atomic<quint64> mountedInode {};

struct ReadDelay {
    std::atomic<quint64> inode {};
    std::atomic_bool guiRead {};
    QSemaphore paused;
    QSemaphore resume;

    void start(quint64 target)
    {
        paused.tryAcquire(paused.available());
        resume.tryAcquire(resume.available());
        guiRead = false;
        inode = target;
    }

    void stop()
    {
        inode = 0;
        resume.release();
    }
};

ReadDelay& delay()
{
    static ReadDelay instance;
    return instance;
}
} // namespace

extern "C" int __real_statx(int fd, const char* path, int flags, unsigned mask, struct statx* info);
extern "C" int __wrap_statx(int fd, const char* path, int flags, unsigned mask, struct statx* info)
{
    const int result = __real_statx(fd, path, flags, mask, info);
    if (!result && mountedInode.load() && mountedInode.load() == info->stx_ino) {
        info->stx_attributes |= STATX_ATTR_MOUNT_ROOT;
    }
    if (!result && info->stx_ino != 0) {
        auto expected = quint64(info->stx_ino);
        if (delay().inode.compare_exchange_strong(expected, 0)) {
            if (QThread::currentThread() == qApp->thread()) {
                delay().guiRead = true;
            } else {
                delay().paused.release();
                delay().resume.tryAcquire(1, 15000);
            }
        }
    }
    return result;
}

class PickerTest : public QObject {
    Q_OBJECT

private slots:
    void filteredSelection()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto first = root.filePath("one.txt");
        const auto second = root.filePath("two.txt");
        writeFile(first);
        writeFile(second);
        writeFile(root.filePath("sprite.png"));
        QVERIFY(QDir().mkdir(root.filePath("folder")));
        QJsonArray filters { QJsonObject { { "globs", QJsonArray { "*.png" } } },
            QJsonObject { { "types", QJsonArray { "text/plain" } } } };
        Picker picker({ { "method", "OpenFile" }, { "multiple", true }, { "folder", root.path() },
            { "filters", filters }, { "filter", 0 },
            { "choices",
                QJsonArray { QJsonObject { { "toggle", true }, { "initial", 0 } },
                    QJsonObject { { "items", QJsonArray { "a", "b" } }, { "initial", 1 } } } } });
        QSignalSpy done(&picker, &Picker::finished);
        load(picker, root.path());
        auto* model = picker.folder();
        QCOMPARE(model->rowCount(), 2);
        model->selectAll();
        picker.setFilter(1);
        QTRY_VERIFY(!model->loading());
        QCOMPARE(model->rowCount(), 3);
        QCOMPARE(model->selectionCount(), 0);
        model->selectAll();
        QCOMPARE(model->selectionCount(), 2);
        model->selectRange(0, 2, false);
        QCOMPARE(model->selectionCount(), 2);
        model->selectRows({ 0, 2 }, false);
        QCOMPARE(model->selectedPaths(), QStringList { second });
        model->select(0);
        model->toggle(1);
        QCOMPARE(model->selectedPaths(), QStringList { first });
        model->toggle(0);
        QCOMPARE(model->selectedPaths(), QStringList { first });
        model->selectAll();
        picker.answer(0, 1);
        picker.answer(1, 2);
        picker.writable(true);
        picker.accept();
        picker.accept();
        QTRY_COMPARE(done.size(), 1);
        picker.cancel();
        QCOMPARE(done.size(), 1);
        const auto reply = result(done);
        QCOMPARE(reply["filter"].toInt(), 1);
        QCOMPARE(reply["choices"].toArray(), (QJsonArray { 1, 1 }));
        QCOMPARE(reply["writable"].toBool(), true);
        QCOMPARE(reply["paths"].toArray(),
            (QJsonArray { encoded(QFile::encodeName(first)), encoded(QFile::encodeName(second)) }));
    }

    void navigateAndChoose()
    {
        QTemporaryDir root;
        const auto sub = root.filePath("new");
        QVERIFY(QDir().mkdir(sub));
        writeFile(root.filePath("file"));
        Picker picker({ { "method", "OpenFile" }, { "folder", root.path() } });
        QSignalSpy done(&picker, &Picker::finished);
        load(picker, root.path());
        picker.folder()->selectPath(sub);
        picker.accept();
        QTRY_VERIFY(!picker.busy() && !picker.folder()->loading());
        QCOMPARE(done.size(), 0);
        QCOMPARE(picker.folder()->path(), sub);
        picker.go(QStringLiteral("../file"));
        QTRY_VERIFY(!picker.busy() && !picker.folder()->loading());
        QCOMPARE(picker.folder()->selectedPaths(), QStringList { root.filePath("file") });
        picker.accept();
        QTRY_COMPARE(done.size(), 1);
        QCOMPARE(
            result(done).value("paths").toArray(), QJsonArray { encoded(QFile::encodeName(root.filePath("file"))) });
        QVERIFY(!result(done).value("writable").toBool());
    }

    void directoryOnly()
    {
        QTemporaryDir root;
        writeFile(root.filePath("not-a-folder"));
        Picker picker({ { "method", "OpenFile" }, { "folder", root.path() }, { "directory", true } });
        QSignalSpy done(&picker, &Picker::finished);
        load(picker, root.path());
        QCOMPARE(picker.folder()->rowCount(), 0);
        picker.makeFolder(QStringLiteral("../forbidden"));
        QVERIFY(!picker.error().isEmpty());
        picker.makeFolder(QStringLiteral("new"));
        QTRY_VERIFY(!picker.busy() && !picker.folder()->loading());
        QCOMPARE(picker.folder()->path(), root.filePath("new"));
        picker.accept();
        QTRY_COMPARE(done.size(), 1);
        QCOMPARE(
            result(done).value("paths").toArray(), QJsonArray { encoded(QFile::encodeName(root.filePath("new"))) });
    }

    void removedFolder_data()
    {
        QTest::addColumn<QString>("method");
        QTest::newRow("select") << QStringLiteral("OpenFile");
        QTest::newRow("batch") << QStringLiteral("SaveFiles");
    }

    void removedFolder()
    {
        QFETCH(QString, method);
        QTemporaryDir root;
        const auto sub = root.filePath("chosen");
        QVERIFY(QDir().mkdir(sub));
        Picker picker({ { "method", method }, { "folder", root.path() }, { "directory", true },
            { "files", QJsonArray { encoded("file") } } });
        QSignalSpy done(&picker, &Picker::finished);
        load(picker, root.path());
        picker.folder()->selectPath(sub);
        picker.writable(true);
        QVERIFY(QDir().rmdir(sub));
        picker.folder()->reload();
        QTRY_VERIFY(!picker.folder()->loading());
        QCOMPARE(picker.folder()->selectionCount(), 0);
        picker.accept();
        QTRY_VERIFY(!picker.busy());
        QCOMPARE(done.count(), 0);
        QVERIFY(!picker.error().isEmpty());
        // Explicitly choosing the background now chooses the parent.
        picker.folder()->clearSelection();
        picker.accept();
        QTRY_COMPARE(done.count(), 1);
        const auto expected = method == QLatin1String("OpenFile") ? root.path() : root.filePath("file");
        QCOMPARE(result(done).value("paths").toArray(), QJsonArray { encoded(QFile::encodeName(expected)) });
    }

    void removedPartOfSelection()
    {
        QTemporaryDir root;
        const auto first = root.filePath("first.txt");
        const auto second = root.filePath("second.txt");
        writeFile(first);
        writeFile(second);
        Picker picker({ { "method", "OpenFile" }, { "folder", root.path() }, { "multiple", true } });
        QSignalSpy done(&picker, &Picker::finished);
        load(picker, root.path());
        picker.folder()->selectAll();
        QCOMPARE(picker.folder()->selectionCount(), 2);
        QVERIFY(QFile::remove(first));
        picker.folder()->reload();
        QTRY_VERIFY(!picker.folder()->loading());
        QCOMPARE(picker.folder()->selectionCount(), 1);
        picker.accept();
        QTRY_VERIFY(!picker.busy());
        QCOMPARE(done.count(), 0);
        QVERIFY(!picker.error().isEmpty());
        picker.folder()->select(0);
        picker.accept();
        QTRY_COMPARE(done.count(), 1);
        QCOMPARE(result(done).value("paths").toArray(), QJsonArray { encoded(QFile::encodeName(second)) });
    }

    void searchRetiresPendingChoice()
    {
        QTemporaryDir root;
        const auto sub = root.filePath("chosen");
        QVERIFY(QDir().mkdir(sub));
        Picker picker({ { "method", "OpenFile" }, { "folder", root.path() }, { "directory", true } });
        QSignalSpy done(&picker, &Picker::finished);
        load(picker, root.path());
        picker.folder()->selectPath(sub);
        picker.accept();
        QVERIFY(picker.busy());
        picker.folder()->setSearch("other");
        QTRY_VERIFY(!picker.busy() && !picker.folder()->loading());
        QCOMPARE(done.count(), 0);
        QVERIFY(!picker.error().isEmpty());
        picker.folder()->setSearch({});
        QTRY_VERIFY(!picker.folder()->loading());
        QCOMPARE(picker.folder()->selectionCount(), 0);
        QVERIFY(picker.error().isEmpty());
        picker.accept();
        QTRY_COMPARE(done.count(), 1);
        QCOMPARE(result(done).value("paths").toArray(), QJsonArray { encoded(QFile::encodeName(root.path())) });
    }

    void changedDestinationDuringCheck()
    {
        QTemporaryDir root;
        const auto sub = root.filePath("chosen");
        QVERIFY(QDir().mkdir(sub));
        Picker picker({ { "method", "SaveFiles" }, { "folder", root.path() }, { "directory", true },
            { "files", QJsonArray { encoded("file") } } });
        QSignalSpy done(&picker, &Picker::finished);
        load(picker, root.path());
        picker.folder()->selectPath(sub);
        delay().start(vela::files::removal::directoryObject(sub).inode);
        auto release = qScopeGuard([] { delay().stop(); });
        picker.accept();
        QTRY_VERIFY(delay().guiRead.load() || delay().paused.available());
        QVERIFY(!delay().guiRead.load());
        QVERIFY(delay().paused.tryAcquire());
        QVERIFY(QDir().rename(sub, root.filePath("before")));
        QVERIFY(QDir().mkdir(sub));
        release.dismiss();
        delay().stop();
        QTRY_VERIFY(!picker.busy() && !picker.folder()->loading());
        QCOMPARE(done.count(), 0);
        QVERIFY(!picker.error().isEmpty());
        QVERIFY(!QFileInfo::exists(root.filePath("chosen/file")));
    }

    void hiddenParentDuringSearch()
    {
        QTemporaryDir root;
        QVERIFY(QDir().mkdir(root.filePath(".private")));
        const auto hidden = root.filePath(".private/report.txt");
        writeFile(hidden);
        Picker picker({ { "method", "OpenFile" }, { "folder", root.path() } });
        load(picker, root.path());
        auto* model = picker.folder();
        model->setSearch("report");
        QTRY_VERIFY(!model->loading());
        QCOMPARE(model->rowCount(), 0);
        model->setShowHidden(true);
        QTRY_VERIFY(!model->loading());
        QCOMPARE(model->rowCount(), 1);
        QCOMPARE(model->pathAt(0), hidden);
        model->setShowHidden(false);
        QTRY_VERIFY(!model->loading());
        QCOMPARE(model->rowCount(), 0);
    }

    void hidingASelectionRetiresAcceptance_data()
    {
        QTest::addColumn<bool>("recursive");
        QTest::newRow("hidden file") << false;
        QTest::newRow("hidden parent") << true;
    }

    void hidingASelectionRetiresAcceptance()
    {
        QFETCH(bool, recursive);
        QTemporaryDir root;
        QVERIFY(QDir().mkdir(root.filePath(".private")));
        const auto hidden = root.filePath(recursive ? ".private/report.txt" : ".report.txt");
        writeFile(hidden);
        Picker picker({ { "method", "OpenFile" }, { "folder", root.path() } });
        QSignalSpy done(&picker, &Picker::finished);
        load(picker, root.path());
        auto* model = picker.folder();
        model->setShowHidden(true);
        if (recursive) {
            model->setSearch("report");
        }
        QTRY_VERIFY(!model->loading() && model->indexOf(hidden) >= 0);
        model->selectPath(hidden);
        picker.accept();
        QVERIFY(picker.busy());
        model->setShowHidden(false);
        QTRY_VERIFY(!picker.busy() && !model->loading());
        QCOMPARE(model->selectionCount(), 0);
        QCOMPARE(done.count(), 0);
        QVERIFY(!picker.error().isEmpty());
    }

    void selectedMountRoot()
    {
        QTemporaryDir root;
        const auto sub = root.filePath("volume");
        QVERIFY(QDir().mkdir(sub));
        mountedInode = vela::files::removal::directoryObject(sub).inode;
        auto cleanup = qScopeGuard([] { mountedInode = 0; });
        QVERIFY(!vela::files::removal::identify(sub).valid());
        Picker picker({ { "method", "OpenFile" }, { "folder", root.path() }, { "directory", true } });
        QSignalSpy done(&picker, &Picker::finished);
        load(picker, root.path());
        picker.folder()->selectPath(sub);
        picker.accept();
        QTRY_VERIFY(!picker.busy());
        QCOMPARE(done.count(), 1);
        QCOMPARE(result(done).value("paths").toArray(), QJsonArray { encoded(QFile::encodeName(sub)) });
        QVERIFY(!vela::files::removal::identify(sub).valid());
    }

    void save()
    {
        QTemporaryDir root;
        Picker picker({ { "method", "SaveFile" }, { "folder", root.path() }, { "name", "a #.txt" } });
        QSignalSpy done(&picker, &Picker::finished);
        load(picker, root.path());
        QCOMPARE(picker.name(), QStringLiteral("a #.txt"));
        picker.setName(QStringLiteral("../outside"));
        picker.accept();
        QTRY_VERIFY(!picker.busy());
        QCOMPARE(done.size(), 0);
        QVERIFY(!picker.error().isEmpty());
        picker.setName(QStringLiteral("report.pdf"));
        picker.accept();
        QTRY_COMPARE(done.size(), 1);
        auto path = root.filePath("report.pdf");
        QCOMPARE(result(done).value("paths").toArray(), QJsonArray { encoded(QFile::encodeName(path)) });
        QVERIFY(!QFileInfo::exists(path));
    }

    void saveSearchResult()
    {
        QTemporaryDir root;
        QVERIFY(QDir().mkpath(root.filePath("one/two")));
        const auto nested = root.filePath("one/two/report.txt");
        writeFile(nested);
        writeFile(root.filePath("report.txt"));
        Picker picker({ { "method", "SaveFile" }, { "folder", root.path() } });
        QSignalSpy done(&picker, &Picker::finished);
        QSignalSpy overwrite(&picker, &Picker::confirmReplace);
        load(picker, root.path());
        auto* model = picker.folder();
        model->setSearch("report");
        QTRY_VERIFY(!model->loading());
        QCOMPARE(model->rowCount(), 2);
        model->select(model->indexOf(nested));
        picker.setName("report.txt");
        picker.accept();
        QTRY_VERIFY(!picker.busy());
        QCOMPARE(overwrite.size(), 1);
        QCOMPARE(overwrite.first().first().toString(), nested);
        picker.replace();
        QTRY_COMPARE(done.size(), 1);
        QCOMPARE(result(done).value("paths").toArray(), QJsonArray { encoded(QFile::encodeName(nested)) });
    }

    void deletedSearchResult()
    {
        QTemporaryDir root;
        QVERIFY(QDir().mkdir(root.filePath("one")));
        const auto nested = root.filePath("one/report.txt");
        writeFile(nested);
        writeFile(root.filePath("report.txt"));
        Picker picker({ { "method", "SaveFile" }, { "folder", root.path() } });
        QSignalSpy done(&picker, &Picker::finished);
        QSignalSpy overwrite(&picker, &Picker::confirmReplace);
        load(picker, root.path());
        auto* model = picker.folder();
        model->setSearch("report");
        QTRY_VERIFY(!model->loading());
        model->select(model->indexOf(nested));
        picker.setName("report.txt");
        QVERIFY(QFile::remove(nested));
        model->reload();
        QTRY_VERIFY(!model->loading());
        QCOMPARE(model->selectionCount(), 0);
        picker.accept();
        QTRY_VERIFY(!picker.busy());
        QCOMPARE(overwrite.size(), 0);
        QVERIFY(!picker.error().isEmpty());
        QCOMPARE(done.size(), 0);
        picker.setName("different.txt");
        picker.accept();
        QTRY_COMPARE(done.size(), 1);
        QCOMPARE(result(done).value("paths").toArray(),
            QJsonArray { encoded(QFile::encodeName(root.filePath("different.txt"))) });
    }

    void onlyFollowTheRequestedDrive()
    {
        QTemporaryDir home;
        QTemporaryDir usb;
        QTemporaryDir other;
        Picker picker({ { "method", "OpenFile" }, { "folder", home.path() } });
        load(picker, home.path());
        QSignalSpy asked(&picker, &Picker::mountRequested);
        picker.openVolume("usb");
        QVERIFY(picker.busy() && picker.visiting());
        picker.openVolume("usb");
        QCOMPARE(asked.size(), 1);
        picker.go(other.path());
        QTRY_COMPARE(picker.folder()->path(), other.path());
        picker.mounted("usb", usb.path(), {});
        QCOMPARE(picker.folder()->path(), other.path());
        picker.openVolume("usb");
        picker.openVolume("another");
        QCOMPARE(asked.size(), 3);
        picker.mounted("usb", {}, "late");
        QVERIFY(picker.busy() && picker.error().isEmpty());
        picker.mounted("another", {}, "refused");
        QVERIFY(!picker.busy());
        QCOMPARE(picker.error(), "refused");
        picker.openVolume("usb");
        picker.mounted("usb", {}, {}); // Authorization was dismissed.
        QVERIFY(!picker.busy() && picker.error().isEmpty());
        picker.openVolume("usb");
        picker.mounted("usb", usb.path(), {});
        QTRY_COMPARE(picker.folder()->path(), usb.path());
        QVERIFY(!picker.busy());
        picker.openVolume("another");
        picker.cancel();
        picker.mounted("another", other.path(), {});
        QCOMPARE(picker.folder()->path(), usb.path());
    }

    void closeDuringSlowVisit()
    {
        QTemporaryDir root;
        const auto inode = vela::files::removal::directoryObject(root.path()).inode;
        QVERIFY(inode);
        delay().start(inode);
        auto release = qScopeGuard([] { delay().stop(); });
        QPointer<QFutureWatcherBase> watcher;
        {
            Picker picker({ { "method", "OpenFile" }, { "folder", root.path() } });
            picker.begin();
            watcher = picker.findChild<QFutureWatcherBase*>();
            QVERIFY(watcher);
            QTRY_VERIFY(delay().guiRead.load() || delay().paused.available());
            QVERIFY(!delay().guiRead.load());
            QVERIFY(delay().paused.tryAcquire());
        }
        QVERIFY(!watcher);
        release.dismiss();
        delay().stop();
        QTRY_VERIFY(!QThreadPool::globalInstance()->activeThreadCount());
        QCoreApplication::processEvents();
    }

    void redirectSlowVisit()
    {
        QTemporaryDir root;
        QTemporaryDir slow;
        QTemporaryDir fast;
        Picker picker({ { "method", "OpenFile" }, { "folder", root.path() } });
        load(picker, root.path());
        QSignalSpy entered(&picker, &Picker::entered);
        const auto inode = vela::files::removal::directoryObject(slow.path()).inode;
        QVERIFY(inode);
        delay().start(inode);
        auto release = qScopeGuard([] { delay().stop(); });
        picker.go(slow.path());
        QTRY_VERIFY(delay().guiRead.load() || delay().paused.available());
        QVERIFY(!delay().guiRead.load());
        QVERIFY(delay().paused.tryAcquire());
        picker.go(fast.path());
        QTRY_COMPARE(picker.folder()->path(), fast.path());
        QTRY_VERIFY(!picker.busy() && !picker.folder()->loading());
        release.dismiss();
        delay().stop();
        QTRY_VERIFY(!QThreadPool::globalInstance()->activeThreadCount());
        QTRY_VERIFY(!picker.findChild<QFutureWatcherBase*>());
        QCOMPARE(entered.count(), 1);
        QCOMPARE(picker.folder()->path(), fast.path());
        writeFile(fast.filePath("arrived"));
        QTRY_COMPARE(picker.folder()->rowCount(), 1);
    }

    void editLocationRetiresPendingVisit()
    {
        QTemporaryDir root;
        QTemporaryDir other;
        Picker picker({ { "method", "OpenFile" }, { "folder", root.path() } });
        picker.begin();
        picker.cancelVisit();
        QTRY_VERIFY(!picker.busy() && !picker.folder()->loading());
        QCOMPARE(picker.folder()->path(), root.path());

        QSignalSpy entered(&picker, &Picker::entered);
        picker.go(other.path());
        picker.cancelVisit();
        QVERIFY(!picker.busy());
        picker.openVolume("usb");
        picker.cancelVisit();
        picker.mounted("usb", other.path(), {});
        QTRY_VERIFY(!QThreadPool::globalInstance()->activeThreadCount());
        QCoreApplication::processEvents();
        QVERIFY(!picker.busy());
        QCOMPARE(entered.size(), 0);
        QCOMPARE(picker.folder()->path(), root.path());
    }

    void hiddenOrFilteredAddress()
    {
        QTemporaryDir root;
        const auto hidden = root.filePath(".file.txt");
        const auto image = root.filePath("other.png");
        writeFile(hidden);
        writeFile(image);
        QJsonArray filters { QJsonObject { { "globs", QJsonArray { "*.txt" } } } };
        Picker picker({ { "method", "OpenFile" }, { "folder", root.path() }, { "filters", filters }, { "filter", 0 } });
        load(picker, root.path());
        picker.go(image);
        QTRY_VERIFY(!picker.busy() && !picker.folder()->loading());
        QVERIFY(!picker.error().isEmpty());
        QCOMPARE(picker.folder()->selectionCount(), 0);
        picker.go(hidden);
        QTRY_VERIFY(!picker.busy() && !picker.folder()->loading());
        QCOMPARE(picker.folder()->selectedPaths(), QStringList { hidden });
        QVERIFY(picker.error().isEmpty());
    }

    void editedInPlace()
    {
        QTemporaryDir root;
        const auto path = root.filePath("current.log");
        writeFile(path);
        Picker picker({ { "method", "OpenFile" }, { "folder", root.path() } });
        QSignalSpy done(&picker, &Picker::finished);
        load(picker, root.path());
        picker.folder()->select(0);
        const auto key = picker.folder()->listedKey(path);
        QTest::qWait(10);
        QFile log(path);
        QVERIFY(log.open(QIODevice::Append));
        QCOMPARE(log.write("during selection"), 16);
        log.close();
        QVERIFY(key != vela::files::removal::entryKey(path));
        picker.accept();
        QTRY_VERIFY(!picker.busy());
        if (!vela::files::removal::identify(path).item.birth) {
            // Without a birth time, an inode in this slot may be new.
            QVERIFY(!picker.error().isEmpty());
            return;
        }
        QCOMPARE(done.size(), 1);
        QCOMPARE(result(done).value("paths").toArray(), QJsonArray { encoded(QFile::encodeName(path)) });
    }

    void unrelatedRefreshWhileReplacing()
    {
        QTemporaryDir root;
        const auto chosen = root.filePath("report.pdf");
        writeFile(chosen);
        Picker picker({ { "method", "SaveFile" }, { "file", chosen } });
        QSignalSpy done(&picker, &Picker::finished);
        QSignalSpy overwrite(&picker, &Picker::confirmReplace);
        load(picker, root.path());
        picker.accept();
        QTRY_COMPARE(overwrite.size(), 1);
        writeFile(root.filePath("another"));
        picker.folder()->reload();
        QTRY_VERIFY(!picker.folder()->loading());
        QCOMPARE(picker.folder()->rowCount(), 2);
        picker.replace();
        QTRY_VERIFY(!picker.busy());
        QCOMPARE(done.size(), 1);
        QCOMPARE(result(done).value("paths").toArray(), QJsonArray { encoded(QFile::encodeName(chosen)) });
    }

    void newFolderErrorSurvivesRefresh()
    {
        QTemporaryDir root;
        QVERIFY(QDir().mkdir(root.filePath("kept")));
        Picker picker({ { "method", "SaveFile" }, { "folder", root.path() } });
        load(picker, root.path());
        picker.makeFolder("kept");
        QTRY_VERIFY(!picker.busy() && !picker.folder()->loading());
        QVERIFY(!picker.error().isEmpty());
        picker.setName("next");
        QVERIFY(picker.error().isEmpty());
    }

    void changedLinkTarget()
    {
        QTemporaryDir root;
        const auto target = root.filePath("report.pdf");
        const auto link = root.filePath("shortcut.pdf");
        writeFile(target);
        QVERIFY(QFile::link(target, link));
        Picker picker({ { "method", "SaveFile" }, { "file", link } });
        QSignalSpy done(&picker, &Picker::finished);
        QSignalSpy overwrite(&picker, &Picker::confirmReplace);
        load(picker, root.path());
        picker.accept();
        QTRY_COMPARE(overwrite.size(), 1);
        QCOMPARE(overwrite.first().first().toString(), link);
        QVERIFY(QFile::rename(target, root.filePath("yesterday.pdf")));
        writeFile(target);
        picker.replace();
        QTRY_VERIFY(!picker.busy() && !picker.folder()->loading());
        QCOMPARE(done.count(), 0);
        QVERIFY(!picker.error().isEmpty());
        picker.accept();
        QTRY_COMPARE(overwrite.size(), 2);
        picker.replace();
        QTRY_COMPARE(done.count(), 1);
        QCOMPARE(result(done).value("paths").toArray(), QJsonArray { encoded(QFile::encodeName(link)) });
    }

    void editDuringVisit_data()
    {
        QTest::addColumn<bool>("initial");
        QTest::addColumn<bool>("existing");
        QTest::newRow("initial-file") << true << true;
        QTest::newRow("initial-name") << true << false;
        QTest::newRow("address-file") << false << true;
        QTest::newRow("address-name") << false << false;
    }

    void editDuringVisit()
    {
        QFETCH(bool, initial);
        QFETCH(bool, existing);
        QTemporaryDir root;
        const auto sub = root.filePath("sub");
        QVERIFY(QDir().mkdir(sub));
        const auto suggestion = root.filePath("sub/first.txt");
        if (existing) {
            writeFile(suggestion);
        }
        Picker picker(
            { { "method", "SaveFile" }, { "folder", root.path() }, { "file", initial ? suggestion : QString() } });
        QSignalSpy done(&picker, &Picker::finished);
        if (initial) {
            picker.begin();
        } else {
            load(picker, root.path());
            picker.go(suggestion);
        }
        QVERIFY(picker.visiting());
        // Before dispatching the result, change the name in the editor.
        picker.setName("mine.txt");
        QTRY_VERIFY(!picker.busy() && !picker.folder()->loading());
        QCOMPARE(picker.folder()->path(), sub);
        QCOMPARE(picker.name(), QStringLiteral("mine.txt"));
        QCOMPARE(picker.folder()->selectionCount(), 0);
        picker.accept();
        QTRY_COMPARE(done.count(), 1);
        QCOMPARE(result(done).value("paths").toArray(),
            QJsonArray { encoded(QFile::encodeName(root.filePath("sub/mine.txt"))) });
    }

    void revealAddress()
    {
        QTemporaryDir root;
        const auto target = root.filePath("z.txt");
        writeFile(target);
        writeFile(root.filePath("a.txt"));
        Picker picker({ { "method", "OpenFile" }, { "folder", root.path() } });
        load(picker, root.path());
        QSignalSpy appeared(picker.folder(), &FolderModel::pathAppeared);
        picker.go(target);
        QTRY_VERIFY(!picker.busy() && !picker.folder()->loading());
        QCOMPARE(picker.folder()->selectedPaths(), QStringList { target });
        QCOMPARE(appeared.size(), 1);
        QCOMPARE(appeared.first().first().toInt(), picker.folder()->indexOf(target));
        QVERIFY(!appeared.first().last().toBool());
    }

    void acceptBeforeListing_data()
    {
        QTest::addColumn<bool>("existing");
        QTest::newRow("new file") << false;
        QTest::newRow("replace") << true;
    }

    void acceptBeforeListing()
    {
        QFETCH(bool, existing);
        QTemporaryDir root;
        const auto suggestion = root.filePath("report.txt");
        if (existing) {
            writeFile(suggestion);
        }
        Picker picker({ { "method", "SaveFile" }, { "file", suggestion } });
        QSignalSpy done(&picker, &Picker::finished);
        QSignalSpy overwrite(&picker, &Picker::confirmReplace);
        connect(&picker, &Picker::entered, &picker, [&] {
            QVERIFY(picker.folder()->loading());
            QCOMPARE(picker.name(), QStringLiteral("report.txt"));
            picker.accept();
        });
        load(picker, root.path());
        QCOMPARE(overwrite.count(), existing ? 1 : 0);
        if (existing) {
            QCOMPARE(done.count(), 0);
            picker.replace();
            QTRY_VERIFY(!picker.busy());
        }
        QCOMPARE(done.count(), 1);
        QCOMPARE(result(done).value("paths").toArray(), QJsonArray { encoded(QFile::encodeName(suggestion)) });
        QCOMPARE(QFileInfo::exists(suggestion), existing);
        if (existing) {
            QFile file(suggestion);
            QVERIFY(file.open(QIODevice::ReadOnly));
            QCOMPARE(file.readAll(), QByteArray("before"));
        }
    }

    void missingSuggestionDuringSave_data()
    {
        QTest::addColumn<bool>("cursor");
        QTest::newRow("empty") << false;
        QTest::newRow("cursor only") << true;
    }

    void missingSuggestionDuringSave()
    {
        QFETCH(bool, cursor);
        QTemporaryDir root;
        writeFile(root.filePath("another.txt"));
        const auto suggestion = root.filePath("future.txt");
        Picker picker({ { "method", "SaveFile" }, { "file", suggestion } });
        load(picker, root.path());
        QSignalSpy done(&picker, &Picker::finished);
        QSignalSpy edited(picker.folder(), &FolderModel::selectionEdited);
        if (cursor) {
            picker.folder()->setCurrentIndex(0);
        }
        QCOMPARE(picker.folder()->selectionCount(), 0);
        picker.accept();
        QVERIFY(picker.busy());
        // A listing completing during validation can try to reveal a
        // suggested name that does not exist yet. It changes no choice.
        picker.folder()->selectPath(suggestion);
        QCOMPARE(edited.count(), 0);
        QTRY_COMPARE(done.count(), 1);
        QCOMPARE(result(done).value("paths").toArray(), QJsonArray { encoded(QFile::encodeName(suggestion)) });
        QVERIFY(!QFileInfo::exists(suggestion));
    }

    void lateSuggestion()
    {
        QTemporaryDir root;
        const auto suggestion = root.filePath("first.txt");
        Picker picker({ { "method", "SaveFile" }, { "file", suggestion } });
        QSignalSpy done(&picker, &Picker::finished);
        load(picker, root.path());
        QCOMPARE(picker.name(), QStringLiteral("first.txt"));
        picker.setName("mine.txt");
        writeFile(suggestion);
        picker.folder()->reload();
        QTRY_VERIFY(!picker.folder()->loading());
        QCOMPARE(picker.name(), QStringLiteral("mine.txt"));
        QCOMPARE(picker.folder()->selectionCount(), 0);
        picker.accept();
        QTRY_COMPARE(done.count(), 1);
        QCOMPARE(result(done).value("paths").toArray(),
            QJsonArray { encoded(QFile::encodeName(root.filePath("mine.txt"))) });
        QVERIFY(!QFileInfo::exists(root.filePath("mine.txt")));
    }

    void replaceChanged()
    {
        QTemporaryDir root;
        const auto file = root.filePath("report.pdf");
        writeFile(file);
        Picker picker({ { "method", "SaveFile" }, { "file", file } });
        QSignalSpy done(&picker, &Picker::finished);
        QSignalSpy overwrite(&picker, &Picker::confirmReplace);
        load(picker, root.path());
        QCOMPARE(picker.name(), QStringLiteral("report.pdf"));
        picker.accept();
        QTRY_COMPARE(overwrite.size(), 1);
        QCOMPARE(overwrite.first().first().toString(), file);
        QCOMPARE(done.size(), 0);
        QVERIFY(QFile::rename(file, root.filePath("old")));
        writeFile(file);
        picker.replace();
        QTRY_VERIFY(!picker.busy() && !picker.folder()->loading());
        QCOMPARE(done.size(), 0);
        QVERIFY(!picker.error().isEmpty());
        picker.accept();
        QTRY_COMPARE(overwrite.size(), 2);
        picker.replace();
        QTRY_COMPARE(done.size(), 1);
        QCOMPARE(result(done).value("paths").toArray(), QJsonArray { encoded(QFile::encodeName(file)) });
        QFile unchanged(file);
        QVERIFY(unchanged.open(QIODevice::ReadOnly));
        QCOMPARE(unchanged.readAll(), QByteArray("before"));
    }

    void completedWriteRechecksTheMimeFilter()
    {
        QTemporaryDir root;
        const QJsonArray filters { QJsonObject { { "types", QJsonArray { "image/png" } } } };
        Picker picker({ { "method", "OpenFile" }, { "folder", root.path() }, { "filters", filters }, { "filter", 0 } });
        load(picker, root.path());
        auto* model = picker.folder();
        QSignalSpy changes(model, &FolderModel::loadingChanged);
        QFile stream(root.filePath("incoming"));
        QVERIFY(stream.open(QIODevice::WriteOnly));
        QTRY_VERIFY(changes.size() >= 2 && !model->loading());
        QCOMPARE(model->rowCount(), 0);
        const QByteArray header = QByteArray::fromHex("89504e470d0a1a0a0000000d49484452");
        QCOMPARE(stream.write(header), header.size());
        stream.close();
        QTRY_VERIFY(!model->loading() && model->rowCount() == 1);
        QCOMPARE(model->pathAt(0), stream.fileName());
        model->select(0);
        QCOMPARE(model->selectionSize(), header.size());
    }

    void eventsDuringALongListing()
    {
        QTemporaryDir root;
        writeFile(root.filePath("first"));
        Picker picker({ { "method", "OpenFile" }, { "folder", root.path() } });
        load(picker, root.path());
        auto* model = picker.folder();
        QSignalSpy changes(model, &FolderModel::loadingChanged);
        delay().start(vela::files::removal::directoryObject(root.path()).inode);
        auto release = qScopeGuard([] { delay().stop(); });
        model->reload();
        QTRY_VERIFY(delay().guiRead.load() || delay().paused.available());
        QVERIFY(!delay().guiRead.load());
        QVERIFY(delay().paused.tryAcquire());
        for (int i = 0; i < 2; ++i) {
            writeFile(root.filePath(QString::number(i)));
            QTest::qWait(360);
        }
        // While this read is stalled, further watch events must not
        // discard it or launch more copies of the walk.
        QCOMPARE(changes.size(), 1);
        release.dismiss();
        delay().stop();
        QTRY_VERIFY(changes.size() >= 4 && !model->loading());
        QCOMPARE(changes.size(), 4);
        QCOMPARE(model->rowCount(), 3);
        QVERIFY(model->indexOf(root.filePath("1")) >= 0);
    }

    void caseInsensitiveBatch()
    {
        QTemporaryDir root;
        const QByteArray composed = QStringLiteral("Caf\u00e9.txt").toUtf8();
        const QByteArray decomposed = QStringLiteral("cafe\u0301").toUtf8();
        QJsonArray names { encoded("Photo.JPG"), encoded("PHOTO (1).JPG"), encoded("photo.jpg"), encoded(composed),
            encoded(decomposed + ".txt"), encoded("\xff.TXT"), encoded("\xff.txt") };
        Picker picker(
            { { "method", "SaveFiles" }, { "directory", true }, { "folder", root.path() }, { "files", names } });
        QSignalSpy done(&picker, &Picker::finished);
        load(picker, root.path());
        picker.accept();
        QTRY_COMPARE(done.size(), 1);
        const auto prefix = QFile::encodeName(root.path()) + '/';
        QCOMPARE(result(done).value("paths").toArray(),
            (QJsonArray { encoded(prefix + "Photo.JPG"), encoded(prefix + "PHOTO (1).JPG"),
                encoded(prefix + "photo (2).jpg"), encoded(prefix + composed),
                encoded(prefix + decomposed + " (1).txt"), encoded(prefix + "\xff.TXT"),
                encoded(prefix + "\xff (1).txt") }));
        QVERIFY(QDir(root.path()).isEmpty());
    }

    void saveFiles()
    {
        QTemporaryDir root;
        const auto old = root.filePath("a.png");
        writeFile(old);
        QVERIFY(!::symlink("missing", QFile::encodeName(root.filePath("a (1).png")).constData()));
        QJsonArray names { encoded("a.png"), encoded("a.png"), encoded("\xff.bin") };
        Picker picker(
            { { "method", "SaveFiles" }, { "directory", true }, { "folder", root.path() }, { "files", names } });
        QSignalSpy done(&picker, &Picker::finished);
        load(picker, root.path());
        picker.accept();
        QTRY_COMPARE(done.size(), 1);
        auto prefix = QFile::encodeName(root.path()) + '/';
        QCOMPARE(result(done).value("paths").toArray(),
            (QJsonArray {
                encoded(prefix + "a (2).png"), encoded(prefix + "a (3).png"), encoded(prefix + "\xff.bin") }));
        QVERIFY(!QFileInfo::exists(root.filePath("a (2).png")));
    }

    void cancelWhileChecking()
    {
        QTemporaryDir root;
        Picker picker({ { "method", "SaveFile" }, { "folder", root.path() }, { "name", "file.txt" } });
        QSignalSpy done(&picker, &Picker::finished);
        load(picker, root.path());
        picker.accept();
        QVERIFY(picker.busy());
        picker.cancel();
        picker.cancel();
        QTRY_VERIFY(!QThreadPool::globalInstance()->activeThreadCount());
        QCoreApplication::processEvents();
        QCOMPARE(done.size(), 1);
        QCOMPARE(result(done).value("response").toInt(), 1);
        QVERIFY(!QFileInfo::exists(root.filePath("file.txt")));
    }
};

QTEST_MAIN(PickerTest)
#include "picker_test.moc"
