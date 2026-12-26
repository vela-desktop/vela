// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "updatescope.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusVirtualObject>
#include <QFile>
#include <QSignalSpy>
#include <QTest>

#include <fcntl.h>
#include <sys/stat.h>

namespace {
constexpr auto service = QLatin1StringView("org.freedesktop.systemd1");
constexpr auto path = QLatin1StringView("/org/freedesktop/systemd1");
constexpr auto interface = QLatin1StringView("org.freedesktop.systemd1.Manager");

struct Unit {
    QString name;
};
QDBusArgument& operator<<(QDBusArgument& argument, const Unit& unit)
{
    argument.beginStructure();
    argument << unit.name << QString() << QStringLiteral("loaded") << QStringLiteral("active")
             << QStringLiteral("running") << QString() << QDBusObjectPath("/") << uint(0) << QString()
             << QDBusObjectPath("/");
    argument.endStructure();
    return argument;
}

const QDBusArgument& operator>>(const QDBusArgument& argument, Unit&)
{
    return argument;
}

class Manager final : public QDBusVirtualObject {
public:
    bool live = true;
    bool reject = false;
    QString pattern;
    int calls = 0;

    QString introspect(const QString&) const override { return {}; }

    bool handleMessage(const QDBusMessage& request, const QDBusConnection& bus) override
    {
        if (request.member() == QLatin1String("Subscribe")) {
            return bus.send(request.createReply());
        }
        if (request.member() != QLatin1String("ListUnitsByPatterns")) {
            return false;
        }
        ++calls;
        pattern = request.arguments().at(1).toStringList().value(0);
        if (reject) {
            return bus.send(request.createErrorReply(QDBusError::Failed, QStringLiteral("no inventory")));
        }
        QList<Unit> units;
        if (live) {
            units.append({ QString(pattern).replace(u'*', QStringLiteral("job")) });
        }
        return bus.send(request.createReply(QVariant::fromValue(units)));
    }
};
}

class ScopeTest final : public QObject {
    Q_OBJECT

private slots:
    void liveWithoutObserver()
    {
        QVERIFY(qEnvironmentVariableIsSet("VELA_TEST_PRIVATE_BUS"));
        qDBusRegisterMetaType<Unit>();
        qDBusRegisterMetaType<QList<Unit>>();
        auto bus = QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("scope-test"));
        Manager manager;
        QVERIFY(bus.registerVirtualObject(path, &manager));
        QVERIFY(bus.registerService(service));
        UpdateScope first;
        QSignalSpy checked(&first, &UpdateScope::refreshed);
        QTRY_VERIFY(!checked.isEmpty());
        QVERIFY(first.blocked());
        QCOMPARE(manager.pattern, QStringLiteral("vela-update-048f992bcd69eff1822b1dcef1039bbc-*.scope"));

        UpdateScope replacement;
        QSignalSpy repeated(&replacement, &UpdateScope::refreshed);
        QTRY_VERIFY(!repeated.isEmpty());
        QVERIFY(replacement.blocked());
        replacement.refresh();
        QTRY_COMPARE(repeated.size(), 2);
        QVERIFY(replacement.blocked());
        manager.live = false;
        auto event = QDBusMessage::createSignal(path, interface, QStringLiteral("UnitRemoved"));
        event << QString(manager.pattern).replace(u'*', QStringLiteral("job")) << QDBusObjectPath("/");
        QVERIFY(bus.send(event));
        QTRY_VERIFY_WITH_TIMEOUT(!first.blocked() && !replacement.blocked(), 2000);
        replacement.reconcile();
        QVERIFY(replacement.blocked());
        QTRY_VERIFY(!replacement.blocked());
        // The user manager accepted inventory calls but rejected the
        // scopes. OFD locks model two independent worker processes.
        const auto lock = qEnvironmentVariable("XDG_RUNTIME_DIR")
            + QStringLiteral("/vela-update-048f992bcd69eff1822b1dcef1039bbc.lock");
        QFile worker(lock);
        QFile another(lock);
        for (auto* file : { &worker, &another }) {
            QVERIFY(file->open(QIODevice::ReadWrite));
            struct flock hold { };
            hold.l_type = F_RDLCK;
            hold.l_whence = SEEK_SET;
            QCOMPARE(::fcntl(file->handle(), F_OFD_SETLK, &hold), 0);
            QCOMPARE(::futimens(file->handle(), nullptr), 0);
        }
        QTRY_VERIFY(first.blocked() && replacement.blocked());
        UpdateScope restarted;
        QSignalSpy inventory(&restarted, &UpdateScope::refreshed);
        QTRY_VERIFY(!inventory.isEmpty());
        QVERIFY(restarted.blocked());
        inventory.clear();
        worker.close();
        QTRY_VERIFY(!inventory.isEmpty());
        QVERIFY(restarted.blocked());
        another.close();
        QTRY_VERIFY(!restarted.blocked() && !replacement.blocked() && !first.blocked());

        manager.reject = true;
        replacement.refresh();
        QTRY_VERIFY(replacement.blocked());
        QVERIFY(replacement.unavailable());
        manager.reject = false;
        replacement.refresh();
        QTRY_VERIFY(!replacement.blocked());
        QVERIFY(!replacement.unavailable());
        QVERIFY(bus.unregisterService(service));
        QTRY_VERIFY(first.blocked() && replacement.blocked());
    }
};

QTEST_GUILESS_MAIN(ScopeTest)
#include "scope.moc"
