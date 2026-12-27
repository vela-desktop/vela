// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// KeepAwake against a logind of the test's own, on a private bus.

#include "fakeinhibitors.h"
#include "keepawake.h"

#include <QTest>
#include <QThreadPool>

#include <memory>
#include <vector>

class KeepAwakeTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QGuiApplication::setApplicationDisplayName(QStringLiteral("An app"));
        QVERIFY(m_logind.start());
    }

    void init() { m_logind.requests.clear(); }

    void holdsWhileAlive()
    {
        auto first = std::make_unique<KeepAwake>(QStringLiteral("Working"));
        QTRY_COMPARE(m_logind.held(), 1);
        QCOMPARE(m_logind.requests.constFirst(),
            QStringList({ QStringLiteral("idle"), QStringLiteral("An app"), QStringLiteral("Working"),
                QStringLiteral("block") }));
        auto second = std::make_unique<KeepAwake>(QStringLiteral("Working"));
        QTRY_COMPARE(m_logind.held(), 2);
        first.reset();
        QTRY_COMPARE(m_logind.held(), 1);
        second.reset();
        QTRY_COMPARE(m_logind.held(), 0);
    }

    // Work over before logind answers: its late answer must not hold.
    void releasedBeforeTheReply()
    {
        m_logind.delay = true;
        {
            const KeepAwake awake(QStringLiteral("Quick"));
            QTRY_COMPARE(m_logind.requests.size(), 1);
        }
        m_logind.delay = false;
        m_logind.answer();
        QTRY_COMPARE(m_logind.held(), 0);
    }

    // From worker threads, with no event loop, some over at once.
    void workerThreads()
    {
        QThreadPool pool;
        for (int i = 0; i < 200; ++i) {
            pool.start([i] {
                const KeepAwake awake(QStringLiteral("Worker"));
                QThread::usleep(i % 4 * 500);
            });
        }
        QTRY_COMPARE(m_logind.requests.size(), 200);
        QVERIFY(pool.waitForDone(10000));
        QTRY_COMPARE(m_logind.held(), 0);
    }

    void refused()
    {
        m_logind.refuse = true;
        const KeepAwake awake(QStringLiteral("Refused"));
        QTRY_COMPARE(m_logind.requests.size(), 1);
        m_logind.refuse = false;
        QCOMPARE(m_logind.held(), 0);
    }

private:
    FakeInhibitors m_logind;
};

int main(int argc, char** argv)
{
    // Before the first use of the system bus: never the computer's logind.
    if (!qEnvironmentVariableIsSet("VELA_TEST_PRIVATE_BUS")) {
        return 1;
    }
    qputenv("DBUS_SYSTEM_BUS_ADDRESS", qgetenv("DBUS_SESSION_BUS_ADDRESS"));
    QGuiApplication app(argc, argv);
    KeepAwakeTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "keepawake_test.moc"
