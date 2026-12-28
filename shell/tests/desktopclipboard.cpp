// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "desktopmodel.h"
#include "fileproperties.h"
#include "links.h"
#include "permanentremoval.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QThreadPool>
#include <QUrl>

class DesktopClipboardTest : public QObject {
    Q_OBJECT

private slots:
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
            const auto key =
                properties.setAttributes(info.value("token").toInt(), readOnly ? 1 : -1, readOnly ? -1 : 0600);
            QVERIFY(!key.isEmpty());
            QVERIFY(desktop.rename(path, "renamed", key));
            desktop.undo();
            QVERIFY(item.exists());
            QCOMPARE(bool(item.permissions() & QFile::WriteOwner), !readOnly);
        }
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
        properties.setAttributes(info.value("token").toInt(), 1, -1);
        // The QFile instance can cache the mode set before the external chmod.
        QVERIFY(QFile::permissions(path) & QFile::WriteOwner);
        const auto current = properties.describe({ link });
        QVERIFY(!properties.setAttributes(current.value("token").toInt(), 1, -1).isEmpty());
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
    DesktopClipboardTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "desktopclipboard.moc"
