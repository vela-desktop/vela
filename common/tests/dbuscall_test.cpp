// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Calls and properties without waiting (dbuscall.h), on a private bus.

#include "dbuscall.h"

#include <QPointer>
#include <QTest>

#include <memory>

class Lamp : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.vela.Test.Lamp")
    Q_PROPERTY(bool On MEMBER on)
    Q_PROPERTY(QString Name MEMBER name)

public:
    bool on = true;
    QString name = QStringLiteral("Desk");
};

class DBusCallTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QVERIFY(m_bus.registerService(m_service));
        QVERIFY(m_bus.registerObject(m_path, &m_lamp, QDBusConnection::ExportAllProperties));
    }

    void readsAll()
    {
        std::optional<QVariantMap> got;
        QObject receiver;
        vela::dbus::getAll(m_client, m_service, m_path, m_interface, &receiver,
            [&got](const std::optional<QVariantMap>& properties) { got = properties; });
        QPointer<QDBusPendingCallWatcher> watcher = receiver.findChild<QDBusPendingCallWatcher*>();
        QVERIFY(watcher);
        QVERIFY(!got); // later, never within the call
        QTRY_VERIFY(got);
        QTRY_VERIFY(!watcher); // The receiver outlives the completed request.
        QCOMPARE(
            *got, QVariantMap({ { QStringLiteral("On"), true }, { QStringLiteral("Name"), QStringLiteral("Desk") } }));
    }

    void readsOne()
    {
        std::optional<QVariant> got;
        vela::dbus::get(m_client, m_service, m_path, m_interface, QStringLiteral("Name"), this,
            [&got](const std::optional<QVariant>& name) { got = name; });
        QTRY_VERIFY(got);
        QCOMPARE(*got, QVariant(QStringLiteral("Desk")));
    }

    void callsAndConverts()
    {
        const QDBusMessage message = QDBusMessage::createMethodCall(
            m_service, m_path, QStringLiteral("org.freedesktop.DBus.Introspectable"), QStringLiteral("Introspect"));
        QString description;
        vela::dbus::call(m_client, message, this, [&description](const QDBusPendingReply<QString>& reply) {
            QVERIFY(!reply.isError());
            description = reply.value();
        });
        QVERIFY(description.isEmpty()); // later, never within the call
        QTRY_VERIFY(description.contains(m_interface));
    }

    // The error arrives as the service or Qt gave it, also without a bus.
    void saysWhatWentWrong()
    {
        const QDBusMessage message =
            QDBusMessage::createMethodCall(m_service, m_path, m_interface, QStringLiteral("Explode"));
        QList<QDBusError::ErrorType> errors;
        const auto failed = [&errors](const QDBusPendingCall& call) { errors.append(call.error().type()); };
        vela::dbus::call(m_client, message, this, failed);
        QTRY_COMPARE(errors.size(), 1);
        vela::dbus::call(QDBusConnection(QStringLiteral("no such bus")), message, this, failed);
        QCOMPARE(errors.size(), 1);
        QTRY_COMPARE(errors.size(), 2);
        QCOMPARE(errors, QList({ QDBusError::UnknownInterface, QDBusError::Disconnected }));
    }

    // Nothing to read is an answer too: a caller waiting for it goes on.
    void answersWithNothing()
    {
        int answers = 0;
        const auto nothing = [&answers](const auto& value) {
            QVERIFY(!value);
            ++answers;
        };
        const QString missing = QStringLiteral("org.vela.Test.Missing");
        vela::dbus::getAll(m_client, missing, m_path, m_interface, this, nothing);
        vela::dbus::get(m_client, missing, m_path, m_interface, QStringLiteral("On"), this, nothing);
        vela::dbus::get(m_client, m_service, m_path, m_interface, QStringLiteral("Color"), this, nothing);
        vela::dbus::getAll(
            QDBusConnection(QStringLiteral("no such bus")), m_service, m_path, m_interface, this, nothing);
        QCOMPARE(answers, 0);
        QTRY_COMPARE(answers, 4);
    }

    void forgetsAReceiverThatIsGone()
    {
        bool called = false;
        auto receiver = std::make_unique<QObject>();
        vela::dbus::getAll(m_client, m_service, m_path, m_interface, receiver.get(),
            [&called](const std::optional<QVariantMap>&) { called = true; });
        QPointer<QDBusPendingCallWatcher> watcher = receiver->findChild<QDBusPendingCallWatcher*>();
        QVERIFY(watcher);
        receiver.reset();
        QVERIFY(!watcher);
        bool after = false;
        vela::dbus::getAll(m_client, m_service, m_path, m_interface, this,
            [&after](const std::optional<QVariantMap>&) { after = true; });
        QTRY_VERIFY(after);
        QVERIFY(!called);
    }

private:
    const QString m_service = QStringLiteral("org.vela.Test");
    const QString m_path = QStringLiteral("/Lamp");
    const QString m_interface = QStringLiteral("org.vela.Test.Lamp");
    Lamp m_lamp;
    QDBusConnection m_bus = QDBusConnection::sessionBus();
    // Another connection: calls go through the bus.
    QDBusConnection m_client = QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("client"));
};

QTEST_GUILESS_MAIN(DBusCallTest)
#include "dbuscall_test.moc"
