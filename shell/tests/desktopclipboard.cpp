// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "desktopmodel.h"
#include "fileproperties.h"
#include "links.h"
#include "permanentremoval.h"

#include <QAbstractItemModelTester>
#include <QClipboard>
#include <QGuiApplication>
#include <QMimeData>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QThreadPool>
#include <QUrl>

#include <cerrno>
#include <functional>
#include <sys/stat.h>
#include <unistd.h>

namespace {
thread_local quint64 mountInode = 0;
thread_local bool refuseMode = false;
thread_local const std::function<void()>* afterMode = nullptr;
thread_local const std::function<void()>* beforeNameCheck = nullptr;
thread_local const std::function<void()>* afterNameCheck = nullptr;
} // namespace

// Exercise mount roots and non-owner permissions with ordinary temporary
// files. No real mount, second user or elevated privileges are needed.
extern "C" int __real_statx(int fd, const char* path, int flags, unsigned mask, struct statx* info);
extern "C" int __wrap_statx(int fd, const char* path, int flags, unsigned mask, struct statx* info)
{
    if (beforeNameCheck && *path) {
        const auto write = beforeNameCheck;
        beforeNameCheck = nullptr;
        (*write)();
    }
    const int result = __real_statx(fd, path, flags, mask, info);
    if (afterNameCheck && *path) {
        const auto write = afterNameCheck;
        afterNameCheck = nullptr;
        (*write)();
    }
    if (result == 0 && mountInode && info->stx_ino == mountInode) {
        info->stx_attributes |= STATX_ATTR_MOUNT_ROOT;
        info->stx_attributes_mask |= STATX_ATTR_MOUNT_ROOT;
    }
    return result;
}

extern "C" int __real_chmod(const char* path, mode_t mode);
extern "C" int __wrap_chmod(const char* path, mode_t mode)
{
    if (refuseMode && QByteArrayView(path).startsWith("/proc/self/fd/")) {
        errno = EPERM;
        return -1;
    }
    const int result = __real_chmod(path, mode);
    if (result == 0 && afterMode && QByteArrayView(path).startsWith("/proc/self/fd/")) {
        (*afterMode)();
    }
    return result;
}

class DesktopClipboardTest : public QObject {
    Q_OBJECT

private slots:
    void moveSelectionOnce()
    {
        DesktopModel desktop(nullptr);
        const QDir folder(desktop.directory());
        QStringList paths;
        const auto cleanup = qScopeGuard([&] {
            for (const auto& path : std::as_const(paths)) {
                QFile::remove(path);
            }
            QSettings().remove(QStringLiteral("desktop-positions"));
            QSettings().remove(QStringLiteral("desktop"));
        });
        for (int n = 0; n < 100; ++n) {
            QFile file(folder.filePath(QStringLiteral("icon-%1.txt").arg(n)));
            QVERIFY(file.open(QIODevice::NewOnly | QIODevice::WriteOnly));
            paths.append(file.fileName());
        }
        desktop.refresh();
        QCOMPARE(desktop.rowCount(), 101); // plus the Recycle Bin
        const int h = desktop.cellHeight();
        const int w = desktop.cellWidth();
        desktop.setAreaWidth(10 * w);
        desktop.setAreaHeight(105 * h);
        const auto cell = [&](int row) {
            const auto idx = desktop.index(row);
            return QPointF(idx.data(DesktopModel::XRole).toReal(), idx.data(DesktopModel::YRole).toReal());
        };
        const auto origin = cell(0);
        QSignalSpy changed(&desktop, &DesktopModel::dataChanged);
        // The first target overlaps the second icon's original cell.
        desktop.moveIcons(paths, 0, h);
        QCOMPARE(changed.size(), 1);
        QCOMPARE(cell(0), origin);
        for (int row = 1; row <= 100; ++row) {
            QCOMPARE(cell(row), origin + QPointF(0, (row + 1) * h));
        }

        // An explicitly placed Bin wins a collision. Save the resolved cell,
        // so moving the Bin away later does not move the selection again.
        const QString bin = QStringLiteral("trash:/");
        desktop.moveIcons({ bin }, w, 2 * h);
        desktop.moveIcons(paths, w, 0);
        QCOMPARE(cell(0), origin + QPointF(w, 2 * h));
        const auto snapped = cell(1);
        QVERIFY(snapped != cell(0));
        QCOMPARE(cell(2), origin + QPointF(w, 3 * h));
        desktop.moveIcons({ bin }, -w, -2 * h);
        desktop.refresh();
        QCOMPARE(cell(1), snapped);

        desktop.setAlignToGrid(false);
        const auto previous = cell(2);
        desktop.moveIcons(paths, 0.5, 1.5);
        desktop.refresh();
        QCOMPARE(cell(2), previous + QPointF(0.5, 1.5));
        desktop.setAutoArrange(true);
        changed.clear();
        desktop.moveIcons(paths, w, h);
        QCOMPARE(changed.size(), 0);
        QCOMPARE(cell(1), origin + QPointF(0, h));

        // A scattered removal exceeds the incremental update budget.
        QSignalSpy reset(&desktop, &DesktopModel::modelReset);
        QSignalSpy retired(&desktop, &DesktopModel::retired);
        for (int row = 1; row <= 100; row += 2) {
            QVERIFY(QFile::remove(desktop.index(row).data(DesktopModel::PathRole).toString()));
        }
        desktop.refresh();
        QCOMPARE(reset.size(), 1);
        QCOMPARE(retired.size(), 1);
        QCOMPARE(retired.first().first().toStringList().size(), 50);
        QCOMPARE(desktop.rowCount(), 51);
    }

    void incrementalDesktopRefresh()
    {
        DesktopModel desktop(nullptr);
        QAbstractItemModelTester tester(&desktop, QAbstractItemModelTester::FailureReportingMode::QtTest);
        desktop.setAreaHeight(900);
        const QDir folder(desktop.directory());
        QFile b(folder.filePath(QStringLiteral("b.txt")));
        QVERIFY(b.open(QIODevice::NewOnly | QIODevice::WriteOnly));
        b.close();
        desktop.refresh();
        QPersistentModelIndex survivor(desktop.index(1));
        QSignalSpy reset(&desktop, &DesktopModel::modelReset);
        QSignalSpy changed(&desktop, &DesktopModel::dataChanged);
        QSignalSpy retired(&desktop, &DesktopModel::retired);
        desktop.refresh();
        QCOMPARE(changed.size(), 0);
        QFile a(folder.filePath(QStringLiteral("a.txt")));
        QVERIFY(a.open(QIODevice::NewOnly | QIODevice::WriteOnly));
        QCOMPARE(a.write("larger"), 6);
        a.close();
        desktop.refresh();
        QCOMPARE(survivor.row(), 2);
        QCOMPARE(survivor.data(DesktopModel::PathRole).toString(), b.fileName());
        QCOMPARE(changed.size(), 1);
        desktop.sortBy(1); // order by size, moving b before a
        QCOMPARE(survivor.row(), 1);
        QCOMPARE(retired.size(), 0);
        QVERIFY(a.remove());
        desktop.refresh();
        QCOMPARE(retired.size(), 1);
        QCOMPARE(retired.first().first().toStringList(), QStringList { a.fileName() });
        QCOMPARE(reset.size(), 0);
        QVERIFY(survivor.isValid());
        desktop.setShowIcons(false);
        QSignalSpy removed(&desktop, &DesktopModel::rowsRemoved);
        QVERIFY(b.remove());
        desktop.refresh();
        QCOMPARE(removed.size(), 0);
        desktop.setShowIcons(true);
        QCOMPARE(desktop.rowCount(), 1);
        desktop.sortBy(0);
    }

    void emptyOnlyTheConfirmedEntries()
    {
        using namespace vela::files::removal;
        DesktopModel desktop(nullptr);
        const auto files = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/Trash/files/";
        QFile initial(files + "original");
        QVERIFY(initial.open(QIODevice::WriteOnly | QIODevice::NewOnly));
        initial.close();
        auto* bin = qobject_cast<TrashSelection*>(desktop.property("trashSelection").value<QObject*>());
        QVERIFY(bin);
        QSignalSpy ready(bin, &TrashSelection::ready);
        const QString request = bin->request();
        QTRY_COMPARE(ready.size(), 1);
        QCOMPARE(ready.at(0).at(0).toString(), request);
        QCOMPARE(ready.at(0).at(2).toInt(), 1);
        QFile late(files + "arrival");
        QVERIFY(late.open(QIODevice::WriteOnly | QIODevice::NewOnly));
        late.close();
        desktop.emptyTrash(ready.at(0).at(1));
        desktop.emptyTrash(ready.at(0).at(1));
        QTRY_VERIFY(!initial.exists());
        QVERIFY(QThreadPool::globalInstance()->waitForDone(5000));
        QVERIFY(late.exists());
    }

    void dropCapturesDestination()
    {
        using namespace vela::files::removal;
        if (QFileInfo(QCoreApplication::applicationDirPath() + "/vela-files").isExecutable()) {
            QSKIP("A sibling vela-files would take precedence over the test double");
        }
        DesktopModel desktop(nullptr);
        QTemporaryDir root;
        QVERIFY(root.isValid());
        QFile tool(root.filePath("vela-files"));
        QVERIFY(tool.open(QIODevice::NewOnly | QIODevice::WriteOnly));
        tool.write("#!/bin/sh\nprintf '%s\\n' \"$@\" > .args && : > .done\n");
        tool.close();
        QVERIFY(tool.setPermissions(QFile::ReadOwner | QFile::ExeOwner));
        const auto path = qgetenv("PATH");
        const auto restore = qScopeGuard([path] { qputenv("PATH", path); });
        QVERIFY(qputenv("PATH", root.path().toUtf8()));
        const auto url = QUrl::fromLocalFile(tool.fileName()).toString();
        QTemporaryDir folder(desktop.directory() + "/drop-XXXXXX");
        QVERIFY(folder.isValid());
        for (const auto& target : { folder.path(), QString() }) {
            const auto directory = target.isEmpty() ? desktop.directory() : target;
            const auto key = directoryKey(directoryObject(directory));
            QVERIFY(!key.isEmpty());
            desktop.drop({ url }, target, 0, 0);
            QTRY_VERIFY(QFile::exists(directory + "/.done"));
            QFile args(directory + "/.args");
            QVERIFY(args.open(QIODevice::ReadOnly));
            QCOMPARE(args.readAll().split('\n').value(3), QByteArray("--folder=") + key.toUtf8());
            QVERIFY(args.remove());
            QVERIFY(QFile::remove(directory + "/.done"));
        }
    }

    void propertiesCannotRenameBinEntry()
    {
        DesktopModel desktop(nullptr);
        const auto files = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/Trash/files";
        QFile item(files + "/payload");
        QVERIFY(item.open(QIODevice::NewOnly | QIODevice::WriteOnly));
        item.close();
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto alias = root.filePath("bin-alias");
        QVERIFY(QFile::link(files, alias));
        for (const auto& path : { item.fileName(), alias + "/payload" }) {
            QVERIFY(!desktop.canRename(path));
            QVERIFY(!desktop.rename(path, "renamed", vela::files::removal::entryKey(path)));
            QVERIFY(item.exists());
        }
        QVERIFY(item.remove());
    }

    void propertiesUndoAfterModeChange()
    {
        DesktopModel desktop(nullptr);
        FileProperties properties;
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto path = root.filePath("chosen");
        QFile item(path);
        QVERIFY(item.open(QIODevice::NewOnly | QIODevice::WriteOnly));
        item.close();
        QVERIFY(item.setPermissions(QFile::ReadOwner | QFile::WriteOwner));
        for (const bool readOnly : { true, false }) {
            const auto info = properties.describe({ path });
            const auto result =
                properties.setAttributes(info.value("token").toInt(), readOnly ? 1 : -1, readOnly ? -1 : 0600);
            QVERIFY(result.value("success").toBool());
            const auto key = result.value("entryKey").toString();
            QVERIFY(!key.isEmpty());
            QVERIFY(desktop.rename(path, "renamed", key));
            desktop.undo();
            QVERIFY(item.exists());
            QCOMPARE(bool(item.permissions() & QFile::WriteOwner), !readOnly);
        }
    }

    void propertiesCombineModeAndReadOnly_data()
    {
        QTest::addColumn<int>("readOnly");
        QTest::addColumn<int>("requested");
        QTest::addColumn<int>("expected");
        QTest::newRow("remove-all-write-bits") << 1 << 0777 << 0555;
        QTest::newRow("restore-owner-write") << 0 << 0550 << 0750;
        QTest::newRow("explicit-mode-only") << -1 << 0754 << 0754;
    }

    void propertiesCombineModeAndReadOnly()
    {
        QFETCH(int, readOnly);
        QFETCH(int, requested);
        QFETCH(int, expected);
        FileProperties properties;
        QTemporaryDir root;
        QVERIFY(root.isValid());
        QFile item(root.filePath("file"));
        QVERIFY(item.open(QIODevice::NewOnly | QIODevice::WriteOnly));
        item.close();
        QVERIFY(item.setPermissions(readOnly ? QFile::ReadOwner | QFile::WriteOwner : QFile::ReadOwner));
        const auto info = properties.describe({ item.fileName() });
        const auto result = properties.setAttributes(info.value("token").toInt(), readOnly, requested);
        QVERIFY(result.value("success").toBool());
        QCOMPARE(result.value("permissions").toInt(), expected);
        const auto refreshed = properties.describe({ item.fileName() });
        QCOMPARE(refreshed.value("permissions").toInt(), expected);
        QCOMPARE(refreshed.value("readOnly").toBool(), !(expected & 0200));
    }

    void propertiesRenameAfterModeRefusal()
    {
        DesktopModel desktop(nullptr);
        FileProperties properties;
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto path = root.filePath("chosen");
        QFile item(path);
        QVERIFY(item.open(QIODevice::NewOnly | QIODevice::WriteOnly));
        item.close();
        const auto info = properties.describe({ path });
        refuseMode = true;
        const auto reset = qScopeGuard([] { refuseMode = false; });
        const auto result = properties.setAttributes(info.value("token").toInt(), 1, -1);
        QVERIFY(!result.value("success").toBool());
        QCOMPARE(result.value("entryKey"), info.value("entryKey"));
        const auto key = desktop.renameWithKey(path, "renamed", result.value("entryKey").toString());
        QVERIFY(!key.isEmpty());
        QCOMPARE(properties.describe({ root.filePath("renamed") }).value("entryKey").toString(), key);
    }

    void propertiesRetryTracksLinkTarget()
    {
        DesktopModel desktop(nullptr);
        FileProperties properties;
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto link = root.filePath("link");
        const auto renamed = root.filePath("renamed");
        QFile item(root.filePath("target"));
        QVERIFY(item.open(QIODevice::NewOnly | QIODevice::WriteOnly));
        item.close();
        QVERIFY(item.link(link));
        const auto info = properties.describe({ link });
        const int token = info.value("token").toInt();
        const auto applied = properties.setAttributes(token, -1, 0700);
        QVERIFY(applied.value("success").toBool());
        refuseMode = true;
        const auto reset = qScopeGuard([] { refuseMode = false; });
        const auto result = properties.setAttributes(token, 1, -1);
        QVERIFY(!result.value("success").toBool());
        const auto target = result.value("linkTargetKey").toString();
        QVERIFY(!target.isEmpty());
        QCOMPARE(target, applied.value("linkTargetKey").toString());
        QVERIFY(desktop.rename(link, "renamed", result.value("entryKey").toString()));
        QCOMPARE(properties.describe({ renamed }).value("linkTargetKey").toString(), target);
        QVERIFY(QFile::rename(item.fileName(), item.fileName() + ".old"));
        QVERIFY(item.open(QIODevice::NewOnly | QIODevice::WriteOnly));
        item.close();
        QVERIFY(properties.describe({ renamed }).value("linkTargetKey").toString() != target);
    }

    void propertiesMountPermissions()
    {
        using namespace vela::files::removal;
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto path = root.filePath("drive");
        const auto link = root.filePath("alias");
        QVERIFY(QDir().mkdir(path));
        QVERIFY(QFile::link(path, link));
        mountInode = directoryObject(path).inode;
        const auto reset = qScopeGuard([] { mountInode = 0; });
        QVERIFY(mountInode);
        FileProperties properties;
        QVERIFY(!identify(path).valid());
        const auto info = properties.describe({ path });
        QVERIFY(info.value("entryKey").toString().isEmpty());
        const auto result = properties.setAttributes(info.value("token").toInt(), -1, 0500);
        QVERIFY(result.value("success").toBool());
        QVERIFY(!result.contains("entryKey"));
        QVERIFY(!(QFile::permissions(path) & QFile::WriteOwner));
        const auto alias = properties.describe({ link });
        QVERIFY(!alias.value("entryKey").toString().isEmpty());
        QVERIFY(properties.setAttributes(alias.value("token").toInt(), -1, 0700).value("success").toBool());
        QVERIFY(QFile::permissions(path) & QFile::WriteOwner);
        QVERIFY(!identify(path).valid());
    }

    void propertiesApplyOncePerTarget_data()
    {
        QTest::addColumn<bool>("symlink");
        QTest::addColumn<bool>("replace");
        QTest::newRow("hard-link") << false << false;
        QTest::newRow("symlink") << true << false;
        QTest::newRow("replaced-hard-link") << false << true;
        QTest::newRow("replaced-symlink-same-target") << true << true;
    }

    void propertiesApplyOncePerTarget()
    {
        QFETCH(bool, symlink);
        QFETCH(bool, replace);
        FileProperties properties;
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto path = root.filePath("file");
        const auto alias = root.filePath("other/alias");
        QVERIFY(QDir().mkdir(root.filePath("other")));
        QFile item(path);
        QVERIFY(item.open(QIODevice::NewOnly | QIODevice::WriteOnly));
        item.close();
        if (symlink) {
            QVERIFY(QFile::link(path, alias));
        } else {
            QCOMPARE(::link(QFile::encodeName(path).constData(), QFile::encodeName(alias).constData()), 0);
        }
        const auto info = properties.describe({ path, alias });
        int calls = 0;
        const std::function<void()> observe = [&] {
            if (++calls != 1 || !replace) {
                return;
            }
            QVERIFY(QFile::rename(alias, alias + ".old"));
            if (symlink) {
                QVERIFY(QFile::link(path, alias));
            } else {
                QFile replacement(alias);
                QVERIFY(replacement.open(QIODevice::NewOnly | QIODevice::WriteOnly));
                QVERIFY(replacement.setPermissions(QFile::ReadOwner | QFile::WriteOwner));
            }
        };
        afterMode = &observe;
        const auto reset = qScopeGuard([] { afterMode = nullptr; });
        const auto result = properties.setAttributes(info.value("token").toInt(), 1, -1);
        QCOMPARE(result.value("success").toBool(), !replace);
        QCOMPARE(calls, 1);
        QVERIFY(!(QFile::permissions(path) & QFile::WriteOwner));
        QCOMPARE(bool(QFile::permissions(alias) & QFile::WriteOwner), replace && !symlink);
    }

    void propertiesRetryUnavailableAlias_data()
    {
        QTest::addColumn<bool>("symlink");
        QTest::addColumn<bool>("aliasFirst");
        QTest::addColumn<bool>("replace");
        QTest::newRow("hard-link-first") << false << true << false;
        QTest::newRow("hard-link-last") << false << false << false;
        QTest::newRow("symlink-first") << true << true << false;
        QTest::newRow("symlink-last") << true << false << false;
        QTest::newRow("replaced-symlink-same-target") << true << true << true;
    }

    void propertiesRetryUnavailableAlias()
    {
        QFETCH(bool, symlink);
        QFETCH(bool, aliasFirst);
        QFETCH(bool, replace);
        FileProperties properties;
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto path = root.filePath("file");
        const auto folder = root.filePath("other");
        const auto alias = root.filePath("other/alias");
        QVERIFY(QDir().mkdir(folder));
        QFile item(path);
        QVERIFY(item.open(QIODevice::NewOnly | QIODevice::WriteOnly));
        item.close();
        if (symlink) {
            QVERIFY(QFile::link(path, alias));
        } else {
            QCOMPARE(::link(QFile::encodeName(path).constData(), QFile::encodeName(alias).constData()), 0);
        }
        const auto paths = aliasFirst ? QStringList { alias, path } : QStringList { path, alias };
        const int token = properties.describe(paths).value("token").toInt();
        // Moving the parent hides the alias without changing its inode.
        QVERIFY(QDir().rename(folder, folder + ".away"));
        QTest::qWait(12);
        QVERIFY(!properties.setAttributes(token, 1, -1).value("success").toBool());
        QVERIFY(!(QFile::permissions(path) & QFile::WriteOwner));
        QVERIFY(QDir().rename(folder + ".away", folder));
        if (replace) {
            QVERIFY(QFile::rename(alias, alias + ".old"));
            QVERIFY(QFile::link(path, alias));
        }
        QCOMPARE(properties.setAttributes(token, 1, -1).value("success").toBool(), !replace);
        QVERIFY(!(QFile::permissions(alias) & QFile::WriteOwner));
    }

    void propertiesRejectEditDuringModeChange_data()
    {
        QTest::addColumn<bool>("late");
        QTest::newRow("after-chmod") << false;
        QTest::newRow("before-name-check") << true;
    }

    void propertiesRejectEditDuringModeChange()
    {
        QFETCH(bool, late);
        FileProperties properties;
        QTemporaryDir root;
        QVERIFY(root.isValid());
        QFile item(root.filePath("file"));
        QVERIFY(item.open(QIODevice::NewOnly | QIODevice::WriteOnly));
        const auto alias = root.filePath("alias");
        QVERIFY(QFile::link(item.fileName(), alias));
        QFile other(root.filePath("other"));
        QVERIFY(other.open(QIODevice::NewOnly | QIODevice::WriteOnly));
        other.close();
        const QStringList paths { other.fileName(), item.fileName(), alias };
        const int token = properties.describe(paths).value("token").toInt();
        // An existing writer can still edit the file after chmod.
        const std::function<void()> edit = [&] {
            QCOMPARE(item.write("edit"), 4);
            QVERIFY(item.flush());
        };
        int calls = 0;
        const std::function<void()> inject = [&] {
            if (++calls != 2) {
                return;
            }
            QTest::qWait(12);
            if (late) {
                beforeNameCheck = &edit;
            } else {
                edit();
            }
        };
        const auto reset = qScopeGuard([] {
            afterMode = nullptr;
            beforeNameCheck = nullptr;
        });
        afterMode = &inject;
        const auto result = properties.setAttributes(token, 1, -1);
        afterMode = nullptr;
        QCOMPARE(item.size(), 4);
        QVERIFY(!result.value("success").toBool());
        QVERIFY(result.value("reloadRequired").toBool());
        QVERIFY(!properties.setAttributes(token, 0, -1).value("success").toBool());
        QVERIFY(!(QFile::permissions(other.fileName()) & QFile::WriteOwner));
        QVERIFY(!(QFile::permissions(alias) & QFile::WriteOwner));
        const auto fresh = properties.describe(paths);
        QVERIFY(fresh.value("readOnly").toBool());
        QVERIFY(properties.setAttributes(fresh.value("token").toInt(), 0, -1).value("success").toBool());
        QVERIFY(QFile::permissions(other.fileName()) & QFile::WriteOwner);
        QVERIFY(QFile::permissions(alias) & QFile::WriteOwner);
    }

    void propertiesRecheckBeforeRename_data()
    {
        QTest::addColumn<bool>("symlink");
        QTest::addColumn<bool>("afterName");
        QTest::addColumn<bool>("replaceLink");
        QTest::newRow("before-link-check") << true << false << false;
        QTest::newRow("after-link-check") << true << true << false;
        QTest::newRow("after-file-check") << false << true << false;
        QTest::newRow("new-link-same-target") << true << false << true;
    }

    void propertiesRecheckBeforeRename()
    {
        QFETCH(bool, symlink);
        QFETCH(bool, afterName);
        QFETCH(bool, replaceLink);
        FileProperties properties;
        QTemporaryDir root;
        QVERIFY(root.isValid());
        QFile item(root.filePath("file"));
        QVERIFY(item.open(QIODevice::NewOnly | QIODevice::WriteOnly));
        const auto path = symlink ? root.filePath("link") : item.fileName();
        if (symlink) {
            QVERIFY(QFile::link(item.fileName(), path));
        }
        const auto info = properties.describe({ path });
        QVERIFY(!info.value("entryKey").toString().isEmpty());
        const std::function<void()> edit = [&] {
            if (replaceLink) {
                QVERIFY(QFile::rename(path, path + ".old"));
                QVERIFY(QFile::link(item.fileName(), path));
                return;
            }
            QCOMPARE(item.write("late"), 4);
            QVERIFY(item.flush());
        };
        const std::function<void()> inject = [&] { (afterName ? afterNameCheck : beforeNameCheck) = &edit; };
        const auto reset = qScopeGuard([] {
            afterMode = nullptr;
            beforeNameCheck = nullptr;
            afterNameCheck = nullptr;
        });
        afterMode = &inject;
        const auto result = properties.setAttributes(info.value("token").toInt(), 1, -1);
        afterMode = nullptr;
        if (replaceLink) {
            QVERIFY(QFile::exists(path + ".old"));
        } else {
            QCOMPARE(item.size(), 4);
        }
        QVERIFY(!result.value("success").toBool());
        QVERIFY(result.value("reloadRequired").toBool());
        QVERIFY(!result.contains("entryKey"));
        QVERIFY(!result.contains("linkTargetKey"));
        QVERIFY(properties.describe({ path }).value("readOnly").toBool());
    }

    void propertiesRejectReplacements()
    {
        FileProperties properties;
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto path = root.filePath("chosen");
        const auto link = root.filePath("link");
        QFile item(path);
        QVERIFY(item.open(QIODevice::NewOnly | QIODevice::WriteOnly));
        item.close();
        QVERIFY(QFile::link(path, link));
        const auto info = properties.describe({ path, link });
        QVERIFY(QFile::rename(path, path + ".old"));
        QVERIFY(item.open(QIODevice::NewOnly | QIODevice::WriteOnly));
        item.close();
        QVERIFY(item.setPermissions(QFile::ReadOwner | QFile::WriteOwner));
        QVERIFY(!properties.setAttributes(info.value("token").toInt(), 1, -1).value("success").toBool());
        // The QFile instance can cache the mode set before the external chmod.
        QVERIFY(QFile::permissions(path) & QFile::WriteOwner);
        const auto current = properties.describe({ link });
        QVERIFY(properties.setAttributes(current.value("token").toInt(), 1, -1).value("success").toBool());
        QVERIFY(!(QFile::permissions(path) & QFile::WriteOwner));
    }

    void shortcutKeepsDestination()
    {
        using namespace vela::files::removal;
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto folder = root.filePath("chosen");
        const auto old = root.filePath("old");
        QVERIFY(QDir().mkdir(folder));
        const auto original = directoryKey(directoryObject(folder));
        QVERIFY(!original.isEmpty());
        QVERIFY(QDir().rename(folder, old));
        QVERIFY(QDir().mkdir(folder));
        const auto page = QStringLiteral("https://example.org/a%20b");
        QString error;
        QVERIFY(createShortcut(folder, old, "local", &error, original).isEmpty());
        QVERIFY(createShortcut(folder, page, "page", &error, original).isEmpty());
        QVERIFY(QDir(folder).isEmpty());
        QVERIFY(QDir(old).isEmpty());
        const auto current = directoryKey(directoryObject(folder));
        QVERIFY(createShortcut(folder, old, "../elsewhere", &error, current).isEmpty());
        QVERIFY(createShortcut(folder, page, "../elsewhere", &error, current).isEmpty());
        QVERIFY(createShortcut(folder, page, "a\nb", &error, current).isEmpty());
        QCOMPARE(createShortcut(folder, old, "local", &error, current), folder + "/local");
        QCOMPARE(QFileInfo(folder + "/local").symLinkTarget(), old);
        QCOMPARE(createShortcut(folder, page, "λ", &error, current), folder + "/λ.desktop");
        QFile link(folder + "/λ.desktop");
        QVERIFY(link.open(QIODevice::ReadOnly));
        QVERIFY(link.readAll().contains("URL=https://example.org/a%20b\n"));
        QCOMPARE(createShortcut(folder, page, "λ", &error, current), folder + "/λ (2).desktop");
    }

    void literalShortcutTarget()
    {
        using namespace vela::files::removal;
        QTemporaryDir root;
        const auto id = directoryKey(directoryObject(root.path()));
        for (const auto& name : { "note", "note " }) {
            QFile file(root.filePath(name));
            QVERIFY(file.open(QIODevice::NewOnly | QIODevice::WriteOnly));
        }
        const auto dangling = root.filePath("dangling");
        QVERIFY(QFile::link(root.filePath("absent"), dangling));
        for (const auto& target : { root.filePath("note "), dangling }) {
            const auto shortcut = linkSelected(root.path(), target, "label", id);
            QCOMPARE(QFileInfo(shortcut).symLinkTarget(), target);
        }
    }

    void doNotEditAReplacement()
    {
        DesktopModel desktop(nullptr);
        QDir folder(QStandardPaths::writableLocation(QStandardPaths::DesktopLocation));
        QSignalSpy created(&desktop, &DesktopModel::created);
        connect(
            &desktop, &DesktopModel::undoChanged, this,
            [&] {
                const auto paths = folder.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
                QCOMPARE(paths.size(), 1);
                QVERIFY(folder.rename(paths.constFirst(), QStringLiteral("previous")));
                QVERIFY(folder.mkdir(paths.constFirst()));
            },
            Qt::SingleShotConnection);
        const auto path = desktop.createFolder();
        QVERIFY(!path.isEmpty());
        QCOMPARE(created.size(), 0);
        desktop.undo();
        QVERIFY(QFileInfo::exists(path));
        QVERIFY(folder.rmdir(QFileInfo(path).fileName()));
        QVERIFY(folder.rmdir(QStringLiteral("previous")));
    }

    void retireOnlyReplacedNames()
    {
        DesktopModel desktop(nullptr);
        const auto first = desktop.createFile({});
        QVERIFY(!first.isEmpty());
        QSignalSpy retired(&desktop, &DesktopModel::retired);
        desktop.refresh();
        QCOMPARE(retired.size(), 0);
        QVERIFY(QFile::rename(first, first + ".old"));
        QFile next(first);
        QVERIFY(next.open(QIODevice::NewOnly | QIODevice::WriteOnly));
        next.close();
        desktop.refresh();
        QCOMPARE(retired.size(), 1);
        QCOMPARE(retired.first().first().toStringList(), QStringList { first });
        QVERIFY(QFile::remove(first));
        QVERIFY(QFile::remove(first + ".old"));
    }

    void newKeepsDirectory()
    {
        using namespace vela::files::removal;
        DesktopModel desktop(nullptr);
        const auto folder = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
        const auto id = directoryKey(directoryObject(folder));
        QVERIFY(!id.isEmpty());
        const auto old = folder + ".old";
        QVERIFY(QDir().rename(folder, old));
        QVERIFY(QDir().mkdir(folder));
        QVERIFY(desktop.createFile({}, {}, id).isEmpty());
        QVERIFY(desktop.createFolder(id).isEmpty());
        QVERIFY(QDir(folder).isEmpty());
        QVERIFY(QDir().rmdir(folder));
        QVERIFY(QDir().rename(old, folder));
    }

    void deleteKeepsTheListedEntry()
    {
        DesktopModel desktop(nullptr);
        const auto first = desktop.createFile({});
        const auto selected = desktop.trashPlan({ first });
        QVERIFY(QFile::rename(first, first + ".old"));
        QFile next(first);
        QVERIFY(next.open(QIODevice::NewOnly | QIODevice::WriteOnly));
        next.close();
        desktop.trash({ first }, selected);
        QVERIFY(next.exists());
        QVERIFY(QFile::remove(first));
        QVERIFY(QFile::remove(first + ".old"));
    }

    void deleteAndRestore()
    {
        DesktopModel desktop(nullptr);
        const auto first = desktop.createFile({});
        desktop.trash({ first }, desktop.trashPlan({ first }));
        QVERIFY(!QFileInfo::exists(first));
        desktop.undo();
        QVERIFY(QFileInfo::exists(first));
        QVERIFY(QFile::remove(first));
    }

    void doNotRenameAReplacement()
    {
        DesktopModel desktop(nullptr);
        const auto first = desktop.createFile({});
        const auto key = desktop.listedKey(first);
        QVERIFY(!key.isEmpty());
        QVERIFY(QFile::rename(first, first + ".old"));
        QFile next(first);
        QVERIFY(next.open(QIODevice::NewOnly | QIODevice::WriteOnly));
        next.close();
        QVERIFY(!desktop.rename(first, QStringLiteral("renamed"), key));
        QVERIFY(next.exists());
        QVERIFY(QFile::remove(first));
        QVERIFY(QFile::remove(first + ".old"));
    }

    void undoRenameThenCreation()
    {
        DesktopModel desktop(nullptr);
        const auto first = desktop.createFile({});
        QVERIFY(QFileInfo::exists(first));
        QTest::qWait(12);
        QVERIFY(desktop.rename(first, QStringLiteral("renamed"), desktop.listedKey(first)));
        QTest::qWait(12);
        desktop.undo();
        QVERIFY(QFileInfo::exists(first));
        desktop.undo();
        QVERIFY(!QFileInfo::exists(first));
    }

    void fileUrls()
    {
        DesktopModel desktop(nullptr);
        const QString path = QStringLiteral("/a b/λ");
        const QString trash = QStringLiteral("trash:/");
        desktop.cut({ trash, path, trash });
        QVERIFY(desktop.canPaste());
        const auto* mime = QGuiApplication::clipboard()->mimeData();
        QCOMPARE(mime->urls(), QList<QUrl> { QUrl::fromLocalFile(path) });
        QCOMPARE(mime->data(QStringLiteral("application/x-kde-cutselection")), QByteArray("1"));
        QCOMPARE(mime->data(QStringLiteral("x-special/gnome-copied-files")), QByteArray("cut\nfile:///a%20b/%CE%BB"));
        desktop.copy({ trash });
        QCOMPARE(QGuiApplication::clipboard()->mimeData()->urls(), QList<QUrl> { QUrl::fromLocalFile(path) });
    }

    void copyAsPath()
    {
        DesktopModel desktop(nullptr);
        const QString trash = QStringLiteral("trash:/");
        const QString first = QStringLiteral("/a b/it's");
        desktop.copyAsPath({ first, trash, QStringLiteral("/$HOME/λ"), first, trash });
        QCOMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("'/a b/it'\\''s' '/$HOME/λ' '/a b/it'\\''s'"));
        desktop.copyAsPath({ trash });
        QVERIFY(QGuiApplication::clipboard()->text().isEmpty());
    }
};

int main(int argc, char** argv)
{
    // DesktopModel watches the desktop and trash directories on construction.
    QTemporaryDir home;
    if (!home.isValid()) {
        return 1;
    }
    qputenv("HOME", home.path().toUtf8());
    qputenv("XDG_CONFIG_HOME", home.filePath(QStringLiteral("config")).toUtf8());
    qputenv("XDG_DATA_HOME", home.filePath(QStringLiteral("data")).toUtf8());
    qputenv("XDG_CACHE_HOME", home.filePath(QStringLiteral("cache")).toUtf8());
    qputenv("XDG_STATE_HOME", home.filePath(QStringLiteral("state")).toUtf8());
    QGuiApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("Vela"));
    DesktopClipboardTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "desktopclipboard.moc"
