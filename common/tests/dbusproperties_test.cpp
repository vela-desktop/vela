// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Properties read without waiting (dbusproperties.h), on a private bus.

#include "dbusproperties.h"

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

class DBusPropertiesTest : public QObject {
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
        vela::dbus::getAll(m_client, m_service, m_path, m_interface, this,
            [&got](const std::optional<QVariantMap>& properties) { got = properties; });
        QVERIFY(!got); // later, never within the call
        QTRY_VERIFY(got);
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
        receiver.reset();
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

QTEST_GUILESS_MAIN(DBusPropertiesTest)
#include "dbusproperties_test.moc"
