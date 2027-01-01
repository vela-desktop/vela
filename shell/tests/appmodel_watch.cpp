// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Real filesystem notifications, no compositor or Wayland session required.
// New, changed and removed .desktop files must appear in AppModel without
// manually calling reload() after its initial scan.

#include "appmodel.h"
#include "applicationpaths.h"
#include "appusage.h"

#include <QAbstractItemModelTester>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <cstdio>
#include <sys/stat.h>
#include <unistd.h>

namespace {

QString userApplications()
{
    return qEnvironmentVariable("XDG_DATA_HOME") + QStringLiteral("/applications");
}

QString systemApplications()
{
    return qEnvironmentVariable("VELA_TEST_SYSTEM_DATA") + QStringLiteral("/applications");
}

QString flatpakApplications()
{
    return qEnvironmentVariable("VELA_TEST_FLATPAK_DATA") + QStringLiteral("/applications");
}

// Replace the directory after the early watch is attached but before
// AppModel reconciles its watches. Keep both inodes alive.
bool replaceOnOpen = false;

void replaceExports()
{
    if (!replaceOnOpen) {
        return;
    }
    replaceOnOpen = false;
    const QString root = qEnvironmentVariable("VELA_TEST_FLATPAK_DATA");
    QVERIFY(QDir().rename(root, root + QStringLiteral(".old")));
    QVERIFY(QDir().rename(root + QStringLiteral(".next"), root));
}

bool writeDesktop(const QString& path, const QByteArray& text)
{
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        return false;
    }
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate)
        && file.write(text) == text.size();
}

QByteArray entry(const QByteArray& name, const QByteArray& extra = {})
{
    return "[Desktop Entry]\nType=Application\nName=" + name + "\nExec=true\n" + extra;
}

QStringList visibleIds(const AppModel& apps)
{
    QStringList ids;
    for (int row = 0; row < apps.rowCount(); ++row) {
        ids.append(apps.data(apps.index(row), AppModel::IdRole).toString());
    }
    return ids;
}

} // namespace

extern "C" int __real_fstat(int fd, struct stat* st);
extern "C" int __wrap_fstat(int fd, struct stat* st)
{
    replaceExports();
    return __real_fstat(fd, st);
}

#ifdef __GLIBC__
// With _FILE_OFFSET_BITS=64 glibc redirects fstat to the large-file symbol.
extern "C" int __real_fstat64(int fd, struct stat64* st);
extern "C" int __wrap_fstat64(int fd, struct stat64* st)
{
    replaceExports();
    return __real_fstat64(fd, st);
}
#endif

class AppModelWatchTest : public QObject {
    Q_OBJECT

private slots:
    void init()
    {
        // Each model from the previous test has already been destroyed.
        QDir(userApplications()).removeRecursively();
        QDir(systemApplications()).removeRecursively();
        QDir(qEnvironmentVariable("FLATPAK_SYSTEM_DIR")).removeRecursively();
    }

    void installsAndUninstallsWithoutRestart()
    {
        // The per-user applications directory doesn't exist at startup.
        AppModel apps;
        apps.reload();
        apps.setQuery(QStringLiteral("Example Player"));
        QSignalSpy countSignals(&apps, &AppModel::countChanged);

        const QString path = userApplications() + QStringLiteral("/example-player.desktop");
        QVERIFY(writeDesktop(path, entry("Example Player")));

        QTRY_COMPARE_WITH_TIMEOUT(apps.name(QStringLiteral("example-player.desktop")),
            QStringLiteral("Example Player"), 5000);
        QTRY_COMPARE_WITH_TIMEOUT(apps.count(), 1, 5000);

        const qsizetype signalsBeforeRemove = countSignals.size();
        QVERIFY(QFile::remove(path));
        QTRY_VERIFY_WITH_TIMEOUT(apps.name(QStringLiteral("example-player.desktop")).isEmpty(), 5000);
        QTRY_COMPARE_WITH_TIMEOUT(apps.count(), 0, 5000);
        QVERIFY(countSignals.size() > signalsBeforeRemove);
    }

    void editsInPlaceUpdateNamesAndVisibility()
    {
        const QString path = userApplications() + QStringLiteral("/edited.desktop");
        QVERIFY(writeDesktop(path, entry("Original Name")));

        AppModel apps;
        apps.reload();
        QCOMPARE(apps.name(QStringLiteral("edited.desktop")), QStringLiteral("Original Name"));
        QSignalSpy revisions(&apps, &AppModel::catalogRevisionChanged);
        const int revisionBeforeEdit = apps.catalogRevision();

        // Truncating/re-writing the same inode need not change the directory.
        QVERIFY(writeDesktop(path, entry("Updated Name")));
        QTRY_COMPARE_WITH_TIMEOUT(apps.name(QStringLiteral("edited.desktop")),
            QStringLiteral("Updated Name"), 5000);
        QVERIFY(apps.catalogRevision() > revisionBeforeEdit);
        QVERIFY(!revisions.isEmpty());

        QVERIFY(writeDesktop(path, entry("Hidden Name", "NoDisplay=true\n")));
        QTRY_VERIFY_WITH_TIMEOUT(apps.name(QStringLiteral("edited.desktop")).isEmpty(), 5000);

        QVERIFY(writeDesktop(path, entry("Visible Again")));
        QTRY_COMPARE_WITH_TIMEOUT(apps.name(QStringLiteral("edited.desktop")),
            QStringLiteral("Visible Again"), 5000);
    }

    void reloadResetsOnceAndReportsLastAppRemoval()
    {
        const QString path = userApplications() + QStringLiteral("/reset.desktop");
        QVERIFY(writeDesktop(path, entry("Reset Example")));
        AppModel apps;
        apps.reload();
        apps.setQuery(QStringLiteral("Reset"));
        QCOMPARE(apps.count(), 1);

        QSignalSpy resets(&apps, &QAbstractItemModel::modelReset);
        QSignalSpy countSignals(&apps, &AppModel::countChanged);
        QSignalSpy revisions(&apps, &AppModel::catalogRevisionChanged);

        QVERIFY(QFile::remove(path));
        apps.reload();
        QCOMPARE(apps.count(), 0);
        QCOMPARE(resets.size(), 1);
        QCOMPARE(countSignals.size(), 1);
        QCOMPARE(revisions.size(), 1);
    }

    void nestedDirectoriesAreDiscovered()
    {
        QVERIFY(QDir().mkpath(userApplications()));
        AppModel apps;
        apps.reload();

        const QString path = userApplications() + QStringLiteral("/vendor/tools/nested.desktop");
        QVERIFY(writeDesktop(path, entry("Nested Tool")));

        QTRY_COMPARE_WITH_TIMEOUT(apps.name(QStringLiteral("vendor-tools-nested.desktop")),
            QStringLiteral("Nested Tool"), 5000);

        const QString another = userApplications() + QStringLiteral("/vendor/tools/another.desktop");
        QVERIFY(writeDesktop(another, entry("Another Tool")));
        QTRY_COMPARE_WITH_TIMEOUT(apps.name(QStringLiteral("vendor-tools-another.desktop")),
            QStringLiteral("Another Tool"), 5000);
    }

    void tryExecResolvesBuildTree()
    {
        // AppModel uses the process executable directory to find sibling tools.
        // Run this test from a synthetic build/shell instead of relying on
        // whatever was built or installed beside the real test executable.
        if (qEnvironmentVariableIsSet("VELA_TEST_TRYEXEC_CHILD")) {
            QVERIFY(writeDesktop(userApplications() + QStringLiteral("/local-files.desktop"),
                "[Desktop Entry]\nType=Application\nName=Local Files\n"
                "Exec=vela-files\nTryExec=vela-files\n"));
            QVERIFY(writeDesktop(userApplications() + QStringLiteral("/local-settings.desktop"),
                "[Desktop Entry]\nType=Application\nName=Local Settings\n"
                "Exec=vela-settings\nTryExec=vela-settings\n"));
            QVERIFY(writeDesktop(userApplications() + QStringLiteral("/missing.desktop"),
                "[Desktop Entry]\nType=Application\nName=Missing Tool\n"
                "Exec=vela-files\nTryExec=not-installed-test-tool\n"));

            AppModel apps;
            apps.reload();
            QCOMPARE(apps.name(QStringLiteral("local-files.desktop")), QStringLiteral("Local Files"));
            QCOMPARE(apps.name(QStringLiteral("local-settings.desktop")), QStringLiteral("Local Settings"));
            QVERIFY(apps.name(QStringLiteral("missing.desktop")).isEmpty());
            return;
        }

        QTemporaryDir sandbox;
        QVERIFY(sandbox.isValid());
        const QString shellDir = sandbox.filePath(QStringLiteral("build/shell"));
        const QString files = sandbox.filePath(QStringLiteral("build/explorer/vela-files"));
        const QString settings = sandbox.filePath(QStringLiteral("build/settings/vela-settings"));
        const QString runner = shellDir + u'/' + QFileInfo(QCoreApplication::applicationFilePath()).fileName();
        QVERIFY(QDir().mkpath(shellDir));
        QVERIFY(writeDesktop(files, "#!/bin/sh\n"));
        QVERIFY(writeDesktop(settings, "#!/bin/sh\n"));
        const auto permissions = QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner;
        QVERIFY(QFile::setPermissions(files, permissions));
        QVERIFY(QFile::setPermissions(settings, permissions));
        QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), runner));
        QVERIFY(QFile::setPermissions(runner, permissions));
        const QString emptyPath = sandbox.filePath(QStringLiteral("empty-bin"));
        QVERIFY(QDir().mkpath(emptyPath));

        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("PATH"), emptyPath);
        env.insert(QStringLiteral("VELA_TEST_TRYEXEC_CHILD"), QStringLiteral("1"));
        QProcess child;
        child.setProgram(runner);
        child.setArguments({ QStringLiteral("tryExecResolvesBuildTree") });
        child.setProcessEnvironment(env);
        child.setProcessChannelMode(QProcess::MergedChannels);
        child.start();
        QVERIFY2(child.waitForStarted(10000), qPrintable(child.errorString()));
        QVERIFY2(child.waitForFinished(20000), qPrintable(child.errorString()));
        const QByteArray output = child.readAll();
        QVERIFY2(child.exitStatus() == QProcess::NormalExit && child.exitCode() == 0, output.constData());
    }

    void defaultAndIsolatedExportPaths()
    {
        const QByteArray system = qgetenv("FLATPAK_SYSTEM_DIR");
        const QByteArray original = qgetenv("XDG_DATA_DIRS");
        const auto restore = qScopeGuard([&] {
            qputenv("FLATPAK_SYSTEM_DIR", system);
            qputenv("XDG_DATA_DIRS", original);
        });
        // Check the production defaults without scanning the real catalogue.
        const QString root = QStringLiteral("/var/lib/flatpak/exports/share");
        QVERIFY(!vela::applicationDataLocations().contains(root));
        qunsetenv("FLATPAK_SYSTEM_DIR");
        // A custom XDG profile can omit /usr/share in an ordinary session.
        QCOMPARE(vela::applicationDataLocations().count(root), 1);
        qunsetenv("XDG_DATA_DIRS");
        QCOMPARE(vela::applicationDataLocations().count(root), 1);
        qputenv("XDG_DATA_DIRS", "/var/lib/flatpak/exports/share/:/usr/share:/var/lib/flatpak/exports/share");
        const QStringList data = vela::applicationDataLocations();
        QCOMPARE(data.count(root), 1);
        QVERIFY(data.indexOf(root) < data.indexOf(QStringLiteral("/usr/share")));
    }

    void systemAndFlatpakExportsUpdate()
    {
        const QByteArray original = qgetenv("XDG_DATA_DIRS");
        const auto restore = qScopeGuard([&] { qputenv("XDG_DATA_DIRS", original); });
        const QByteArray exports = qgetenv("VELA_TEST_FLATPAK_DATA");
        qputenv("XDG_DATA_DIRS", original + ':' + exports + "/:" + exports);
        const QString systemPath = systemApplications() + QStringLiteral("/override.desktop");
        QVERIFY(writeDesktop(systemPath, entry("System Version")));

        AppModel apps;
        apps.reload();
        QCOMPARE(apps.name(QStringLiteral("override.desktop")), QStringLiteral("System Version"));

        // Local .desktop files override system entries with the same ID.
        const QString localPath = userApplications() + QStringLiteral("/override.desktop");
        QVERIFY(writeDesktop(localPath, entry("User Version")));
        QTRY_COMPARE_WITH_TIMEOUT(apps.name(QStringLiteral("override.desktop")),
            QStringLiteral("User Version"), 5000);

        QVERIFY(QFile::remove(localPath));
        QTRY_COMPARE_WITH_TIMEOUT(apps.name(QStringLiteral("override.desktop")),
            QStringLiteral("System Version"), 5000);

        // A Flatpak export root can be created after the first scan.
        const QString flatpakPath = flatpakApplications() + QStringLiteral("/org.example.Flatpak.desktop");
        QVERIFY(writeDesktop(flatpakPath, entry("Flatpak Example")));
        QTRY_COMPARE_WITH_TIMEOUT(apps.name(QStringLiteral("org.example.Flatpak.desktop")),
            QStringLiteral("Flatpak Example"), 5000);
        QCOMPARE(apps.count(), 2);
    }

    void firstFlatpakInstall_data()
    {
        QTest::addColumn<QString>("installation");
        QTest::newRow("system") << qEnvironmentVariable("FLATPAK_SYSTEM_DIR");
        QTest::newRow("user") << qEnvironmentVariable("XDG_DATA_HOME") + QStringLiteral("/flatpak");
    }

    void firstFlatpakInstall()
    {
        QFETCH(QString, installation);
        const QByteArray inherited = qgetenv("XDG_DATA_DIRS");
        QCOMPARE(inherited, qgetenv("VELA_TEST_SYSTEM_DATA"));
        QVERIFY(!QFileInfo::exists(installation));
        QVERIFY(QDir().mkpath(QFileInfo(installation).absolutePath()));
        QVERIFY(QDir().mkpath(userApplications()));
        QVERIFY(QDir().mkpath(systemApplications()));
        AppModel apps;
        apps.reload();
        apps.setQuery(QStringLiteral("Tidal"));
        QCOMPARE(apps.count(), 0);

        const QString id = QStringLiteral("org.example.Player.desktop");
        const QString link = installation + QStringLiteral("/exports/share/applications/") + id;
        const QString target = installation + QStringLiteral("/app/deployment/") + id;
        const QString marker = installation + QStringLiteral("/started");
        QVERIFY(writeDesktop(target,
            "[Desktop Entry]\nType=Application\nName=Tidal Player\n"
            "X-Flatpak=org.example.Player\nExec=/usr/bin/touch \""
                + QFile::encodeName(marker) + "\"\n"));
        QVERIFY(QDir().mkpath(QFileInfo(link).absolutePath()));
        QVERIFY(QFile::link(target, link));
        QTRY_COMPARE_WITH_TIMEOUT(visibleIds(apps), QStringList { id }, 5000);
        QCOMPARE(apps.desktopFile(id), link);
        QVERIFY(apps.launch(0));
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(marker), 5000);

        // Flatpak switches deployments while the old target can still exist.
        const QString next = installation + QStringLiteral("/app/update/") + id;
        QVERIFY(writeDesktop(next, entry("Updated Player")));
        QVERIFY(QFile::link(next, link + QStringLiteral(".next")));
        QCOMPARE(std::rename(QFile::encodeName(link + QStringLiteral(".next")), QFile::encodeName(link)), 0);
        QTRY_COMPARE_WITH_TIMEOUT(apps.name(id), QStringLiteral("Updated Player"), 5000);
        QCOMPARE(apps.count(), 0);
        QVERIFY(writeDesktop(next, entry("Tidal Again")));
        QTRY_COMPARE_WITH_TIMEOUT(apps.count(), 1, 5000);
        QVERIFY(QFile::remove(link));
        QTRY_VERIFY_WITH_TIMEOUT(!apps.find(id), 5000);
        QCOMPARE(qgetenv("XDG_DATA_DIRS"), inherited);
        QVERIFY(QDir(installation).removeRecursively());
    }

    void missingExportTracksAncestorReplacement()
    {
        const QString root = qEnvironmentVariable("FLATPAK_SYSTEM_DIR");
        QVERIFY(QDir().mkpath(root));
        AppModel apps;
        apps.reload();
        const int initial = apps.catalogRevision();
        QVERIFY(writeDesktop(root + QStringLiteral("/unrelated"), "data"));
        QTest::qWait(500);
        QCOMPARE(apps.catalogRevision(), initial);

        // Qt drops the old watch even if the same path exists again by
        // the time directoryChanged is delivered.
        QVERIFY(QDir(root).removeRecursively());
        QVERIFY(QDir().mkpath(root));
        QTRY_VERIFY(apps.catalogRevision() > initial);
        QVERIFY(writeDesktop(flatpakApplications() + QStringLiteral("/example.desktop"), entry("Example")));
        QTRY_COMPARE(apps.count(), 1);
    }

    void inaccessibleIconSizeDoesNotCauseReloadLoop()
    {
        const QString root = qEnvironmentVariable("VELA_TEST_FLATPAK_DATA");
        const QString theme = root + QStringLiteral("/icons/hicolor");
        const QString size = theme + QStringLiteral("/16x16");
        QVERIFY(QDir().mkpath(size + QStringLiteral("/apps")));
        const auto permissions = QFileInfo(theme).permissions();
        const auto restore = qScopeGuard([&] { QFile::setPermissions(theme, permissions); });
        QVERIFY(QFile::setPermissions(theme, QFileDevice::ReadOwner | QFileDevice::WriteOwner));
        if (QFileInfo(size).isDir()) {
            QSKIP("The current user can still traverse the directory");
        }

        AppModel apps;
        apps.reload();
        const int initial = apps.catalogRevision();
        QTest::qWait(750);
        QCOMPARE(apps.catalogRevision(), initial);
        QVERIFY(QFile::setPermissions(theme, permissions));
        QTRY_VERIFY(apps.catalogRevision() > initial);
        const int recovered = apps.catalogRevision();
        QVERIFY(writeDesktop(size + QStringLiteral("/apps/new.png"), "data"));
        QTRY_VERIFY(apps.catalogRevision() > recovered);
    }

    void recoveredIconWatchInvalidatesMisses()
    {
        const QString root = qEnvironmentVariable("VELA_TEST_SYSTEM_DATA") + QStringLiteral("/icons/hicolor");
        const QString folder = root + QStringLiteral("/16x16/apps");
        QVERIFY(QDir().mkpath(folder));
        const auto permissions = QFileInfo(folder).permissions();
        const auto restore = qScopeGuard([&] {
            QFile::setPermissions(folder, permissions);
            QDir(root).removeRecursively();
        });
        QVERIFY(QFile::setPermissions(folder, QFileDevice::WriteOwner | QFileDevice::ExeOwner));
        if (QFileInfo(folder).isReadable()) {
            QSKIP("The current user can still watch the directory");
        }

        AppModel apps;
        apps.reload();
        QSignalSpy changes(&apps, &AppModel::applicationIconPathsChanged);
        QVERIFY(writeDesktop(folder + QStringLiteral("/new.png"), "data"));
        QVERIFY(QFile::setPermissions(folder, permissions));
        // Run the retry before Qt can deliver any parent directory events.
        apps.reload();
        QCOMPARE(changes.size(), 1);
        apps.reload();
        QCOMPARE(changes.size(), 1);
    }

    void replacementDuringFirstScan()
    {
        const QString root = qEnvironmentVariable("VELA_TEST_FLATPAK_DATA");
        const QString id = QStringLiteral("org.example.Player.desktop");
        QVERIFY(writeDesktop(flatpakApplications() + u'/' + id, entry("Original")));
        QVERIFY(writeDesktop(root + QStringLiteral(".next/applications/") + id, entry("Replacement")));
        AppModel apps;
        const auto reset = qScopeGuard([] { replaceOnOpen = false; });
        replaceOnOpen = true;
        apps.reload();
        QVERIFY(!replaceOnOpen);
        QCOMPARE(apps.name(id), QStringLiteral("Original"));
        QTRY_COMPARE_WITH_TIMEOUT(apps.name(id), QStringLiteral("Replacement"), 3000);
        // Let the retry for the replaced launcher finish so it cannot
        // discover the next file in place of the directory watch.
        QTest::qWait(500);
        QVERIFY(writeDesktop(flatpakApplications() + QStringLiteral("/later.desktop"), entry("Later")));
        QTRY_COMPARE(apps.count(), 2);
    }

    void replacedNativeIconTreeKeepsWatches_data()
    {
        QTest::addColumn<bool>("linked");
        QTest::newRow("directory") << false;
        QTest::newRow("symlink") << true;
    }

    void replacedNativeIconTreeKeepsWatches()
    {
        QFETCH(bool, linked);
        QTemporaryDir data;
        QVERIFY(data.isValid());
        const QByteArray original = qgetenv("XDG_DATA_DIRS");
        const auto restore = qScopeGuard([&] { qputenv("XDG_DATA_DIRS", original); });
        qputenv("XDG_DATA_DIRS", QFile::encodeName(data.path()));
        const QString icons = data.filePath(QStringLiteral("icons"));
        const QString old = data.filePath(QStringLiteral("icons.old"));
        const QString folder = QStringLiteral("/hicolor/16x16/apps");
        if (linked) {
            // The data directory is also watching for a missing applications/.
            QVERIFY(QDir().mkpath(old + folder));
            QVERIFY(QFile::link(old, icons));
        } else {
            QVERIFY(QDir().mkpath(data.filePath(QStringLiteral("applications"))));
            QVERIFY(QDir().mkpath(icons + folder));
        }
        AppModel apps;
        apps.reload();
        const int initial = apps.catalogRevision();
        QSignalSpy changes(&apps, &AppModel::applicationIconPathsChanged);

        // Keep all the old inodes alive. Replacing a symlink sends no
        // notifications to its target, only to the data directory.
        if (linked) {
            QVERIFY(QFile::remove(icons));
        } else {
            QVERIFY(QDir().rename(icons, old));
        }
        QVERIFY(QDir().mkpath(icons + folder));
        // Unrelated writes must not keep postponing the pending reload.
        const QString unrelated = data.filePath(QStringLiteral("unrelated"));
        QTimer traffic;
        connect(&traffic, &QTimer::timeout, &apps, [&] {
            QVERIFY(writeDesktop(unrelated, "data"));
            QVERIFY(QFile::remove(unrelated));
        });
        traffic.start(75);
        QTRY_VERIFY(!changes.isEmpty());
        QTRY_VERIFY(apps.catalogRevision() >= initial + 2);
        traffic.stop();

        const int recovered = apps.catalogRevision();
        QVERIFY(writeDesktop(old + folder + QStringLiteral("/ignored.png"), "data"));
        QVERIFY(writeDesktop(unrelated, "data"));
        QTest::qWait(500);
        QCOMPARE(apps.catalogRevision(), recovered);
        changes.clear();
        QVERIFY(writeDesktop(icons + folder + QStringLiteral("/new.png"), "data"));
        QTRY_VERIFY(!changes.isEmpty());
    }

    void replacedExportTreeKeepsWatches()
    {
        const QString root = qEnvironmentVariable("VELA_TEST_FLATPAK_DATA");
        const QString id = QStringLiteral("org.example.Player.desktop");
        const QString path = flatpakApplications() + u'/' + id;
        QVERIFY(writeDesktop(path, entry("Original")));
        QVERIFY(QDir().mkpath(root + QStringLiteral("/icons/hicolor/16x16/apps")));
        AppModel apps;
        apps.reload();
        QCOMPARE(apps.name(id), QStringLiteral("Original"));
        const int initial = apps.catalogRevision();

        // Keep the old inodes alive. None of the watched children is deleted.
        QVERIFY(QDir().rename(root, root + QStringLiteral(".old")));
        QVERIFY(writeDesktop(path, entry("New tree")));
        QVERIFY(QDir().mkpath(root + QStringLiteral("/icons/hicolor/16x16/apps")));
        QTRY_COMPARE(apps.name(id), QStringLiteral("New tree"));
        // Confirm the scan with watches on the new tree before making
        // further edits. Otherwise a pending retry could mask a stale watch.
        QTRY_VERIFY(apps.catalogRevision() >= initial + 2);
        QVERIFY(writeDesktop(path, entry("Edited in place")));
        QTRY_COMPARE(apps.name(id), QStringLiteral("Edited in place"));
        QVERIFY(writeDesktop(flatpakApplications() + QStringLiteral("/other.desktop"), entry("Another")));
        QTRY_COMPARE(apps.count(), 2);
        const int before = apps.catalogRevision();
        QVERIFY(writeDesktop(root + QStringLiteral(".old/applications/old.desktop"), entry("Unrelated")));
        QTest::qWait(500);
        QCOMPARE(apps.catalogRevision(), before);
    }

    void flatpakRespectsDesktopOverrides()
    {
        const QString id = QStringLiteral("org.example.Player.desktop");
        const QString local = userApplications() + u'/' + id;
        const QString system = systemApplications() + u'/' + id;
        const QString exported = flatpakApplications() + u'/' + id;
        QVERIFY(writeDesktop(local, entry("Hidden", "Hidden=true\n")));
        QVERIFY(writeDesktop(system, entry("Package")));
        QVERIFY(writeDesktop(exported, entry("Export")));
        AppModel apps;
        apps.reload();
        QVERIFY(!apps.find(id));
        QVERIFY(QFile::remove(local));
        QTRY_COMPARE_WITH_TIMEOUT(apps.name(id), QStringLiteral("Package"), 5000);
        QVERIFY(QFile::remove(system));
        QTRY_COMPARE_WITH_TIMEOUT(apps.name(id), QStringLiteral("Export"), 5000);
        QCOMPARE(visibleIds(apps), QStringList { id });
    }

    void droppedLaunchersKeepTheirIdentity()
    {
        QVERIFY(writeDesktop(
            userApplications() + QStringLiteral("/org.other.CustomEditor.desktop"), entry("Other Editor")));
        QVERIFY(writeDesktop(userApplications() + QStringLiteral("/copyable.desktop"), entry("Copyable")));
        AppModel apps;
        apps.reload();
        QCOMPARE(apps.name(QStringLiteral("copyable.desktop")), QStringLiteral("Copyable"));

        QTemporaryDir drops;
        QVERIFY(drops.isValid());
        const auto drop = [&](const QString& file, const QByteArray& text) {
            const QString path = drops.filePath(file);
            return writeDesktop(path, text) ? apps.importTaskbarLauncher(QUrl::fromLocalFile(path)) : QString();
        };

        // An unchanged copy moves the installed app's pin; one with actions
        // of its own is a launcher of its own.
        QCOMPARE(drop(QStringLiteral("copyable.desktop"), entry("Copyable")), QStringLiteral("copyable.desktop"));
        const QString withAction = drop(QStringLiteral("copyable.desktop"),
            entry("Copyable", "Actions=private;\n\n[Desktop Action private]\nName=Private\nExec=true --private\n"));
        QVERIFY(AppModel::isImportedLauncher(withAction));

        QCOMPARE(apps.findDesktopId(QStringLiteral("customEDITOR")), QStringLiteral("org.other.CustomEditor.desktop"));
        // An imported launcher's StartupWMClass beats an installed app whose
        // id only ends the same way.
        const QString custom =
            drop(QStringLiteral("custom.desktop"), entry("Custom Editor", "StartupWMClass=CustomEditor\n"));
        QVERIFY(AppModel::isImportedLauncher(custom));
        QCOMPARE(apps.findDesktopId(QStringLiteral("CustomEditor")), custom);
        const auto* app = apps.resolveApplication(QStringLiteral("customeditor"));
        QVERIFY(app);
        QCOMPARE(app->name, QStringLiteral("Custom Editor"));
        const QString path = userApplications() + QStringLiteral("/CustomEditor.desktop");
        QVERIFY(writeDesktop(path, entry("Exact")));
        apps.reload();
        QCOMPARE(apps.findDesktopId(QStringLiteral("customeditor")), QStringLiteral("CustomEditor.desktop"));
        QVERIFY(QFile::remove(path));
        apps.reload();
        QCOMPARE(apps.findDesktopId(QStringLiteral("customeditor")), custom);
    }

    // A Steam game's window has the app_id "steam_app_<id>", which only its
    // shortcut's Exec= tells (common/steamgame.h, issue #446).
    void steamGamesFindTheirShortcut()
    {
        const auto game = [](const QByteArray& name, const QByteArray& id, const QByteArray& extra = {}) {
            return "[Desktop Entry]\nType=Application\nName=" + name + "\nExec=steam steam://rungameid/" + id
                + "\nIcon=steam_icon_" + id + "\n" + extra;
        };
        const QString apps = userApplications();
        // Steam itself, whose program is the shortcuts' too.
        QVERIFY(writeDesktop(apps + QStringLiteral("/steam.desktop"),
            "[Desktop Entry]\nType=Application\nName=Steam\nExec=/usr/bin/steam %U\nIcon=steam\n"));
        QVERIFY(writeDesktop(apps + QStringLiteral("/A Game.desktop"), game("A Game", "250900")));
        QVERIFY(writeDesktop(apps + QStringLiteral("/By Hand.desktop"), game("By Hand", "10132519641679921152")));
        QVERIFY(writeDesktop(apps + QStringLiteral("/Implicit.desktop"), game("Implicit", "77")));
        QVERIFY(writeDesktop(apps + QStringLiteral("/Zed.desktop"), entry("Zed", "StartupWMClass=steam_app_77\n")));
        AppModel model;
        model.reload();

        QCOMPARE(model.findDesktopId(QStringLiteral("steam_app_250900")), QStringLiteral("A Game.desktop"));
        QCOMPARE(model.iconForAppId(QStringLiteral("steam_app_250900")), QStringLiteral("steam_icon_250900"));
        // Added to Steam by hand: the window has the upper half of the id.
        QCOMPARE(model.findDesktopId(QStringLiteral("steam_app_2359161070")), QStringLiteral("By Hand.desktop"));
        // An explicit StartupWMClass comes first.
        QCOMPARE(model.findDesktopId(QStringLiteral("steam_app_77")), QStringLiteral("Zed.desktop"));
        // Steam's own windows stay Steam's.
        QCOMPARE(model.findDesktopId(QStringLiteral("steam")), QStringLiteral("steam.desktop"));
        // No shortcut, or part of another game's id: no app.
        for (const char* other : { "steam_app_2509", "steam_app_2509001", "steam_app_", "steam_app_0" }) {
            QCOMPARE(model.findDesktopId(QString::fromLatin1(other)), QString());
        }

        // A game's shortcut dropped on the taskbar is found the same way.
        QTemporaryDir drops;
        QVERIFY(drops.isValid());
        const QString path = drops.filePath(QStringLiteral("dropped.desktop"));
        QVERIFY(writeDesktop(path, game("Dropped", "620")));
        const QString dropped = model.importTaskbarLauncher(QUrl::fromLocalFile(path));
        QVERIFY(AppModel::isImportedLauncher(dropped));
        QCOMPARE(model.findDesktopId(QStringLiteral("steam_app_620")), dropped);
    }

    // What a drop on the taskbar refuses, reuses or fails to keep
    // (docs/taskbar.md §9.2).
    void droppedLaunchersRefusedOrReused()
    {
        const QByteArray withAction =
            entry("Actioned", "Actions=private;\n\n[Desktop Action private]\nName=Private\nExec=true --private\n");
        const QString installed = userApplications() + QStringLiteral("/installed.desktop");
        QVERIFY(writeDesktop(installed, entry("Installed")));
        QVERIFY(writeDesktop(userApplications() + QStringLiteral("/actioned.desktop"), withAction));
        AppModel apps;
        apps.reload();
        QCOMPARE(apps.entry(QStringLiteral("installed.desktop")).value(QStringLiteral("name")).toString(),
            QStringLiteral("Installed"));
        QCOMPARE(apps.entry(QStringLiteral("missing.desktop")), QVariantMap());
        QCOMPARE(apps.desktopUrl(QStringLiteral("installed.desktop")), QUrl::fromLocalFile(installed));
        QCOMPARE(apps.desktopUrl(QStringLiteral("missing.desktop")), QUrl());
        QVERIFY(!apps.launchId(QStringLiteral("missing.desktop")));

        QTemporaryDir drops;
        QVERIFY(drops.isValid());
        const auto url = [&](const QString& file) { return QUrl::fromLocalFile(drops.filePath(file)); };
        const auto drop = [&](const QString& file, const QByteArray& text) {
            return writeDesktop(drops.filePath(file), text) ? apps.importTaskbarLauncher(url(file)) : QString();
        };

        // Not a launcher, or no such file.
        QCOMPARE(apps.importTaskbarLauncher(QUrl(QStringLiteral("https://example.org/app.desktop"))), QString());
        QCOMPARE(apps.importTaskbarLauncher(url(QStringLiteral("notes.txt"))), QString());
        QCOMPARE(apps.importTaskbarLauncher(url(QStringLiteral("absent.desktop"))), QString());
        QCOMPARE(apps.importTaskbarLauncher(QUrl(QStringLiteral("file:relative.desktop"))), QString());
        QVERIFY(QDir().mkpath(drops.filePath(QStringLiteral("folder.desktop"))));
        QCOMPARE(apps.importTaskbarLauncher(url(QStringLiteral("folder.desktop"))), QString());
        // Not an application, or too big to be one.
        QCOMPARE(
            drop(QStringLiteral("link.desktop"), "[Desktop Entry]\nType=Link\nName=Link\nURL=https://x\n"), QString());
        QCOMPARE(drop(QStringLiteral("huge.desktop"), entry("Huge") + QByteArray(1024 * 1024, '#')), QString());

        // An installed app's own file is that app.
        QCOMPARE(apps.importTaskbarLauncher(QUrl::fromLocalFile(installed)), QStringLiteral("installed.desktop"));
        // A copy with the same actions moves its pin too.
        QCOMPARE(drop(QStringLiteral("actioned.desktop"), withAction), QStringLiteral("actioned.desktop"));

        // A launcher of its own, kept once: dropping it again, or its copy,
        // is the same pin.
        const QString own = drop(QStringLiteral("own.desktop"), entry("Own"));
        QVERIFY(AppModel::isImportedLauncher(own));
        QCOMPARE(apps.importTaskbarLauncher(url(QStringLiteral("own.desktop"))), own);
        QCOMPARE(drop(QStringLiteral("own-again.desktop"), entry("Own")), own);
        const QString copy = apps.desktopFile(own);
        QVERIFY(QFileInfo(copy).isFile());
        QCOMPARE(QFileInfo(copy).permissions() & (QFileDevice::ReadOther | QFileDevice::WriteOther),
            QFileDevice::Permissions());
        QCOMPARE(apps.importTaskbarLauncher(QUrl::fromLocalFile(copy)), own);
        // Read again by a new model.
        AppModel later;
        later.reload();
        QCOMPARE(later.name(own), QStringLiteral("Own"));

        if (geteuid() != 0) {
            // Unreadable, or nowhere to keep the copy.
            QVERIFY(writeDesktop(drops.filePath(QStringLiteral("secret.desktop")), entry("Secret")));
            QVERIFY(QFile::setPermissions(drops.filePath(QStringLiteral("secret.desktop")), QFileDevice::WriteOwner));
            QCOMPARE(apps.importTaskbarLauncher(url(QStringLiteral("secret.desktop"))), QString());
            const QString directory = QFileInfo(copy).absolutePath();
            QVERIFY(QFile::setPermissions(directory, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
            const QString refused = drop(QStringLiteral("refused.desktop"), entry("Refused"));
            QVERIFY(QFile::setPermissions(
                directory, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
            QCOMPARE(refused, QString());
            QVERIFY(QDir(directory).removeRecursively());
            const QString parent = QFileInfo(directory).absolutePath();
            QVERIFY(QFile::setPermissions(parent, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
            const QString nowhere = drop(QStringLiteral("nowhere.desktop"), entry("Nowhere"));
            QVERIFY(QFile::setPermissions(
                parent, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
            QCOMPARE(nowhere, QString());
        }
    }

    // Usage orders matches of the same tier, never across tiers
    // (docs/start-menu.md §4.2); launches through the model are recorded,
    // and uninstalled apps forgotten.
    void usageOrdersWithinATier()
    {
        QTemporaryDir state;
        qint64 now = 1'800'000'000;
        AppUsage usage(state.filePath(QStringLiteral("app-usage")), [&now] { return now; });
        for (const QByteArray& name : { QByteArray("Fire"), QByteArray("Firefox"), QByteArray("Firewall") }) {
            QVERIFY(writeDesktop(
                userApplications() + u'/' + QString::fromLatin1(name.toLower()) + ".desktop", entry(name)));
        }
        AppModel apps;
        apps.setUsage(&usage);
        apps.reload();
        apps.setQuery(QStringLiteral("fire"));
        const QStringList byName { "fire.desktop", "firefox.desktop", "firewall.desktop" };
        QCOMPARE(visibleIds(apps), byName);

        QVERIFY(apps.launchId(QStringLiteral("firewall.desktop")));
        QCOMPARE(usage.score(QStringLiteral("firewall.desktop")), 1.0);
        // Among the names starting with "fire", the one used first; "Fire",
        // the exact name, stays above it.
        QCOMPARE(visibleIds(apps), (QStringList { "fire.desktop", "firewall.desktop", "firefox.desktop" }));
        QVERIFY(apps.launch(2)); // Firefox, from the search: now used as much
        QCOMPARE(visibleIds(apps), byName);
        now += 14 * 24 * 3600;
        QVERIFY(apps.launchId(QStringLiteral("firefox.desktop"))); // and once more, two weeks later
        QCOMPARE(visibleIds(apps), byName);
        QVERIFY(apps.launchId(QStringLiteral("firewall.desktop")));
        QVERIFY(apps.launchId(QStringLiteral("firewall.desktop"))); // 2 + 1/2 against 1 + 1/2
        QCOMPARE(visibleIds(apps), (QStringList { "fire.desktop", "firewall.desktop", "firefox.desktop" }));

        // All apps stay by name.
        apps.setQuery(QString());
        QCOMPARE(visibleIds(apps), byName);

        // A shortcut elsewhere (the desktop) counts for its app, renamed
        // too; another program under an app's file name counts for nothing.
        const QString desktop = state.filePath(QStringLiteral("Desktop"));
        QVERIFY(writeDesktop(desktop + QStringLiteral("/Web.desktop"), entry("Firefox")));
        QVERIFY(writeDesktop(desktop + QStringLiteral("/fire.desktop"),
            "[Desktop Entry]\nType=Application\nName=Fire\nExec=true --other\n"));
        const double firefox = usage.score(QStringLiteral("firefox.desktop"));
        QVERIFY(apps.launchDesktopFile(desktop + QStringLiteral("/Web.desktop")));
        QCOMPARE(usage.score(QStringLiteral("firefox.desktop")), firefox + 1);
        QVERIFY(apps.launchDesktopFile(desktop + QStringLiteral("/fire.desktop")));
        QCOMPARE(usage.score(QStringLiteral("fire.desktop")), 0.0);

        QVERIFY(!apps.launchId(QStringLiteral("missing.desktop")));
        QCOMPARE(usage.score(QStringLiteral("missing.desktop")), 0.0);

        QVERIFY(QFile::remove(userApplications() + QStringLiteral("/firewall.desktop")));
        apps.reload();
        QCOMPARE(usage.score(QStringLiteral("firewall.desktop")), 0.0);
        QVERIFY(usage.score(QStringLiteral("firefox.desktop")) > 0);
    }

    // Typing tells the views which rows went, came or moved: a reset would
    // make them destroy and recreate every delegate (docs/start-menu.md
    // §9.2). Many changes at once still reset, which costs less.
    void typingUpdatesRowsWithoutReset()
    {
        for (const QByteArray& name : { QByteArray("Files"), QByteArray("Firefox"), QByteArray("Firewall"),
                 QByteArray("Kate"), QByteArray("Konsole"), QByteArray("Krita") }) {
            QVERIFY(writeDesktop(
                userApplications() + u'/' + QString::fromLatin1(name.toLower()) + ".desktop", entry(name)));
        }
        AppModel apps;
        apps.reload();
        QAbstractItemModelTester tester(&apps, QAbstractItemModelTester::FailureReportingMode::QtTest);
        QSignalSpy resets(&apps, &QAbstractItemModel::modelReset);
        QSignalSpy removed(&apps, &QAbstractItemModel::rowsRemoved);
        QSignalSpy inserted(&apps, &QAbstractItemModel::rowsInserted);
        QSignalSpy counts(&apps, &AppModel::countChanged);

        apps.setQuery(QStringLiteral("f"));
        QCOMPARE(visibleIds(apps), (QStringList { "files.desktop", "firefox.desktop", "firewall.desktop" }));
        apps.setQuery(QStringLiteral("fir"));
        QCOMPARE(visibleIds(apps), (QStringList { "firefox.desktop", "firewall.desktop" }));
        apps.setQuery(QStringLiteral("f"));
        QCOMPARE(visibleIds(apps), (QStringList { "files.desktop", "firefox.desktop", "firewall.desktop" }));
        apps.setQuery(QStringLiteral("f")); // the same text: nothing at all
        apps.setQuery(QString());
        QCOMPARE(apps.rowCount(), 6);
        QCOMPARE(resets.count(), 0);
        QCOMPARE(removed.count(), 2); // Kate, Konsole, Krita; then Files
        QCOMPARE(inserted.count(), 2); // Files; then the K's
        QCOMPARE(counts.count(), 4);
    }

    void symlinkedRootReplacementReattachesNestedWatches()
    {
        const QString link = userApplications();
        const QString parent = QFileInfo(link).absolutePath();
        const QString oldRoot = parent + QStringLiteral("/catalog-old");
        const QString newRoot = parent + QStringLiteral("/catalog-new");
        const QString oldApp = oldRoot + QStringLiteral("/nested/original.desktop");
        const QString newApp = newRoot + QStringLiteral("/nested/replacement.desktop");
        QVERIFY(writeDesktop(oldApp, entry("Old Catalog")));
        QVERIFY(writeDesktop(newApp, entry("New Catalog")));
        QVERIFY(QFile::link(oldRoot, link));
        QVERIFY(QFileInfo(link).isSymLink());

        AppModel apps;
        apps.reload();
        QCOMPARE(apps.name(QStringLiteral("nested-original.desktop")), QStringLiteral("Old Catalog"));
        QVERIFY(apps.name(QStringLiteral("nested-replacement.desktop")).isEmpty());

        // A package manager can atomically replace a symlink without changing
        // its pathname. rename(2) replaces the old symlink on Linux.
        const QString nextLink = link + QStringLiteral(".next");
        QVERIFY(QFile::link(newRoot, nextLink));
        const QByteArray from = QFile::encodeName(nextLink);
        const QByteArray to = QFile::encodeName(link);
        QCOMPARE(std::rename(from.constData(), to.constData()), 0);
        QTRY_COMPARE_WITH_TIMEOUT(apps.name(QStringLiteral("nested-replacement.desktop")),
            QStringLiteral("New Catalog"), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(apps.name(QStringLiteral("nested-original.desktop")).isEmpty(), 5000);

        // No parent-directory event is generated for a file added inside an
        // existing nested directory: its own watcher must be reattached too.
        const QString later = newRoot + QStringLiteral("/nested/later.desktop");
        QVERIFY(writeDesktop(later, entry("Later Catalog")));
        QTRY_COMPARE_WITH_TIMEOUT(apps.name(QStringLiteral("nested-later.desktop")),
            QStringLiteral("Later Catalog"), 5000);
    }
};

int main(int argc, char* argv[])
{
    QTemporaryDir sandbox;
    if (!sandbox.isValid()) {
        return 1;
    }

    const QString userData = sandbox.filePath(QStringLiteral("user"));
    const QString systemData = sandbox.filePath(QStringLiteral("system"));
    const QString installation = sandbox.filePath(QStringLiteral("var/lib/flatpak"));
    const QString flatpakData = installation + QStringLiteral("/exports/share");

    qputenv("XDG_DATA_HOME", QFile::encodeName(userData));
    qputenv("XDG_DATA_DIRS", QFile::encodeName(systemData));
    qputenv("FLATPAK_SYSTEM_DIR", QFile::encodeName(installation));
    qunsetenv("FLATPAK_USER_DIR");
    qputenv("VELA_TEST_SYSTEM_DATA", QFile::encodeName(systemData));
    qputenv("VELA_TEST_FLATPAK_DATA", QFile::encodeName(flatpakData));

    QCoreApplication app(argc, argv);
    AppModelWatchTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "appmodel_watch.moc"
