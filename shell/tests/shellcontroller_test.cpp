// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "shellcontroller.h"
#include "../../common/tests/privatehome.h"

#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusReply>
#include <QDBusVirtualObject>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QLocalSocket>
#include <QLockFile>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QTest>
#include <QTemporaryDir>
#include <QScreen>

// Keeps what it is asked, and describes itself to nobody.
class FakeLogind : public QDBusVirtualObject {
public:
    QString introspect(const QString&) const override { return {}; }
    bool handleMessage(const QDBusMessage& message, const QDBusConnection& bus) override
    {
        calls.append(message);
        bus.send(message.createReply());
        return true;
    }
    QList<QDBusMessage> calls;
};

class ShellControllerTest : public QObject {
    Q_OBJECT
private slots:
    void orbitStartPins()
    {
        const QString shared = QStringLiteral("start/pinned");
        const QString orbit = QStringLiteral("start/orbitPinned");
        const QString browser = QStringLiteral("firefox.desktop");
        const QString editor = QStringLiteral("editor.desktop");
        const QString missing = QStringLiteral("missing.desktop");
        const QStringList original { browser, missing };
        QSettings().setValue(shared, original);
        ShellController shell;
        QCOMPARE(shell.startPins(), original);
        shell.unpinFromStart(browser);
        shell.pinToStart(editor);
        const QStringList otherPins { missing, editor };
        QCOMPARE(shell.startPins(), otherPins);

        // Even before its first use Orbit has its own defaults.
        QSignalSpy changed(&shell, &ShellController::startPinsChanged);
        shell.setOrbitStart(true);
        QCOMPARE(changed.count(), 1);
        QVERIFY(shell.startPins().contains(browser));
        QVERIFY(!shell.startPins().contains(editor));
        QVERIFY(!shell.startPins().contains(missing));
        shell.setOrbitStart(true);
        QCOMPARE(changed.count(), 1);
        QVERIFY(!QSettings().contains(orbit));

        shell.pinToStart(browser);
        shell.unpinFromStart(missing);
        QVERIFY(!QSettings().contains(orbit));
        QCOMPARE(changed.count(), 1);
        QLockFile busy(QSettings().fileName() + QStringLiteral(".lock"));
        QVERIFY(busy.tryLock());
        shell.pinToStart(editor);
        QVERIFY(!shell.moveStartPin(editor, browser));
        QCOMPARE(changed.count(), 1);
        QVERIFY(!shell.startPins().contains(editor));
        busy.unlock();
        QVERIFY(!QSettings().contains(orbit));

        QVERIFY(shell.moveStartPin(editor, browser));
        QCOMPARE(shell.startPins().constFirst(), editor);
        shell.moveStartPinToFront(browser);
        QCOMPARE(shell.startPins().constFirst(), browser);
        shell.unpinFromStart(editor);
        const QStringList orbitPins = shell.startPins();
        QVERIFY(!orbitPins.contains(editor));
        QCOMPARE(QSettings().value(orbit).toStringList(), orbitPins);
        QCOMPARE(QSettings().value(shared).toStringList(), otherPins);
        shell.setOrbitStart(false);
        QCOMPARE(shell.startPins(), otherPins);
        shell.moveStartPin(editor, missing);
        shell.setOrbitStart(true);
        QCOMPARE(shell.startPins(), orbitPins);

        // Removing the final pin must survive a restart and a style change.
        for (const QString& id : orbitPins) {
            shell.unpinFromStart(id);
        }
        ShellController restarted;
        QCOMPARE(restarted.startPins(), (QStringList { editor, missing }));
        restarted.setOrbitStart(true);
        QVERIFY(restarted.startPins().isEmpty());
        restarted.pinToStart(browser);
        restarted.setOrbitStart(false);
        QCOMPARE(restarted.startPins(), (QStringList { editor, missing }));
        // Another session edited this list since it was loaded.
        QSettings().setValue(shared, QStringList { editor, browser });
        restarted.unpinFromStart(editor);
        QCOMPARE(restarted.startPins(), QStringList { browser });
        restarted.setOrbitStart(true);
        QCOMPARE(restarted.startPins(), QStringList { browser });
    }

    void inheritedStartPins()
    {
        const auto key = QStringLiteral("start/orbitPinned");
        QSettings().remove(key);
        QSettings defaults(QSettings::UserScope, QStringLiteral("Vela"));
        const auto restore = qScopeGuard([&] {
            defaults.remove(key);
            QSettings().remove(key);
        });
        const QString editor = QStringLiteral("editor.desktop");
        const QString browser = QStringLiteral("browser.desktop");
        defaults.setValue(key, QStringList { editor, browser });
        defaults.sync();
        ShellController shell;
        shell.setOrbitStart(true);
        QCOMPARE(shell.startPins(), (QStringList { editor, browser }));
        shell.unpinFromStart(editor);
        QCOMPARE(shell.startPins(), QStringList { browser });
        shell.unpinFromStart(browser);
        QVERIFY(QSettings().value(key).toStringList().isEmpty());
    }

    // Restart and Shut down reach logind, and the shell doesn't wait for it.
    void restartAndShutDown()
    {
        if (qgetenv("VELA_TEST_PRIVATE_BUS") != "1") {
            QSKIP("needs a private bus");
        }
        const QString service = QStringLiteral("org.freedesktop.login1");
        const QString address = qEnvironmentVariable("DBUS_SESSION_BUS_ADDRESS");
        qputenv("DBUS_SYSTEM_BUS_ADDRESS", address.toUtf8());
        FakeLogind logind;
        QDBusConnection bus = QDBusConnection::connectToBus(address, QStringLiteral("logind"));
        QVERIFY(bus.registerVirtualObject(QStringLiteral("/org/freedesktop/login1"), &logind));
        QVERIFY(bus.registerService(service));
        // Never the computer's own.
        const QDBusReply<QString> owner = QDBusConnection::systemBus().interface()->serviceOwner(service);
        QCOMPARE(owner.value(), bus.baseService());

        ShellController shell;
        QElapsedTimer waited;
        waited.start();
        shell.reboot();
        shell.powerOff();
        QVERIFY2(waited.elapsed() < 1000, "the shell waited for logind");
        QTRY_COMPARE(logind.calls.size(), 2);
        QCOMPARE(logind.calls.at(0).member(), QStringLiteral("Reboot"));
        QCOMPARE(logind.calls.at(1).member(), QStringLiteral("PowerOff"));
        for (const QDBusMessage& call : std::as_const(logind.calls)) {
            QCOMPARE(call.interface(), QStringLiteral("org.freedesktop.login1.Manager"));
            QCOMPARE(call.arguments(), QVariantList { true }); // polkit may ask
        }
        QDBusConnection::disconnectFromBus(QStringLiteral("logind"));
    }

    void activeOutputSnapshot()
    {
        QTemporaryDir runtime;
        QVERIFY(runtime.isValid());
        qputenv("XDG_RUNTIME_DIR", runtime.path().toUtf8());
        qputenv("WAYLAND_DISPLAY", "shell-controller-test");
        ShellController shell;
        QVERIFY(shell.listen());
        QSignalSpy changes(&shell, &ShellController::activeScreenChanged);
        QStringList seen;
        connect(&shell, &ShellController::volumeKeyPressed, this,
            [&](const QString&) { seen.append(shell.activeScreen()); });
        const auto send = [&](const QByteArray& message) {
            QLocalSocket socket;
            socket.connectToServer(ShellController::socketPath());
            QVERIFY(socket.waitForConnected(1000));
            QCOMPARE(socket.write(message), message.size());
            if (socket.bytesToWrite() > 0) {
                QVERIFY(socket.waitForBytesWritten(1000));
            }
            socket.disconnectFromServer();
        };

        QSignalSpy shortcuts(&shell, &ShellController::newShortcutRequested);
        send("new-shortcut {\"paths\":[\"/chosen\"],\"screen\":\"DP-2\",\"directoryId\":\"0:5:123\"}\n");
        QTRY_COMPARE(shortcuts.size(), 1);
        QCOMPARE(shortcuts.first().at(0).toString(), "/chosen");
        QCOMPARE(shortcuts.first().at(1).toString(), "DP-2");
        QCOMPARE(shortcuts.first().at(2).toString(), "0:5:123");
        send("new-shortcut [\"/first\"]\n");
        QTRY_COMPARE(shortcuts.size(), 2);
        QCOMPARE(shortcuts.last().at(0).toString(), "/first");
        QVERIFY(shortcuts.last().at(2).toString().isEmpty());

        QCOMPARE(shell.panelScreen(), shell.primaryScreen());
        send("active-output DP-2\tvolume up\n");
        QTRY_COMPARE(seen.size(), 1);
        QCOMPARE(seen.last(), QStringLiteral("DP-2"));
        QCOMPARE(changes.size(), 1);
        // The compositor can announce an output before Qt sees it, or one
        // that was just removed. A stale name must not prevent placement.
        QCOMPARE(shell.panelScreen(), shell.primaryScreen());
        send("active-output DP-2\tvolume down\n");
        QTRY_COMPARE(seen.size(), 2);
        QCOMPARE(changes.size(), 1);
        send("active-output DP-1\tvolume up\n");
        QTRY_COMPARE(seen.size(), 3);
        QCOMPARE(seen.last(), QStringLiteral("DP-1"));
        QCOMPARE(changes.size(), 2);
        send("active-output \tvolume up\n");
        QTRY_COMPARE(seen.size(), 4);
        QVERIFY(seen.last().isEmpty());
        QCOMPARE(changes.size(), 3);
        QCOMPARE(shell.panelScreen(), shell.primaryScreen());
        // An incomplete frame from one connection must not affect another.
        QLocalSocket partial;
        partial.connectToServer(ShellController::socketPath());
        QVERIFY(partial.waitForConnected(1000));
        const QByteArray firstHalf("active-output DP-2");
        QCOMPARE(partial.write(firstHalf), firstHalf.size());
        if (partial.bytesToWrite() > 0) {
            QVERIFY(partial.waitForBytesWritten(1000));
        }
        send("active-output DP-1\tvolume up\n");
        QTRY_COMPARE(seen.size(), 5);
        QCOMPARE(seen.last(), QStringLiteral("DP-1"));
        const QByteArray secondHalf("\tvolume down\n");
        QCOMPARE(partial.write(secondHalf), secondHalf.size());
        if (partial.bytesToWrite() > 0) {
            QVERIFY(partial.waitForBytesWritten(1000));
        }
        QTRY_COMPARE(seen.size(), 6);
        QCOMPARE(seen.last(), QStringLiteral("DP-2"));
        partial.disconnectFromServer();
        send("active-output DP-1\tvolume up"); // no newline: discard
        send("active-output DP-1\n"); // no command: discard
        send("active-output \tvolume up\n");
        QTRY_COMPARE(seen.size(), 7);
        QVERIFY(seen.last().isEmpty());
        const QString connected = shell.primaryScreen();
        if (!connected.isEmpty()) {
            send("active-output " + connected.toUtf8() + "\tvolume up\n");
            QTRY_COMPARE(seen.size(), 8);
            QCOMPARE(shell.panelScreen(), connected);
        }
    }
};

int main(int argc, char** argv)
{
    if (!vela::test::isolate()) {
        return 1;
    }
    QGuiApplication app(argc, argv);
    QGuiApplication::setApplicationName(QStringLiteral("vela-shell"));
    QGuiApplication::setOrganizationName(QStringLiteral("Vela"));
    ShellControllerTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "shellcontroller_test.moc"
