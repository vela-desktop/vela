// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// What the app of a clicked notification hears on the bus (src/notifications.h):
// the activation token, the action, the closing, in this order, once the
// shell has them; the token goes to that app alone. And what the shell asks
// the compositor for an X11 app (src/notificationactivation.h), also when no
// answer comes. The Wayland side is in
// tests/functional/test_shell_notification_activation.py.

#include "compositorsocket.h"
#include "notificationactivation.h"
#include "notifications.h"

#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusInterface>
#include <QDBusReply>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QLocalServer>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

namespace {

constexpr QLatin1String service("org.freedesktop.Notifications");
constexpr QLatin1String path("/org/freedesktop/Notifications");

// An app on its own connection to the bus.
class App : public QObject {
    Q_OBJECT

public:
    explicit App(const QString& name)
        : m_name(name)
        , bus(QDBusConnection::connectToBus(QDBusConnection::SessionBus, name))
    {
        bus.connect(service, path, service, QStringLiteral("ActivationToken"), this, SLOT(token(uint, QString)));
        bus.connect(service, path, service, QStringLiteral("ActionInvoked"), this, SLOT(action(uint, QString)));
        bus.connect(service, path, service, QStringLiteral("NotificationClosed"), this, SLOT(closed(uint, uint)));
    }
    ~App() override { QDBusConnection::disconnectFromBus(m_name); }

    // The server is in this same thread: a blocking call would never return.
    uint notify(const QString& summary, uint replaces = 0, const QVariantMap& hints = {})
    {
        QDBusMessage call = QDBusMessage::createMethodCall(service, path, service, QStringLiteral("Notify"));
        call << m_name << replaces << QString() << summary << QString()
             << QStringList { QStringLiteral("default"), QStringLiteral("Open") } << hints << 0;
        QDBusPendingCallWatcher reply(bus.asyncCall(call));
        QSignalSpy finished(&reply, &QDBusPendingCallWatcher::finished);
        return finished.wait(5000) ? QDBusPendingReply<uint>(reply).value() : 0;
    }
    void close(uint id)
    {
        QDBusMessage call = QDBusMessage::createMethodCall(service, path, service, QStringLiteral("CloseNotification"));
        call << id;
        QDBusPendingCallWatcher reply(bus.asyncCall(call));
        QSignalSpy finished(&reply, &QDBusPendingCallWatcher::finished);
        QVERIFY(finished.wait(5000));
    }

    QStringList heard;

public slots:
    void token(uint id, const QString& token) { heard << QStringLiteral("token %1 %2").arg(id).arg(token); }
    void action(uint id, const QString& key) { heard << QStringLiteral("action %1 %2").arg(id).arg(key); }
    void closed(uint id, uint reason) { heard << QStringLiteral("closed %1 %2").arg(id).arg(reason); }

private:
    QString m_name;

public:
    QDBusConnection bus;
};

} // namespace

class NotificationActivationTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        if (!QDBusConnection::sessionBus().isConnected()) {
            QSKIP("no session bus");
        }
        // The compositor's socket, never the desktop's own.
        QVERIFY(m_runtime.isValid());
        qputenv("XDG_RUNTIME_DIR", m_runtime.path().toUtf8());
        qputenv("WAYLAND_DISPLAY", "test");
        QVERIFY(compositor::socketPath().startsWith(m_runtime.path()));
    }

    void init()
    {
        m_server = std::make_unique<NotificationServer>();
        m_server->setActivator([this](const QString& sender, QWindow*, int, std::function<void(const QString&)> done) {
            m_sender = sender;
            m_done = std::move(done);
        });
        QVERIFY(m_server->registerService());
        m_app = std::make_unique<App>(QStringLiteral("app"));
        m_other = std::make_unique<App>(QStringLiteral("other"));
        m_sender.clear();
        m_done = nullptr;
    }

    void cleanup()
    {
        m_app.reset();
        m_other.reset();
        QDBusConnection::sessionBus().unregisterService(service);
        QDBusConnection::sessionBus().unregisterObject(path);
        m_server.reset();
    }

    void tokenThenActionThenClosed_data()
    {
        QTest::addColumn<bool>("fromHistory");
        QTest::newRow("popup") << false;
        QTest::newRow("center") << true;
    }
    void tokenThenActionThenClosed()
    {
        QFETCH(bool, fromHistory);
        const uint id = m_app->notify(QStringLiteral("hello"));
        QVERIFY(id != 0);
        if (fromHistory) {
            m_server->collectPopups();
            m_server->invokeFromHistory(id, QStringLiteral("default"));
        } else {
            m_server->invoke(id, QStringLiteral("default"));
        }
        // Gone from the screen at once, the app doesn't know yet.
        QCOMPARE(m_server->count(), 0);
        QCOMPARE(m_server->history()->property("count").toInt(), 0);
        QCOMPARE(m_sender, m_app->bus.baseService());
        QVERIFY(m_done);
        QTest::qWait(50);
        QCOMPARE(m_app->heard, QStringList());

        m_done(QStringLiteral("secret"));
        const QStringList common { QStringLiteral("action %1 default").arg(id), QStringLiteral("closed %1 2").arg(id) };
        QTRY_COMPARE(m_app->heard, QStringList(QStringLiteral("token %1 secret").arg(id)) + common);
        // Another app must not be able to use the token.
        QTRY_COMPARE(m_other->heard, common);
    }

    void noTokenStillRunsTheAction()
    {
        const uint id = m_app->notify(QStringLiteral("hello"));
        m_server->invoke(id, QStringLiteral("default"));
        QVERIFY(m_done);
        m_done({});
        QTRY_COMPARE(m_app->heard,
            QStringList({ QStringLiteral("action %1 default").arg(id), QStringLiteral("closed %1 2").arg(id) }));
    }

    // A second click, or the app closing it meanwhile: one action, one closing.
    void onceWhileItWaits()
    {
        const uint id = m_app->notify(QStringLiteral("hello"));
        m_server->invoke(id, QStringLiteral("default"));
        const auto done = std::exchange(m_done, nullptr);
        QVERIFY(done);
        m_server->invoke(id, QStringLiteral("default"));
        QVERIFY(!m_done);
        m_app->close(id);
        QCOMPARE(m_app->heard, QStringList());
        done({});
        QTRY_COMPARE(m_app->heard.size(), 2);
        QTest::qWait(50);
        QCOMPARE(m_app->heard,
            QStringList({ QStringLiteral("action %1 default").arg(id), QStringLiteral("closed %1 2").arg(id) }));
    }

    // Only the connection that owns a notification may replace or close it:
    // another bus client cannot hijack its sender, activation token, or shell
    // action.
    void otherClientCannotHijackReplacement()
    {
        // Popup replacement by another client allocates a new id and leaves
        // the original notification and its sender untouched.
        const uint id = m_app->notify(QStringLiteral("hello"));
        QVERIFY(id != 0);
        const uint otherPopup = m_other->notify(QStringLiteral("hijack"), id);
        QVERIFY(otherPopup != 0);
        QVERIFY(otherPopup != id);
        QCOMPARE(m_server->count(), 2);
        QCOMPARE(
            m_server->data(m_server->index(0), NotificationServer::SummaryRole).toString(), QStringLiteral("hello"));

        // The owner can still replace its own popup in place.
        QCOMPARE(m_app->notify(QStringLiteral("updated"), id), id);
        QCOMPARE(m_server->count(), 2);
        QCOMPARE(
            m_server->data(m_server->index(0), NotificationServer::SummaryRole).toString(), QStringLiteral("updated"));

        // Another client cannot close the owner's popup.
        m_other->close(id);
        QCOMPARE(m_server->count(), 2);

        // Move both into the notification center and check history ownership.
        m_server->collectPopups();
        const uint otherHistory = m_other->notify(QStringLiteral("hijack center"), id);
        QVERIFY(otherHistory != 0);
        QVERIFY(otherHistory != id);
        QCOMPARE(m_app->notify(QStringLiteral("in the center"), id), id);
        m_other->close(id);
        m_server->invokeFromHistory(id, QStringLiteral("default"));
        QCOMPARE(m_sender, m_app->bus.baseService());
        QVERIFY(m_done);
        m_done({});
        m_sender.clear();
        m_done = nullptr;

        // The owner can close its own popup and history notifications over D-Bus.
        const uint ownedPopup = m_app->notify(QStringLiteral("close popup"));
        m_app->heard.clear();
        m_app->close(ownedPopup);
        QTRY_COMPARE(m_app->heard, QStringList { QStringLiteral("closed %1 3").arg(ownedPopup) });
        const uint ownedHistory = m_app->notify(QStringLiteral("close history"));
        m_server->collectPopups();
        m_app->heard.clear();
        m_app->close(ownedHistory);
        QTRY_COMPARE(m_app->heard, QStringList { QStringLiteral("closed %1 3").arg(ownedHistory) });

        // A bus client cannot replace or close the shell's own notification.
        const uint ownId = m_server->Notify(QStringLiteral("Vela"), 0, QString(), QStringLiteral("own"), QString(),
            { QStringLiteral("default"), QStringLiteral("Open") }, {}, 0);
        const uint spoofedOwn = m_other->notify(QStringLiteral("hijack own"), ownId);
        QVERIFY(spoofedOwn != 0);
        QVERIFY(spoofedOwn != ownId);
        m_other->close(ownId);
        QSignalSpy action(m_server.get(), &NotificationServer::ActionInvoked);
        m_server->invoke(ownId, QStringLiteral("default"));
        QVERIFY(!m_done);
        QCOMPARE(action.count(), 1);
    }

    // The shell's own notifications have nobody to wait for.
    void theShellsOwn()
    {
        const uint id = m_server->Notify(QStringLiteral("Vela"), 0, QString(), QStringLiteral("own"), QString(),
            { QStringLiteral("default"), QStringLiteral("Open") }, {}, 0);
        QSignalSpy action(m_server.get(), &NotificationServer::ActionInvoked);
        m_server->invoke(id, QStringLiteral("default"));
        QVERIFY(!m_done);
        QCOMPARE(action.count(), 1);
    }

    void theServerGoesFirst()
    {
        const uint id = m_app->notify(QStringLiteral("hello"));
        m_server->invoke(id, QStringLiteral("default"));
        QDBusConnection::sessionBus().unregisterObject(path);
        m_server.reset();
        m_done(QStringLiteral("late")); // nothing to do, nothing to crash
    }

    void theCompositorAnswersFirst()
    {
        QLocalServer compositor;
        QVERIFY(compositor.listen(compositor::socketPath()));
        NotificationActivation activation;
        int told = 0;
        activation.prepare(m_app->bus.baseService(), nullptr, -1, [&](const QString& token) {
            QVERIFY(token.isEmpty()); // no Wayland here
            ++told;
        });
        QTRY_VERIFY(compositor.hasPendingConnections());
        QLocalSocket* socket = compositor.nextPendingConnection();
        QTRY_VERIFY(socket->canReadLine());
        QCOMPARE(
            socket->readLine(), "allow-activation " + QByteArray::number(QCoreApplication::applicationPid()) + '\n');
        QCOMPARE(told, 0); // the app's request would come too early
        socket->write("ok\n");
        QTRY_COMPARE(told, 1);
        QTest::qWait(NotificationActivation::timeoutMs + 100);
        QCOMPARE(told, 1);
    }

    void noAnswer_data()
    {
        QTest::addColumn<bool>("listening");
        QTest::addColumn<QString>("sender");
        QTest::newRow("silent compositor") << true << QString();
        QTest::newRow("no compositor") << false << QString();
        QTest::newRow("sender gone") << true << QStringLiteral(":1.99999");
    }
    void noAnswer()
    {
        QFETCH(bool, listening);
        QFETCH(QString, sender);
        QLocalServer compositor;
        QVERIFY(!listening || compositor.listen(compositor::socketPath()));
        NotificationActivation activation;
        int told = 0;
        QElapsedTimer clock;
        clock.start();
        const bool silent = listening && sender.isEmpty();
        activation.prepare(
            sender.isEmpty() ? m_app->bus.baseService() : sender, nullptr, -1, [&](const QString&) { ++told; });
        QTRY_COMPARE(told, 1);
        QCOMPARE(clock.elapsed() >= NotificationActivation::timeoutMs, silent); // only silence takes the whole time
        QTest::qWait(NotificationActivation::timeoutMs + 100);
        QCOMPARE(told, 1);
    }

    void theShellQuitsMeanwhile()
    {
        int told = 0;
        {
            NotificationActivation activation;
            activation.prepare(m_app->bus.baseService(), nullptr, -1, [&](const QString&) { ++told; });
        }
        QTest::qWait(50);
        QCOMPARE(told, 0);
    }

private:
    QTemporaryDir m_runtime;
    std::unique_ptr<NotificationServer> m_server;
    std::unique_ptr<App> m_app;
    std::unique_ptr<App> m_other;
    QString m_sender;
    std::function<void(const QString&)> m_done;
};

QTEST_MAIN(NotificationActivationTest)
#include "notification_activation.moc"
