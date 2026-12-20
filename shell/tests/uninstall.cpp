// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "systemactions.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>

class UninstallTest : public QObject {
    Q_OBJECT

    static void executable(const QString& path, const QByteArray& script)
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(script), script.size());
        QVERIFY(file.setPermissions(QFile::ReadOwner | QFile::ExeOwner));
    }

private slots:
    void route_data()
    {
        QTest::addColumn<QString>("root");
        QTest::addColumn<bool>("linked");
        QTest::addColumn<QByteArray>("command");
        const QByteArray user("flatpak uninstall --app --user 'org.example.Music';");
        const QByteArray system("flatpak uninstall --app --system 'org.example.Music';");
        QTest::newRow("user") << QStringLiteral("data/applications-fp") << false << user;
        QTest::newRow("system") << QStringLiteral("system apps") << false << system;
        QTest::newRow("system, secondary launcher") << QStringLiteral("system apps") << true << system;
        QTest::newRow("user, alias in XDG_DATA_DIRS") << QStringLiteral("user-alias") << true << user;
        QTest::newRow("system, alias in FLATPAK_SYSTEM_DIR") << QStringLiteral("real-system") << true << system;
        QTest::newRow("extra installation, secondary launcher")
            << QStringLiteral("extra") << true << QByteArray("flatpak uninstall --app 'org.example.Music';");
        QTest::newRow("unrelated exports")
            << QStringLiteral("other/flatpak") << false << QByteArray("sudo pacman -Rs ");
    }

    void route()
    {
        QFETCH(QString, root);
        QFETCH(bool, linked);
        QFETCH(QByteArray, command);
        QTemporaryDir home;
        QVERIFY(home.isValid());
        // Only these programs exist on PATH. The terminal records the
        // script it receives as "-e sh -c SCRIPT" without executing it.
        QVERIFY(qputenv("HOME", QFile::encodeName(home.path())));
        QVERIFY(qputenv("PATH", QFile::encodeName(home.path())));
        QVERIFY(qputenv("VELA_TERMINAL", "terminal"));
        qputenv("XDG_CONFIG_HOME", QFile::encodeName(home.filePath("config")));
        qputenv("XDG_CONFIG_DIRS", QFile::encodeName(home.filePath("system-config")));
        qputenv("XDG_DATA_HOME", QFile::encodeName(home.filePath("data")));
        qputenv("XDG_DATA_DIRS", QFile::encodeName(home.filePath(root + QStringLiteral("/exports/share"))));
        qputenv("FLATPAK_USER_DIR", QFile::encodeName(home.filePath("data/applications-fp")));
        qputenv("FLATPAK_SYSTEM_DIR", QFile::encodeName(home.filePath("system apps/")));
        executable(home.filePath("terminal"), "#!/bin/sh\nprintf '%s' \"$4\" > \"$HOME/recorded\"\n");
        executable(home.filePath("pacman"), "#!/bin/sh\nexit 1\n");
        SystemActions actions;
        // Missing directories have no canonical path. Only an exact match
        // should be classified as Flatpak when the exports do not exist.
        QVERIFY(!actions.canUninstall(home.filePath("system apps/exports/share/applications/app.desktop")));
        QVERIFY(actions.canUninstall(home.filePath("missing/exports/share/applications/app.desktop")));
        QVERIFY(QDir().mkpath(home.filePath("data/applications-fp")));
        QVERIFY(QDir().mkpath(home.filePath("real-system")));
        QVERIFY(QFile::link(home.filePath("data/applications-fp"), home.filePath("user-alias")));
        QVERIFY(QFile::link(home.filePath("real-system"), home.filePath("system apps")));
        const QString apps = home.filePath(root + QStringLiteral("/exports/share/applications"));
        QVERIFY(QDir().mkpath(apps));
        const QString name =
            linked ? QStringLiteral("org.example.Music.Player.desktop") : QStringLiteral("org.example.Music.desktop");
        const QString launcher = apps + u'/' + name;
        if (linked) {
            const QString target = home.filePath(
                root + QStringLiteral("/app/org.example.Music/current/active/export/share/applications/") + name);
            QVERIFY(QDir().mkpath(QFileInfo(target).path()));
            QVERIFY(QFile(target).open(QIODevice::WriteOnly));
            const QString relative =
                QStringLiteral("../../../app/org.example.Music/current/active/export/share/applications/") + name;
            QVERIFY(QFile::link(relative, launcher));
            QCOMPARE(QFileInfo(launcher).symLinkTarget(), target);
        } else {
            QVERIFY(QFile(launcher).open(QIODevice::WriteOnly));
        }
        QCOMPARE(actions.canUninstall(launcher), command.startsWith("sudo "));
        executable(home.filePath("flatpak"), "#!/bin/sh\nexit 1\n");
        QVERIFY(actions.canUninstall(launcher));
        actions.uninstall(launcher);
        QFile recorded(home.filePath("recorded"));
        QTRY_VERIFY(recorded.size() > 0);
        QVERIFY(recorded.open(QIODevice::ReadOnly));
        const QByteArray actual = recorded.readAll();
        QVERIFY2(actual.startsWith(command), actual.constData());
        QVERIFY(!actions.canUninstall(home.filePath("system apps/exports/share/applications/--all.desktop")));
        QVERIFY(!actions.canUninstall(home.filePath("data/applications/local.desktop")));
    }
};

QTEST_GUILESS_MAIN(UninstallTest)

#include "uninstall.moc"
