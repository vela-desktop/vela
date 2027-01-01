// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "vault.h"

#include <QDBusConnection>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <cstring>
#include <unistd.h>

using namespace Qt::StringLiterals;

namespace {

const auto service = u"org.freedesktop.secrets"_s;
const auto login = u"/org/freedesktop/secrets/collection/login"_s;
const auto collection = u"org.freedesktop.Secret.Collection"_s;

QString markerPath(const QString& name)
{
    return qEnvironmentVariable("VELA_TEST_MARKERS") + u'/' + name;
}

// Use the real QProcess framing and lifetime. The test binary substitutes
// only its own --worker branch, with no libsecret or desktop connection.
int fixture()
{
    QFile input;
    QFile output;
    if (!input.open(STDIN_FILENO, QIODevice::ReadOnly | QIODevice::Unbuffered)
        || !output.open(STDOUT_FILENO, QIODevice::WriteOnly | QIODevice::Unbuffered)
        || !qgetenv("SECRET_SERVICE_BUS_NAME").startsWith(':'))
        return 1;
    const auto request = QJsonDocument::fromJson(input.readLine(8192)).object();
    const auto action = request.value(u"action").toString();
    if (action == u"list" && QFile::exists(markerPath(u"busy"_s))) {
        return output.write(R"({"result":"busy"})") > 0 ? 0 : 1;
    }
    if (action == u"lock" || (action == u"list" && QFile::exists(markerPath(u"locked"_s)))) {
        return output.write(R"({"state":"locked","result":"ok"})") > 0 ? 0 : 1;
    }
    if (action == u"list" || action == u"unlock") {
        if (action == u"list" && QFile::exists(markerPath(u"pause"_s))) {
            QFile reading(markerPath(u"reading"_s));
            if (!reading.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return 1;
            // Hold the old snapshot while the lock notification is delivered.
            for (int i = 0; i < 500 && QFile::exists(markerPath(u"pause"_s)); ++i) QTest::qSleep(10);
        }
        return output.write(R"({"state":"ready","result":"ok","entries":[{"label":"Current"}]})") > 0 ? 0 : 1;
    }
    if (action == u"remove") {
        return output.write(QJsonDocument(QJsonObject { { u"result"_s, request.value(u"id") } }).toJson()) > 0 ? 0 : 1;
    }
    if (action != u"import" || request.value(u"size").toInt() != 7 || input.read(7) != "fixture") return 1;
    const auto dir = qEnvironmentVariable("VELA_IMPORT_RUNTIME");
    if (dir.isEmpty()) return 1;
    QFile marker(dir + u"/pending"_s);
    if (!marker.open(QIODevice::WriteOnly | QIODevice::NewOnly)) return 1;
    marker.close();
    if (!input.read(1).isEmpty()) return 1; // wait for cancellation
    if (request.value(u"id").toString() == u"crash") return 1;
    if (request.value(u"id").toString() == u"first") {
        return output.write(R"({"result":"interrupted","copied":0,"skipped":0,"failed":0})") > 0 ? 0 : 1;
    }
    return output.write(R"({"state":"ready","result":"interrupted","entries":[{"label":"Obsolete"}],)"
                        R"("copied":2,"skipped":3,"failed":1})")
            > 0
        ? 0
        : 1;
}

QStringList scratch()
{
    return QDir(qEnvironmentVariable("XDG_RUNTIME_DIR")).entryList({ u"vela-import-*"_s }, QDir::Dirs);
}

bool pending()
{
    const auto dirs = scratch();
    return dirs.size() == 1
        && QFile::exists(qEnvironmentVariable("XDG_RUNTIME_DIR") + u'/' + dirs.first() + u"/pending"_s);
}

} // namespace

class VaultTest : public QObject {
    Q_OBJECT

private slots:
    void lockUnlock()
    {
        auto bus = QDBusConnection::sessionBus();
        QVERIFY(bus.registerService(service));
        Vault vault;
        vault.refresh();
        QTRY_COMPARE(vault.state(), u"ready"_s);
        vault.lock();
        QTRY_COMPARE(vault.state(), u"locked"_s);
        QVERIFY(vault.entries().isEmpty());
        QVERIFY(vault.message().isEmpty());
        vault.unlock();
        QTRY_COMPARE(vault.state(), u"ready"_s);
        QCOMPARE(vault.entries().size(), 1);
        QVERIFY(vault.message().isEmpty());
        QVERIFY(bus.unregisterService(service));
    }

    void itemNotifications()
    {
        auto bus = QDBusConnection::sessionBus();
        QVERIFY(bus.registerService(service));
        Vault vault;
        vault.refresh();
        QTRY_COMPARE(vault.state(), u"ready"_s);
        QSignalSpy invalidated(&vault, &Vault::itemInvalidated);
        const auto path = login + u"/4"_s;
        for (const auto& member : { u"ItemChanged"_s, u"ItemDeleted"_s }) {
            auto change = QDBusMessage::createSignal(login, collection, member);
            change << QDBusObjectPath(path);
            QVERIFY(bus.send(change));
        }
        auto properties =
            QDBusMessage::createSignal(path, u"org.freedesktop.DBus.Properties"_s, u"PropertiesChanged"_s);
        properties << u"org.freedesktop.Secret.Item"_s << QVariantMap { { u"Label"_s, u"Changed"_s } } << QStringList();
        QVERIFY(bus.send(properties));
        QTRY_COMPARE(invalidated.count(), 3);
        for (const auto& args : invalidated) QCOMPARE(args.first().toString(), path);
        QTRY_VERIFY(!vault.busy() && !vault.pending());
        QCOMPARE(vault.state(), u"ready"_s);
        QVERIFY(bus.unregisterService(service));
    }

    void contention_data()
    {
        QTest::addColumn<bool>("stalled");
        QTest::newRow("finished") << false;
        QTest::newRow("stalled") << true;
    }

    void contention()
    {
        QFETCH(bool, stalled);
        auto bus = QDBusConnection::sessionBus();
        QVERIFY(bus.registerService(service));
        QFile writer(markerPath(u"busy"_s));
        const auto cleanup = qScopeGuard([&] {
            if (writer.exists()) writer.remove();
            bus.unregisterService(service);
        });
        Vault vault;
        vault.refresh();
        QTRY_COMPARE(vault.state(), u"ready"_s);
        QVERIFY(writer.open(QIODevice::WriteOnly | QIODevice::NewOnly));
        vault.refresh();
        QTRY_VERIFY(!vault.busy() && vault.pending());
        QCOMPARE(vault.state(), u"ready"_s);
        QCOMPARE(vault.entries().size(), 1);
        vault.remove(u"ok"_s);
        QVERIFY(!vault.busy());
        if (stalled) {
            // Exercise the same retry limit with explicit refreshes instead
            // of sleeping through each backoff interval.
            for (int i = 0; i < 12 && vault.pending(); ++i) {
                vault.refresh();
                QTRY_VERIFY(!vault.busy());
            }
            QCOMPARE(vault.state(), u"unavailable"_s);
            QVERIFY(vault.entries().isEmpty());
            QVERIFY(vault.error());
        } else {
            QVERIFY(writer.remove());
            QTRY_VERIFY(!vault.busy() && !vault.pending());
            QCOMPARE(vault.state(), u"ready"_s);
            QVERIFY(vault.message().isEmpty());
        }
    }

    void lockDuringRefresh_data()
    {
        QTest::addColumn<bool>("invalidate");
        QTest::newRow("Locked changed") << false;
        QTest::newRow("Locked invalidated") << true;
    }

    void lockDuringRefresh()
    {
        QFETCH(bool, invalidate);
        auto bus = QDBusConnection::sessionBus();
        QVERIFY(bus.registerService(service));
        QFile pause(markerPath(u"pause"_s));
        QFile locked(markerPath(u"locked"_s));
        const auto cleanup = qScopeGuard([&] {
            if (pause.exists()) pause.remove();
            locked.remove();
            QFile::remove(markerPath(u"reading"_s));
            bus.unregisterService(service);
        });
        Vault vault;
        vault.refresh();
        QTRY_COMPARE(vault.state(), u"ready"_s);
        QVERIFY(pause.open(QIODevice::WriteOnly | QIODevice::NewOnly));
        vault.refresh();
        QTRY_VERIFY(QFile::exists(markerPath(u"reading"_s)));
        QVERIFY(locked.open(QIODevice::WriteOnly | QIODevice::NewOnly));
        auto change = QDBusMessage::createSignal(login, u"org.freedesktop.DBus.Properties"_s, u"PropertiesChanged"_s);
        QVariantMap changed;
        QStringList invalidated;
        if (invalidate)
            invalidated << u"Locked"_s;
        else
            changed.insert(u"Locked"_s, true);
        change << collection << changed << invalidated;
        QVERIFY(bus.send(change));
        QTRY_VERIFY(vault.entries().isEmpty());
        QVERIFY(vault.busy());
        QVERIFY(vault.pending());
        bool obsolete = false;
        connect(&vault, &Vault::contentsChanged, &vault, [&] { obsolete |= vault.state() == u"ready"; });
        QVERIFY(pause.remove());
        QTimer burst;
        connect(&burst, &QTimer::timeout, &vault, [&] { QVERIFY(bus.send(change)); });
        burst.start(25);
        QTRY_COMPARE_WITH_TIMEOUT(vault.state(), u"locked"_s, 2000);
        burst.stop();
        QTRY_VERIFY(!vault.busy() && !vault.pending());
        QVERIFY(!obsolete);
        QVERIFY(vault.message().isEmpty());
    }

    void missingSnapshot_data()
    {
        QTest::addColumn<QString>("result");
        QTest::newRow("write confirmed") << u"ok"_s;
        QTest::newRow("write unconfirmed") << u"unconfirmed"_s;
    }

    void missingSnapshot()
    {
        QFETCH(QString, result);
        auto bus = QDBusConnection::sessionBus();
        QVERIFY(bus.registerService(service));
        Vault vault;
        vault.refresh();
        QTRY_COMPARE(vault.state(), u"ready"_s);
        QSignalSpy busy(&vault, &Vault::busyChanged);
        vault.remove(result);
        QTRY_VERIFY(busy.count() >= 4 && !vault.busy());
        QCOMPARE(vault.state(), u"ready"_s);
        QCOMPARE(vault.error(), result == u"unconfirmed");
        QVERIFY(vault.message().contains(result == u"ok" ? u"Changes saved" : u"did not confirm"));
        QVERIFY(bus.unregisterService(service));
    }

    void interrupted_data()
    {
        QTest::addColumn<QString>("mode");
        QTest::newRow("cancel") << u"cancel"_s;
        QTest::newRow("owner gone") << u"gone"_s;
        QTest::newRow("no reply") << u"crash"_s;
        QTest::newRow("first write unconfirmed") << u"first"_s;
    }

    void interrupted()
    {
        QFETCH(QString, mode);
        auto bus = QDBusConnection::sessionBus();
        QVERIFY(bus.registerService(service));
        Vault vault;
        bool obsolete = false;
        connect(&vault, &Vault::contentsChanged, &vault, [&] {
            const auto entries = vault.entries();
            for (const auto& entry : entries)
                if (entry.toMap().value(u"label"_s) == u"Obsolete"_s) obsolete = true;
        });
        vault.refresh();
        QTRY_COMPARE(vault.state(), u"ready"_s);
        QCOMPARE(vault.entries().size(), 1);
        QSignalSpy busy(&vault, &Vault::busyChanged);
        vault.importFrom(mode, u"fixture"_s);
        QTRY_VERIFY(pending());
        if (mode == u"gone") {
            QVERIFY(bus.unregisterService(service));
        } else {
            vault.cancel();
        }
        // Wait for both the interrupted write and the following refresh.
        // Losing the owner makes the second operation fail as well.
        QTRY_VERIFY(busy.count() >= 4 && !vault.busy());
        QVERIFY(!obsolete);
        QVERIFY(scratch().isEmpty());
        QVERIFY(!vault.message().contains(u"fixture"));
        if (mode == u"gone") {
            QVERIFY(vault.error());
            QVERIFY(vault.message().contains(u"service changed"));
            QVERIFY(vault.entries().isEmpty());
        } else {
            QVERIFY(vault.message().contains(u"Cancelled"));
            QTRY_COMPARE(vault.state(), u"ready"_s);
            QVERIFY(bus.unregisterService(service));
        }
        const bool counts = mode == u"cancel" || mode == u"gone";
        QVERIFY(!vault.message().contains(u"Imported 0"));
        QCOMPARE(vault.message().contains(u"Imported at least 2"), counts);
        QCOMPARE(vault.message().contains(u"Skipped 3"), counts);
        QCOMPARE(vault.message().contains(u"Could not copy"), counts);
    }
};

int main(int argc, char** argv)
{
    if (qgetenv("VELA_TEST_PRIVATE_BUS") != "1" || qEnvironmentVariableIsEmpty("XDG_RUNTIME_DIR")) return 1;
    if (argc == 2 && std::strcmp(argv[1], "--worker") == 0) return fixture();
    QTemporaryDir markers;
    if (!markers.isValid() || !qputenv("VELA_TEST_MARKERS", QFile::encodeName(markers.path()))) return 1;
    QCoreApplication app(argc, argv);
    VaultTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "vault_test.moc"
