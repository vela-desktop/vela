// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The popups' tiles outlive their notifications for the time of their way out
// (src/notificationstack.h), and the server never knows.

#include "notifications.h"
#include "notificationstack.h"
#include "privatehome.h"

#include <QAbstractItemModelTester>
#include <QGuiApplication>
#include <QSignalSpy>
#include <QTest>

using namespace vela::test;

namespace {

uint notify(NotificationServer& server, const QString& summary, uint replaces = 0, int timeout = 5000)
{
    return server.Notify(QStringLiteral("Mail"), replaces, QString(), summary, QString(), {}, {}, timeout);
}

// "a, (b), c": the tiles top to bottom, leaving ones in parentheses.
QString tiles(const NotificationStack& stack)
{
    QStringList found;
    for (int i = 0; i < stack.count(); ++i) {
        const QString summary = stack.index(i).data(NotificationServer::SummaryRole).toString();
        found << (stack.index(i).data(NotificationStack::LeavingRole).toBool() ? QStringLiteral("(%1)").arg(summary)
                                                                               : summary);
    }
    return found.join(QStringLiteral(", "));
}

int key(const NotificationStack& stack, int row)
{
    return stack.index(row).data(NotificationStack::KeyRole).toInt();
}

} // namespace

class NotificationStackTest : public QObject {
    Q_OBJECT

private slots:
    void dismissedStaysUntilReleased()
    {
        NotificationServer server;
        NotificationStack stack(&server);
        QAbstractItemModelTester tester(&stack);
        QSignalSpy closed(&server, &NotificationServer::NotificationClosed);
        notify(server, QStringLiteral("a"));
        const uint b = notify(server, QStringLiteral("b"));
        notify(server, QStringLiteral("c"));
        server.dismiss(b);
        // The app hears at once; the tile is still where it was.
        QCOMPARE(closed.count(), 1);
        QCOMPARE(server.count(), 2);
        QCOMPARE(tiles(stack), QStringLiteral("a, (b), c"));
        QVERIFY(stack.leaving());
        QCOMPARE(stack.index(1).data(NotificationServer::IdRole).toUInt(), b);

        stack.release(key(stack, 0)); // not leaving: nothing happens
        QCOMPARE(stack.count(), 3);
        stack.release(key(stack, 1));
        QCOMPARE(tiles(stack), QStringLiteral("a, c"));
        QVERIFY(!stack.leaving());
    }

    void theLastOneKeepsTheWindow()
    {
        NotificationServer server;
        NotificationStack stack(&server);
        const uint a = notify(server, QStringLiteral("a"));
        QSignalSpy count(&stack, &NotificationStack::countChanged);
        server.dismiss(a);
        QCOMPARE(server.count(), 0);
        QCOMPARE(stack.count(), 1);
        stack.release(key(stack, 0));
        QCOMPARE(stack.count(), 0);
        QVERIFY(count.count() >= 1);
    }

    void expiredLeavesToo()
    {
        NotificationServer server;
        NotificationStack stack(&server);
        notify(server, QStringLiteral("a"), 0, 50);
        QTRY_COMPARE(tiles(stack), QStringLiteral("(a)"));
    }

    // Others come, change and go while one leaves.
    void changesWhileLeaving()
    {
        NotificationServer server;
        NotificationStack stack(&server);
        QAbstractItemModelTester tester(&stack);
        const uint a = notify(server, QStringLiteral("a"));
        const uint b = notify(server, QStringLiteral("b"));
        server.dismiss(a);
        const uint c = notify(server, QStringLiteral("c"));
        QCOMPARE(tiles(stack), QStringLiteral("(a), b, c"));
        notify(server, QStringLiteral("b2"), b);
        QCOMPARE(tiles(stack), QStringLiteral("(a), b2, c"));
        server.dismiss(c);
        QCOMPARE(tiles(stack), QStringLiteral("(a), b2, (c)"));
        const int second = key(stack, 2);
        stack.release(key(stack, 0));
        QCOMPARE(tiles(stack), QStringLiteral("b2, (c)"));
        stack.release(second);
        QCOMPARE(tiles(stack), QStringLiteral("b2"));
    }

    // The fifth popup sends the oldest away.
    void tooMany()
    {
        NotificationServer server;
        NotificationStack stack(&server);
        for (const char* name : { "a", "b", "c", "d", "e" }) {
            notify(server, QString::fromLatin1(name));
        }
        QCOMPARE(tiles(stack), QStringLiteral("(a), b, c, d, e"));
        // A burst doesn't pile up tiles on their way out.
        for (int i = 0; i < 50; ++i) {
            notify(server, QString::number(i));
            QVERIFY(stack.count() <= 5);
        }
        QCOMPARE(tiles(stack), QStringLiteral("(45), 46, 47, 48, 49"));
    }

    // New ones over a full stack that is leaving.
    void newOnesOverLeavingOnes()
    {
        NotificationServer server;
        NotificationStack stack(&server);
        QAbstractItemModelTester tester(&stack);
        std::vector<uint> old;
        for (const char* name : { "a", "b", "c", "d" }) {
            old.push_back(notify(server, QString::fromLatin1(name)));
        }
        for (const uint id : old) {
            server.dismiss(id);
        }
        QCOMPARE(tiles(stack), QStringLiteral("(a), (b), (c), (d)"));
        for (const char* name : { "e", "f", "g", "h" }) {
            notify(server, QString::fromLatin1(name));
            QVERIFY(stack.count() <= 5);
        }
        QCOMPARE(tiles(stack), QStringLiteral("(d), e, f, g, h"));
    }

    // Sharing starts, or the center opens: nothing stays on screen, not even
    // what was already leaving.
    void atOnce()
    {
        NotificationServer server;
        NotificationStack stack(&server);
        QAbstractItemModelTester tester(&stack);
        const uint a = notify(server, QStringLiteral("a"));
        notify(server, QStringLiteral("b"));
        notify(server, QStringLiteral("c"));
        server.dismiss(a);
        QCOMPARE(tiles(stack), QStringLiteral("(a), b, c"));
        server.setAutomaticDoNotDisturb(true);
        QCOMPARE(stack.count(), 0);
        server.setAutomaticDoNotDisturb(false);

        notify(server, QStringLiteral("d"));
        server.collectPopups();
        QCOMPARE(stack.count(), 0);
        // Only then: the next one moves out again.
        server.dismiss(notify(server, QStringLiteral("e")));
        QCOMPARE(tiles(stack), QStringLiteral("(e)"));
        server.collectPopups();
        QCOMPARE(stack.count(), 0); // already leaving, with nothing else to close
        server.dismiss(notify(server, QStringLiteral("e")));
        server.setAutomaticDoNotDisturb(true);
        QCOMPARE(stack.count(), 0);
        // A critical popup replaced by one that waits in the center.
        const uint critical = server.Notify(QStringLiteral("Power"), 0, QString(), QStringLiteral("f"), QString(), {},
            { { QStringLiteral("urgency"), 2 } }, 0);
        QCOMPARE(tiles(stack), QStringLiteral("f"));
        notify(server, QStringLiteral("g"), critical);
        QCOMPARE(stack.count(), 0);
    }
};

int main(int argc, char** argv)
{
    if (!isolate()) {
        return 1;
    }
    QGuiApplication app(argc, argv);
    QGuiApplication::setApplicationName(QStringLiteral("vela-shell"));
    QGuiApplication::setOrganizationName(QStringLiteral("Vela"));
    NotificationStackTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "notification_stack.moc"
