// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "powerpolicy.h"
#include "../../common/configlock.h"
#include "powerpanel.h"
#include "compositorsocket.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLockFile>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <sys/stat.h>

class PowerPolicyTest : public QObject {
    Q_OBJECT

    QTemporaryDir m_root;

    static QByteArray data()
    {
        QFile file(PowerPolicy::path());
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }

    static void put(const QByteArray& bytes)
    {
        QFile file(PowerPolicy::path());
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(bytes), bytes.size());
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_root.isValid());
        qputenv("XDG_CONFIG_HOME", m_root.path().toUtf8());
        qputenv("XDG_RUNTIME_DIR", m_root.path().toUtf8());
        qputenv("WAYLAND_DISPLAY", "wayland-power-test");
        QVERIFY(QDir().mkpath(QFileInfo(PowerPolicy::path()).absolutePath()));
    }

    void noImplicitOptIn()
    {
        const auto initial = PowerPolicy::load();
        QVERIFY(initial.valid && !initial.adopted && !initial.marked);
        QCOMPARE(initial.battery.screen, 10.0);
        QCOMPARE(initial.battery.suspend, 0.0);
        QVERIFY(!QFile::exists(PowerPolicy::path()));
        QVERIFY(initial.edit(QStringLiteral("adopt"), 1));
        const auto p = PowerPolicy::load();
        QVERIFY(p.adopted);
        QCOMPARE(p.battery.screen, 5.0);
        QCOMPARE(p.battery.suspend, 15.0);
        QCOMPARE(p.external.screen, 10.0);
        QCOMPARE(p.external.suspend, 30.0);
        QCOMPARE(p.desktop.suspend, 0.0);
        QVERIFY(data().contains("automatic-saver=yes"));
    }

    void legacyAndConcurrentEdits()
    {
        put("# preserve\nother=7\nscreen-off=4.125\nscreen-off=0\nlock-on-idle=no\n");
        const auto initial = PowerPolicy::load();
        QCOMPARE(initial.battery.screen, 0.0);
        QCOMPARE(initial.external.screen, 0.0);
        QVERIFY(!initial.lock);
        QVERIFY(initial.edit(QStringLiteral("screen-off-battery"), 5));
        QVERIFY(!initial.edit(QStringLiteral("suspend-ac"), 5));
        QVERIFY(PowerPolicy::load().edit(QStringLiteral("suspend-battery"), 15));
        QVERIFY(PowerPolicy::load().edit(QStringLiteral("screen-off-ac"), 10));
        QVERIFY(PowerPolicy::load().edit(QStringLiteral("suspend-ac"), 0));
        QVERIFY(PowerPolicy::load().edit(QStringLiteral("adopt"), 1));
        const auto p = PowerPolicy::load();
        QCOMPARE(p.battery.screen, 5.0);
        QCOMPARE(p.battery.suspend, 15.0);
        QCOMPARE(p.external.screen, 10.0);
        QCOMPARE(p.external.suspend, 0.0);
        QVERIFY(data().startsWith("# preserve\nother=7\nscreen-off=4.125\nscreen-off=0\nlock-on-idle=no\n"));
        QVERIFY(!p.edit(QStringLiteral("unknown"), 1));
        QVERIFY(!p.edit(QStringLiteral("suspend"), -1));
        const auto dir = QFile::encodeName(QFileInfo(PowerPolicy::path()).absolutePath());
        const int writer = vela_config_lock_directory(dir.constData());
        QVERIFY(writer >= 0);
        QVERIFY(!p.edit(QStringLiteral("suspend-ac"), 30));
        QCOMPARE(::close(writer), 0);
        QLockFile lock(PowerPolicy::path() + QStringLiteral(".lock"));
        QVERIFY(lock.tryLock(0));
        QVERIFY(!p.edit(QStringLiteral("suspend-ac"), 30));
        QCOMPARE(PowerPolicy::load(), p);
    }

    void damagedOrMissingVersion()
    {
        put("lock-on-idle=true\nscreen-off=5\n");
        const auto enabled = PowerPolicy::load();
        QVERIFY(enabled.valid && enabled.lock);
        QVERIFY(enabled.edit(QStringLiteral("suspend-battery"), 15));
        QVERIFY(PowerPolicy::load().lock);
        QVERIFY(data().contains("lock-on-idle=true"));
        QVERIFY(PowerPolicy::parse("blocca=sì\n").valid);
        put("spegni-schermo=0\nblocca=no\n");
        QCOMPARE(PowerPolicy::load().battery.screen, 0.);
        QCOMPARE(PowerPolicy::load().forSource(PowerPolicy::Unknown).screen, 0.);
        QCOMPARE(PowerPolicy::load().forSource(PowerPolicy::Unknown).suspend, 0.);
        QVERIFY(!PowerPolicy::load().lock);
        put("screen-off=2.375\nsuspend-ac=25\nautomatic-saver=yes\n");
        auto p = PowerPolicy::load();
        QCOMPARE(p.battery.screen, 2.375);
        QCOMPARE(PowerPolicy::milliseconds(p.external.screen), 142500);
        QCOMPARE(p.external.suspend, 0.);
        QVERIFY(p.edit(QStringLiteral("mark"), 0));
        QVERIFY(data().contains("power-defaults=legacy"));
        QVERIFY(data().contains("automatic-saver=no"));
        QCOMPARE(PowerPolicy::load().external.suspend, 0.);
        put("power-defaults=0.3\nscreen-off=0\n");
        QCOMPARE(PowerPolicy::load().battery.suspend, 0.);
        put("power-defaults=0.4\nsuspend-ac=10\n");
        QVERIFY(!PowerPolicy::load().valid);
        put("power-defaults=0.3\nsuspend-ac=nan\nsuspend-battery=1\n");
        QVERIFY(!PowerPolicy::load().valid);
        QCOMPARE(PowerPolicy::load().battery.suspend, 0.);
    }

    void shellConfigChangedBeforeEdit()
    {
        put("power-defaults=0.3\nsuspend=0\n");
        const auto initial = PowerPolicy::load();
        QVERIFY(initial.valid);
        const auto previous = data();
        const auto shell = QSettings(QStringLiteral("Vela"), QStringLiteral("vela-shell")).fileName();
        QVERIFY(QDir().mkpath(shell));
        QVERIFY(!initial.edit(QStringLiteral("suspend"), 15));
        QCOMPARE(data(), previous);
        QVERIFY(QDir().rmdir(shell));
        QVERIFY(initial.edit(QStringLiteral("suspend"), 15));
        QCOMPARE(PowerPolicy::load().desktop.suspend, 15.);
    }

    void incompleteOrSpecialFile()
    {
        const auto full = QByteArray(1024 * 1024 - 1, '#') + '\n';
        put(full);
        const auto policy = PowerPolicy::load();
        QVERIFY(policy.valid);
        QVERIFY(!policy.edit(QStringLiteral("suspend"), 15));
        QCOMPARE(data(), full);
        put("power-defaults=0.3\nsuspend=15\nsuspend");
        QVERIFY(!PowerPolicy::load().valid);
        QVERIFY(QFile::remove(PowerPolicy::path()));
        QCOMPARE(::mkfifo(QFile::encodeName(PowerPolicy::path()).constData(), 0600), 0);
        QVERIFY(!PowerPolicy::load().valid);
        QVERIFY(QFile::remove(PowerPolicy::path()));
    }

    void requestedValueAndStaleReply()
    {
        QLocalServer server;
        QVERIFY(server.listen(compositor::socketPath() + QStringLiteral(".power")));
        PowerPanel panel;
        QTRY_VERIFY(server.hasPendingConnections());
        auto* client = server.nextPendingConnection();
        const QString key = QStringLiteral("suspend-ac");
        client->write("{\"revision\":\"v1\",\"valid\":true,\"suspend-ac\":30}\n");
        QTRY_COMPARE(panel.state().value(key).toInt(), 30);
        panel.setValue(key, 0);
        QVERIFY(panel.pending());
        QCOMPARE(panel.state().value(key).toInt(), 0);
        QTRY_VERIFY(client->canReadLine());
        const auto edit = QJsonDocument::fromJson(client->readLine()).object();
        QCOMPARE(edit.value("revision").toString(), QStringLiteral("v1"));
        client->write("{\"ok\":true,\"id\":0}\n{\"ok\":false,\"id\":1}\n");
        QTRY_VERIFY(!panel.pending());
        QVERIFY(panel.error());
        QCOMPARE(panel.state().value(key).toInt(), 30);
        panel.setValue(key, 15);
        client->write("{\"revision\":\"v2\",\"valid\":true,\"suspend-ac\":15}\n{\"ok\":true,\"id\":2}\n");
        QTRY_VERIFY(!panel.pending());
        QVERIFY(!panel.error());
        QCOMPARE(panel.state().value(key).toInt(), 15);
    }
};

QTEST_GUILESS_MAIN(PowerPolicyTest)
#include "powerpolicy_test.moc"
