// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// The controller and all its observers are real. Only the peers on the
// private bus and the compositor's command socket are fixtures.
#include "powercontroller.h"

#include "compositorsocket.h"
#include "sleepguard.h"
#include "upowerbatteries.h"

#include <QDBusArgument>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusVariant>
#include <QDBusVirtualObject>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTest>

#include <algorithm>

namespace {

struct Inhibitor {
    QString mode;
};

QDBusArgument& operator<<(QDBusArgument& arg, const Inhibitor& inhibitor)
{
    arg.beginStructure();
    arg << QStringLiteral("shutdown:sleep") << QStringLiteral("App") << QStringLiteral("Job") << inhibitor.mode
        << uint(1000) << uint(123);
    arg.endStructure();
    return arg;
}

const QDBusArgument& operator>>(const QDBusArgument& arg, Inhibitor&)
{
    return arg;
}

struct Unit {
    QString name;
};

QDBusArgument& operator<<(QDBusArgument& arg, const Unit& unit)
{
    arg.beginStructure();
    arg << unit.name << QString() << QStringLiteral("loaded") << QStringLiteral("active") << QStringLiteral("running")
        << QString() << QDBusObjectPath("/") << uint(0) << QString() << QDBusObjectPath("/");
    arg.endStructure();
    return arg;
}

const QDBusArgument& operator>>(const QDBusArgument& arg, Unit&)
{
    return arg;
}

class Services final : public QDBusVirtualObject {
public:
    bool block = false;
    bool updating = false;
    bool delay = false;
    bool reject = false;
    int suspendCalls = 0;
    int inhibitorQueries = 0;
    int probeClosed = 0;
    bool rejectInventory = false;
    QString ability = QStringLiteral("yes");
    int inventories = 0;
    QString unit;
    QDBusMessage delayed;

    QString introspect(const QString&) const override { return {}; }

    bool handleMessage(const QDBusMessage& request, const QDBusConnection& bus) override
    {
        const auto method = request.member();
        auto reply = [&](const QVariant& value) { return bus.send(request.createReply(value)); };
        if (method == "EnumerateDevices") {
            return reply(QVariant::fromValue(QList<QDBusObjectPath> {}));
        }
        if (method == "GetAll") {
            if (request.path() == UPowerBatteries::displayDevice) {
                return reply(QVariantMap { { "Type", uint(0) } });
            }
            return reply(QVariantMap { { "OnBattery", false } });
        }
        if (method == "Get") {
            return reply(QVariant::fromValue(QDBusVariant(qulonglong(5000000))));
        }
        if (method == "Inhibit") {
            if (request.interface() == "org.freedesktop.portal.Inhibit") {
                return reply(QVariant::fromValue(QDBusObjectPath("/request")));
            }
            QFile file(QStringLiteral("/dev/null"));
            if (!file.open(QIODevice::ReadOnly)) return false;
            return reply(QVariant::fromValue(QDBusUnixFileDescriptor(file.handle())));
        }
        if (method == "Close" || method == "Subscribe") {
            if (method == "Close" && request.path() == "/request") ++probeClosed;
            return bus.send(request.createReply());
        }
        if (method == "ListUnitsByPatterns") {
            ++inventories;
            if (rejectInventory) return bus.send(request.createErrorReply(QDBusError::Failed, "Unavailable"));
            unit = request.arguments().at(1).toStringList().value(0).replace(u'*', QStringLiteral("build"));
            QList<Unit> jobs;
            if (updating) jobs.append({ unit });
            return reply(QVariant::fromValue(jobs));
        }
        if (method == "CanSuspend" || method == "CanHibernate") {
            return reply(ability);
        }
        if (method == "ListInhibitors") {
            ++inhibitorQueries;
            if (reject) return bus.send(request.createErrorReply(QDBusError::Failed, QStringLiteral("unavailable")));
            QList<Inhibitor> holds { { QStringLiteral("delay") } };
            if (block) holds.append({ QStringLiteral("block-weak") });
            const auto response = request.createReply(QVariant::fromValue(holds));
            if (delay) {
                request.setDelayedReply(true);
                delayed = response;
                delay = false;
                return true;
            }
            return bus.send(response);
        }
        if (method == "Suspend") {
            ++suspendCalls;
            return bus.send(request.createReply());
        }
        return false;
    }
};

// Read all policy changes. Only the newest one may be echoed in a ticket.
class Compositor {
public:
    QLocalSocket* peer = nullptr;
    QList<QByteArray> commands;
    QList<QByteArray> policy;
    int revision = 0;
    int instance = 41;
    int retry = 0;

    void receive()
    {
        while (peer->canReadLine()) {
            const auto command = peer->readLine().trimmed();
            commands.append(command);
            if (command.startsWith("power-policy ")) {
                policy = command.split(' ');
            }
        }
    }

    bool ready(bool blocked)
    {
        receive();
        return policy.size() == 9 && policy.at(2) == "3" && policy.at(3) == "300000" && policy.at(4) == "900000"
            && policy.at(5) == "1" && policy.at(6) == (blocked ? "1" : "0");
    }

    QByteArray ticket(int idle, int lock) const
    {
        return QByteArray::number(instance) + ' ' + policy.at(1) + ' ' + QByteArray::number(idle) + " 3 "
            + QByteArray::number(lock);
    }

    QString reason;
    void send(const QString& phase, int idle, int lock = 2, bool covered = false)
    {
        const QJsonObject state {
            { "power", 1 },
            { "instance", QString::number(instance) },
            { "revision", ++revision },
            { "retry", retry },
            { "phase", phase },
            { "policy", policy.value(1).toInt() },
            { "idle", idle },
            { "layout", 3 },
            { "lock", lock },
            { "covered", covered },
            { "eligible", true },
            { "guard", true },
            { "screensaver", true },
            { "portal", true },
            { "blocked", false },
            { "idleBlocked", false },
            { "reason", reason },
        };
        peer->write(QJsonDocument(state).toJson(QJsonDocument::Compact) + '\n');
    }

    int count(const QByteArray& prefix)
    {
        receive();
        return std::count_if(
            commands.cbegin(), commands.cend(), [&](const QByteArray& command) { return command.startsWith(prefix); });
    }
};
}

class PowerControllerTest final : public QObject {
    Q_OBJECT

private slots:
    void authorization()
    {
        QVERIFY(qEnvironmentVariableIsSet("VELA_TEST_PRIVATE_BUS"));
        QVERIFY(qgetenv("WAYLAND_DISPLAY") == "wayland-update-test");
        qunsetenv("VELA_LOCAL_POWER");
        qunsetenv("VELA_NESTED");
        qunsetenv("WLR_BACKENDS");
        QVERIFY(QDir().mkpath(QFileInfo(PowerPolicy::path()).absolutePath()));
        QFile config(PowerPolicy::path());
        QVERIFY(config.open(QIODevice::WriteOnly | QIODevice::NewOnly));
        QVERIFY(config.write("power-defaults=0.3\nscreen-off=5\nsuspend=15\n") > 0);
        config.close();

        qDBusRegisterMetaType<Inhibitor>();
        qDBusRegisterMetaType<QList<Inhibitor>>();
        qDBusRegisterMetaType<Unit>();
        qDBusRegisterMetaType<QList<Unit>>();
        Services services;
        auto backend = QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("power-peers"));
        QVERIFY(backend.registerVirtualObject("/", &services, QDBusConnection::SubPath));
        for (const auto* name : { "org.freedesktop.systemd1", "org.freedesktop.login1", "org.freedesktop.UPower",
                 "org.freedesktop.portal.Desktop" }) {
            QVERIFY(backend.registerService(QString::fromLatin1(name)));
        }
        QLocalServer server;
        QVERIFY(server.listen(compositor::socketPath()));
        const auto bus = QDBusConnection::sessionBus();
        UPowerBatteries batteries(bus);
        SleepGuard guard(bus, {});
        PowerController controller(&guard, &batteries, bus);
        Compositor desktop;
        batteries.start();
        guard.start();
        QTRY_VERIFY(server.hasPendingConnections());
        desktop.peer = server.nextPendingConnection();
        QTRY_COMPARE(desktop.count("watch power"), 1);
        QCOMPARE(desktop.count("power-control 1"), 1);
        QCOMPARE(desktop.count("watch lock"), 1);
        desktop.send("idle", 1);
        QTRY_COMPARE(batteries.powerState().machine, MachineType::Desktop);

        // One message for a failure: logind's words, or that time ran out.
        QSignalSpy failure(&controller, &PowerController::failure);
        desktop.reason = QStringLiteral("Refused");
        desktop.send("failed", 1);
        desktop.send("failed", 1);
        QTRY_COMPARE(failure.count(), 1);
        QCOMPARE(failure.constLast().constFirst().toString(), QStringLiteral("Refused"));
        desktop.reason.clear();
        desktop.send("idle", 1);
        desktop.send("failed", 1);
        QTRY_COMPARE(failure.count(), 2);
        QVERIFY(failure.constLast().constFirst().toString().contains(QStringLiteral("in time")));
        desktop.send("idle", 1);
        QTRY_VERIFY(desktop.ready(false));
        QVERIFY(guard.handedOver());
        QTRY_COMPARE(services.probeClosed, 1);

        // The lock gets a new generation during preparation. A repeated
        // snapshot cannot authorize twice, or before coverage.
        const int before = services.inventories;
        desktop.send("due", 10);
        QTRY_COMPARE(desktop.count("power-prepare "), 1);
        QCOMPARE(desktop.commands.last(), "power-prepare " + desktop.ticket(10, 2));
        const int checked = services.inhibitorQueries;
        desktop.send("covering", 10, 7);
        desktop.send("covering", 10, 8, true);
        QTRY_COMPARE(desktop.count("power-authorize "), 1);
        QCOMPARE(services.inhibitorQueries, checked + 1);
        QCOMPARE(desktop.commands.last(), "power-authorize " + desktop.ticket(10, 8));
        QVERIFY(services.inventories >= before + 2);
        desktop.send("covering", 10, 8, true);
        desktop.send("idle", 11);

        // A scope survives an observer's death. Even without UnitNew the
        // fresh inventory between lock and authorization must find it.
        desktop.send("due", 12);
        QTRY_COMPARE(desktop.count("power-prepare "), 2);
        services.updating = true;
        desktop.send("covering", 12, 9, true);
        QTRY_VERIFY(desktop.ready(true));
        QCOMPARE(desktop.count("power-authorize "), 1);
        services.updating = false;
        auto removed =
            QDBusMessage::createSignal("/org/freedesktop/systemd1", "org.freedesktop.systemd1.Manager", "UnitRemoved");
        removed << services.unit << QDBusObjectPath("/");
        QVERIFY(backend.send(removed));
        QTRY_VERIFY(desktop.ready(false));

        // A weak system blocker has the same effect. A delay alone did not.
        services.block = true;
        desktop.send("due", 13);
        QTRY_VERIFY(desktop.ready(true));
        QCOMPARE(desktop.count("power-prepare "), 2);
        services.block = false;
        auto cleared = QDBusMessage::createSignal(
            "/org/freedesktop/login1", "org.freedesktop.DBus.Properties", "PropertiesChanged");
        cleared << QStringLiteral("org.freedesktop.login1.Manager") << QVariantMap()
                << QStringList { QStringLiteral("BlockWeakInhibited") };
        QVERIFY(backend.send(cleared));
        QTRY_VERIFY(desktop.ready(false));

        // Interactive sleep may prompt. Automatic suspend must never do so.
        services.ability = QStringLiteral("challenge");
        desktop.send("due", 14);
        QTRY_VERIFY(desktop.ready(true));
        QCOMPARE(desktop.count("power-prepare "), 2);
        services.ability = QStringLiteral("yes");
        QVERIFY(backend.send(cleared));
        QTRY_VERIFY(desktop.ready(false));

        // No callback from the previous compositor can send on the new
        // connection. Its own first fresh ticket must still work.
        services.delay = true;
        desktop.send("due", 15);
        QTRY_VERIFY(services.delayed.type() == QDBusMessage::ReplyMessage);
        desktop.peer->abort();
        QTRY_VERIFY(server.hasPendingConnections());
        desktop.peer = server.nextPendingConnection();
        desktop.policy.clear();
        desktop.instance = 42;
        desktop.revision = 0;
        QTRY_COMPARE(desktop.count("watch power"), 2);
        QVERIFY(backend.send(services.delayed));
        desktop.send("idle", 1);
        QTRY_VERIFY(desktop.ready(false));
        QCOMPARE(desktop.count("power-prepare "), 2);
        desktop.send("due", 16);
        QTRY_COMPARE(desktop.count("power-prepare "), 3);
        QCOMPARE(desktop.commands.last(), "power-prepare " + desktop.ticket(16, 2));
        QTRY_COMPARE(services.probeClosed, 2);
        QCOMPARE(desktop.count("power-authorize "), 1);
        QCOMPARE(services.suspendCalls, 0); // Only the compositor may commit.

        // A shutdown-only blocker must not alter either timer.
        desktop.send("idle", 17);
        const auto policies = desktop.count("power-policy ");
        const auto queries = services.inhibitorQueries;
        auto unrelated = QDBusMessage::createSignal(
            "/org/freedesktop/login1", "org.freedesktop.DBus.Properties", "PropertiesChanged");
        unrelated << QStringLiteral("org.freedesktop.login1.Manager")
                  << QVariantMap { { QStringLiteral("BlockInhibited"), QStringLiteral("shutdown") } } << QStringList();
        QVERIFY(backend.send(unrelated));
        QTRY_VERIFY(services.inhibitorQueries > queries);
        QCOMPARE(desktop.count("power-policy "), policies);

        // A temporary user manager failure need not change its bus
        // owner. Real input alone must restart the exhausted inventory.
        services.rejectInventory = true;
        QVERIFY(backend.send(removed));
        QTRY_VERIFY(desktop.ready(true));
        QTRY_COMPARE_WITH_TIMEOUT(desktop.count("power-retry"), 1, 12000);
        services.rejectInventory = false;
        ++desktop.retry;
        desktop.send("idle", 17);
        QTRY_VERIFY(desktop.ready(false));

        // A vanished service response stops polling after 1, 2 and 4 s.
        // The compositor sends one new generation on actual input.
        services.reject = true;
        QVERIFY(backend.send(cleared));
        QTRY_COMPARE_WITH_TIMEOUT(desktop.count("power-retry"), 2, 12000);
        QTRY_VERIFY(desktop.ready(true));
        services.reject = false;
        ++desktop.retry;
        desktop.send("idle", 18);
        QTRY_VERIFY(desktop.ready(false));

        // A changed file can beat the filesystem watcher's debounce during
        // the final authorization. Do not send the obsolete ticket.
        services.delayed = {};
        services.delay = true;
        desktop.send("covering", 19, 9, true);
        QTRY_VERIFY(services.delayed.type() == QDBusMessage::ReplyMessage);
        QVERIFY(config.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QVERIFY(config.write("power-defaults=0.3\nscreen-off=5\nsuspend=0\n") > 0);
        config.close();
        QVERIFY(backend.send(services.delayed));
        QTRY_VERIFY((desktop.receive(), desktop.policy.value(4) == "0"));
        QCOMPARE(desktop.count("power-authorize "), 1);
        QVERIFY(config.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QVERIFY(config.write("power-defaults=unknown\n") > 0);
        config.close();
        QTRY_COMPARE(desktop.count("power-disarm "), 1);
        const int sent = desktop.count("power-policy ");
        desktop.send("idle", 20);
        QVERIFY(config.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QVERIFY(config.write("power-defaults=0.3\nscreen-off=5\nsuspend=15\n") > 0);
        config.close();
        QTRY_VERIFY(desktop.count("power-policy ") > sent);
        QTRY_VERIFY(desktop.ready(false));
        QCOMPARE(desktop.policy.at(7), "2"); // only suspend changed during the read error

        const QString portal = QStringLiteral("org.freedesktop.impl.portal.desktop.vela");
        for (int i = 1; i <= 2; ++i) {
            QVERIFY(backend.registerService(portal));
            QVERIFY(backend.unregisterService(portal));
            QTRY_COMPARE(services.probeClosed, 2 + i);
        }
    }
};

QTEST_GUILESS_MAIN(PowerControllerTest)
#include "powercontroller_test.moc"
