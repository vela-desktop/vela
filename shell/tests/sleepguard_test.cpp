// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Lock before sleep (sleepguard.h, docs/start-menu.md §7.1) against a fake
// logind on a private bus (dbus-run-session) and a fake compositor socket:
// abilities asked asynchronously, the delay inhibitor released when the
// compositor confirms the desktop hidden, at the limit without an answer,
// and taken again on waking; Sleep and Hibernate, and a refusal.
//
//   ctest --test-dir build -R sleepguard

#include "sleepguard.h"

#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusServiceWatcher>
#include <QDBusUnixFileDescriptor>
#include <QDBusVariant>
#include <QLocalServer>
#include <QLocalSocket>
#include <QPointer>
#include <QSignalSpy>
#include <QSocketNotifier>
#include <QTemporaryDir>
#include <QTest>

#include <fcntl.h>
#include <unistd.h>

namespace {

constexpr QLatin1StringView service("org.freedesktop.login1");
constexpr QLatin1StringView path("/org/freedesktop/login1");

} // namespace

// What SleepGuard asks of logind, and the inhibitor's other end: closed by
// the client means released.
class FakeLogind : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.login1.Manager")
    Q_PROPERTY(qulonglong InhibitDelayMaxUSec READ inhibitDelayMaxUSec CONSTANT)

public:
    QString canSuspend = QStringLiteral("yes");
    QString canHibernate = QStringLiteral("no");
    QString refuse; // a method that answers with an error
    QStringList calls;
    qulonglong delayUSec = 1000000;
    int inhibitors = 0;
    int released = 0;

    qulonglong inhibitDelayMaxUSec() const { return delayUSec; }

public slots:
    QString CanSuspend() { return canSuspend; }
    QString CanHibernate() { return canHibernate; }
    QDBusUnixFileDescriptor Inhibit(
        const QString& what, const QString&, const QString&, const QString& mode, const QDBusMessage& message)
    {
        calls.append(QStringLiteral("Inhibit %1 %2").arg(what, mode));
        int fds[2];
        if (pipe2(fds, O_CLOEXEC) != 0) {
            return {};
        }
        ++inhibitors;
        // Our end becomes readable (end of file) when theirs is closed.
        auto* notifier = new QSocketNotifier(fds[0], QSocketNotifier::Read, this);
        connect(notifier, &QSocketNotifier::activated, this, [this, notifier, fd = fds[0]] {
            notifier->setEnabled(false);
            ::close(fd);
            --inhibitors;
            ++released;
            notifier->deleteLater();
        });
        QDBusUnixFileDescriptor theirs(fds[1]);
        ::close(fds[1]);
        Q_UNUSED(message);
        return theirs;
    }
    void Suspend(bool interactive, const QDBusMessage& message)
    {
        answer(QStringLiteral("Suspend"), interactive, message);
    }
    void Hibernate(bool interactive, const QDBusMessage& message)
    {
        answer(QStringLiteral("Hibernate"), interactive, message);
    }

signals:
    void PrepareForSleep(bool start);

private:
    void answer(const QString& method, bool interactive, const QDBusMessage& message)
    {
        calls.append(method + (interactive ? QStringLiteral(" interactive") : QString()));
        if (refuse == method) {
            message.setDelayedReply(true);
            QDBusConnection::sessionBus().send(message.createErrorReply(
                QStringLiteral("org.freedesktop.DBus.Error.AccessDenied"), QStringLiteral("Not authorized")));
        }
    }
};

// The compositor's command socket: "watch lock" gets the lock's state, and
// every change; "lock-state" the state now, as an answer, unless held back.
class FakeCompositor : public QObject {
    Q_OBJECT

public:
    explicit FakeCompositor(const QString& path)
    {
        QLocalServer::removeServer(path);
        server.listen(path);
        connect(&server, &QLocalServer::newConnection, this, [this] {
            while (QLocalSocket* socket = server.nextPendingConnection()) {
                connect(socket, &QLocalSocket::readyRead, this, [this, socket] {
                    const QByteArray text = socket->readAll();
                    received += text;
                    if (text.contains("watch lock")) {
                        watcher = socket;
                        send(false);
                    }
                    if (text.contains("lock-state")) {
                        ++asked;
                        if (answering) {
                            answer();
                        }
                    }
                });
            }
        });
    }
    static QByteArray line(bool hidden)
    {
        return hidden ? "{\"locked\":true,\"hidden\":true}" : "{\"locked\":false,\"hidden\":false}";
    }
    void send(bool hidden)
    {
        this->hidden = hidden;
        write(line(hidden) + '\n');
    }
    void answer() { write("{\"answer\":\"lock\",\"state\":" + line(hidden) + "}\n"); }
    void write(const QByteArray& text)
    {
        if (watcher) {
            watcher->write(text);
            watcher->flush();
        }
    }

    QLocalServer server;
    QPointer<QLocalSocket> watcher;
    bool hidden = false;
    bool answering = true;
    int asked = 0;
    QByteArray received;
};

class SleepGuardTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        if (!qEnvironmentVariableIsSet("VELA_TEST_PRIVATE_BUS")) {
            QSKIP("needs a private bus (dbus-run-session)");
        }
        qunsetenv("VELA_LOCAL_POWER");
        qunsetenv("VELA_NESTED");
        qunsetenv("WLR_BACKENDS");
        QVERIFY(QDBusConnection::sessionBus().isConnected());
        QVERIFY(QDBusConnection::sessionBus().registerObject(path, &logind,
            QDBusConnection::ExportAllSlots | QDBusConnection::ExportAllSignals
                | QDBusConnection::ExportAllProperties));
        QVERIFY(QDBusConnection::sessionBus().registerService(service));
        socketPath = dir.filePath(QStringLiteral("vela.sock"));
    }

    void init()
    {
        logind.calls.clear();
        logind.refuse.clear();
        logind.canSuspend = QStringLiteral("yes");
        logind.canHibernate = QStringLiteral("no");
    }

    void serviceWatcherFollowsTheGuard()
    {
        FakeCompositor compositor(socketPath);
        QPointer<QDBusServiceWatcher> watcher;
        {
            SleepGuard guard(QDBusConnection::sessionBus(), {}, socketPath);
            guard.start();
            watcher = guard.findChild<QDBusServiceWatcher*>();
            QVERIFY(watcher);
        }
        QVERIFY(!watcher);
    }

    void abilitiesAreAskedWithoutBlocking()
    {
        FakeCompositor compositor(socketPath);
        SleepGuard guard(QDBusConnection::sessionBus(), {}, socketPath);
        QSignalSpy changed(&guard, &SleepGuard::abilitiesChanged);
        guard.start();
        QVERIFY(!guard.canSuspend()); // not known yet: nothing waited for
        QTRY_VERIFY(guard.canSuspend());
        QVERIFY(!guard.canHibernate());
        logind.canHibernate = QStringLiteral("challenge"); // polkit will ask: still offered
        guard.refresh();
        QTRY_VERIFY(guard.canHibernate());
        logind.canSuspend = QStringLiteral("na");
        guard.refresh();
        QTRY_VERIFY(!guard.canSuspend());
        QVERIFY(changed.count() >= 3);
        QTRY_COMPARE(guard.delayLimitMs(), 1000 - 250); // InhibitDelayMaxUSec, less the margin
    }

    // The delay is let go only once the compositor says the desktop is
    // hidden, and taken again on waking.
    void delayHeldUntilTheLockIsConfirmed()
    {
        FakeCompositor compositor(socketPath);
        int locks = 0;
        SleepGuard guard(QDBusConnection::sessionBus(), [&locks] { ++locks; }, socketPath);
        QSignalSpy released(&guard, &SleepGuard::delayReleased);
        guard.start();
        QTRY_VERIFY(guard.holdingDelay());
        QTRY_VERIFY(compositor.watcher);
        QVERIFY(logind.calls.contains(QStringLiteral("Inhibit sleep delay")));
        const int before = logind.released;

        emit logind.PrepareForSleep(true);
        QTRY_COMPARE(compositor.asked, 1);
        QVERIFY(compositor.received.contains("watch lock\nlock\nlock-state\n"));
        QCOMPARE(locks, 0); // no separate fire-and-forget connection
        QTest::qWait(100);
        QVERIFY(guard.holdingDelay()); // not confirmed yet: logind waits
        compositor.send(true);
        QTRY_COMPARE(released.count(), 1);
        QCOMPARE(released.at(0).at(0).toBool(), true);
        QVERIFY(!guard.holdingDelay());
        QTRY_COMPARE(logind.released, before + 1);

        emit logind.PrepareForSleep(false); // woken up
        QTRY_VERIFY(guard.holdingDelay());
    }

    // No answer from the compositor: let go at logind's limit anyway.
    void delayReleasedAtTheLimit()
    {
        FakeCompositor compositor(socketPath);
        SleepGuard guard(QDBusConnection::sessionBus(), [] {}, socketPath);
        QSignalSpy released(&guard, &SleepGuard::delayReleased);
        guard.start();
        QTRY_VERIFY(guard.holdingDelay());
        QTRY_COMPARE(guard.delayLimitMs(), 750);
        emit logind.PrepareForSleep(true);
        QTest::qWait(400);
        QCOMPARE(released.count(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(released.count(), 1, 2000);
        QCOMPARE(released.at(0).at(0).toBool(), false);
        emit logind.PrepareForSleep(false);
        QTRY_VERIFY(guard.holdingDelay());
    }

    // Already locked (Super+L before closing the lid): let go at once.
    void alreadyHidden()
    {
        FakeCompositor compositor(socketPath);
        SleepGuard guard(QDBusConnection::sessionBus(), [] {}, socketPath);
        QSignalSpy released(&guard, &SleepGuard::delayReleased);
        guard.start();
        QTRY_VERIFY(guard.holdingDelay());
        QTRY_VERIFY(compositor.watcher);
        compositor.send(true);
        QTRY_VERIFY(guard.desktopHidden());
        emit logind.PrepareForSleep(true);
        QTRY_COMPARE(released.count(), 1);
        QCOMPARE(released.at(0).at(0).toBool(), true);
        emit logind.PrepareForSleep(false);
    }

    // What the guard last heard (hidden, from an earlier lock) may be older
    // than an unlock still on its way: it asks again, and nothing before the
    // answer lets go.
    void staleHiddenDoesNotLetGo()
    {
        FakeCompositor compositor(socketPath);
        compositor.answering = false;
        SleepGuard guard(QDBusConnection::sessionBus(), [] {}, socketPath);
        QSignalSpy released(&guard, &SleepGuard::delayReleased);
        guard.start();
        QTRY_VERIFY(guard.holdingDelay());
        QTRY_VERIFY(compositor.watcher);
        compositor.send(true); // the earlier lock
        QTRY_VERIFY(guard.desktopHidden());
        compositor.hidden = false; // unlocked since, not yet heard

        emit logind.PrepareForSleep(true);
        QTRY_COMPARE(compositor.asked, 1);
        compositor.write(FakeCompositor::line(true) + '\n'); // a line from before the question
        QTest::qWait(100);
        QCOMPARE(released.count(), 0);
        compositor.answer(); // unlocked
        QTest::qWait(100);
        QCOMPARE(released.count(), 0);
        compositor.send(true); // the new lock, hidden
        QTRY_COMPARE(released.count(), 1);
        QCOMPARE(released.at(0).at(0).toBool(), true);
        emit logind.PrepareForSleep(false);
    }

    // Hidden, and an unlock right behind it: read together, the unlock wins.
    void hiddenThenUnlockedDoesNotLetGo()
    {
        FakeCompositor compositor(socketPath);
        compositor.answering = false;
        SleepGuard guard(QDBusConnection::sessionBus(), [] {}, socketPath);
        QSignalSpy released(&guard, &SleepGuard::delayReleased);
        guard.start();
        QTRY_VERIFY(guard.holdingDelay());
        QTRY_VERIFY(compositor.watcher);
        emit logind.PrepareForSleep(true);
        QTRY_COMPARE(compositor.asked, 1);
        compositor.write("{\"answer\":\"lock\",\"state\":" + FakeCompositor::line(true) + "}\n"
            + FakeCompositor::line(false) + '\n');
        QTest::qWait(100);
        QCOMPARE(released.count(), 0);
        QVERIFY(guard.holdingDelay());
        compositor.send(true);
        QTRY_COMPARE(released.count(), 1);
        emit logind.PrepareForSleep(false);
    }

    // CrashNotices waits for this: unknown until the compositor says, and
    // unknown again when the connection goes.
    void unlockedOnlyWhenTheCompositorSaysSo()
    {
        SleepGuard guard(QDBusConnection::sessionBus(), [] {}, socketPath);
        QSignalSpy changed(&guard, &SleepGuard::unlockedChanged);
        {
            FakeCompositor compositor(socketPath);
            guard.start();
            QVERIFY(!guard.unlocked());
            QTRY_VERIFY(guard.unlocked()); // "watch lock": unlocked
            compositor.send(true);
            QTRY_VERIFY(!guard.unlocked());
            compositor.write("{\"hidden\":false}\n"); // no "locked": not an unlock
            QTest::qWait(100);
            QVERIFY(!guard.unlocked());
            compositor.send(false);
            QTRY_VERIFY(guard.unlocked());
        }
        QTRY_VERIFY(!guard.unlocked()); // the compositor went away
        QCOMPARE(changed.count(), 4);
    }

    void sleepHibernateAndRefusals()
    {
        FakeCompositor compositor(socketPath);
        SleepGuard guard(QDBusConnection::sessionBus(), [] {}, socketPath);
        QSignalSpy failed(&guard, &SleepGuard::failed);
        guard.suspend();
        QTRY_VERIFY(logind.calls.contains(QStringLiteral("Suspend interactive")));
        logind.refuse = QStringLiteral("Hibernate");
        guard.hibernate();
        QTRY_COMPARE(failed.count(), 1);
        QCOMPARE(failed.at(0).at(0).toString(), QStringLiteral("hibernate"));
        QCOMPARE(failed.at(0).at(1).toString(), QStringLiteral("Not authorized"));
        QVERIFY(logind.calls.contains(QStringLiteral("Hibernate interactive")));
    }

    void handoverRequiresAConfirmedGuardAndOrderedConnection()
    {
        FakeCompositor compositor(socketPath);
        SleepGuard guard(QDBusConnection::sessionBus(), {}, socketPath);
        connect(&guard, &SleepGuard::controlConnected, &guard, [&guard] {
            QVERIFY(guard.sendCommand("power-control 1"));
            QVERIFY(guard.sendCommand("watch power"));
        });
        QSignalSpy handovers(&guard, &SleepGuard::handoverChanged);
        QSignalSpy messages(&guard, &SleepGuard::controlMessage);
        guard.start();
        QTRY_VERIFY(guard.holdingDelay());
        QTRY_VERIFY(compositor.received.startsWith("power-control 1\nwatch power\nwatch lock\n"));
        QVERIFY(!guard.handedOver()); // older compositor, no confirmation
        compositor.write("{\"power\":1,\"guard\":true}\n");
        QTRY_COMPARE(messages.count(), 1);
        QVERIFY(guard.unlocked());
        guard.setCompositorGuard(true);
        QVERIFY(guard.handedOver());
        QVERIFY(!guard.holdingDelay());
        emit logind.PrepareForSleep(true);
        emit logind.PrepareForSleep(false);
        QTest::qWait(100);
        QCOMPARE(compositor.asked, 0);
        QVERIFY(!guard.holdingDelay());
        compositor.watcher->disconnectFromServer();
        QTRY_VERIFY(!guard.handedOver());
        QTRY_VERIFY(guard.holdingDelay());
        QCOMPARE(handovers.count(), 2);
    }

    void guestDoesNotInhibitOrLockTheHost()
    {
        FakeCompositor compositor(socketPath);
        SleepGuard guard(QDBusConnection::sessionBus(), {}, socketPath);
        const auto previous = qgetenv("VELA_NESTED");
        qputenv("VELA_NESTED", "1");
        guard.start();
        if (previous.isNull())
            qunsetenv("VELA_NESTED");
        else
            qputenv("VELA_NESTED", previous);
        QTRY_VERIFY(compositor.watcher && guard.canSuspend());
        guard.setCompositorGuard(false);
        emit logind.PrepareForSleep(true);
        QTest::qWait(100);
        QCOMPARE(compositor.asked, 0);
        QVERIFY(!guard.holdingDelay());
        QVERIFY(!logind.calls.contains(QStringLiteral("Inhibit sleep delay")));
    }

    void handoverDuringSleepWaitsForResume()
    {
        FakeCompositor compositor(socketPath);
        SleepGuard guard(QDBusConnection::sessionBus(), {}, socketPath);
        guard.start();
        QTRY_VERIFY(guard.holdingDelay() && compositor.watcher);
        emit logind.PrepareForSleep(true);
        QTRY_COMPARE(compositor.asked, 1);
        guard.setCompositorGuard(true);
        QVERIFY(!guard.handedOver());
        QVERIFY(guard.holdingDelay());
        compositor.send(true);
        QTRY_VERIFY(!guard.holdingDelay());
        QVERIFY(!guard.handedOver());
        emit logind.PrepareForSleep(false);
        QTRY_VERIFY(guard.handedOver());
        QVERIFY(!guard.holdingDelay());
    }

    void losingTheCompositorDuringSleepDoesNotReplayLock()
    {
        FakeCompositor compositor(socketPath);
        SleepGuard guard(QDBusConnection::sessionBus(), {}, socketPath);
        guard.start();
        QTRY_VERIFY(guard.holdingDelay() && compositor.watcher);
        guard.setCompositorGuard(true);
        emit logind.PrepareForSleep(true);
        QTest::qWait(100);
        guard.setCompositorGuard(false);
        QTest::qWait(100);
        QVERIFY(!guard.holdingDelay());
        QCOMPARE(compositor.asked, 0);
        emit logind.PrepareForSleep(false);
        QTRY_VERIFY(guard.holdingDelay());
        QCOMPARE(compositor.asked, 0);
    }

private:
    FakeLogind logind;
    QTemporaryDir dir;
    QString socketPath;
};

QTEST_GUILESS_MAIN(SleepGuardTest)
#include "sleepguard_test.moc"
