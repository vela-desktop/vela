// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Who shares the screen, as the shell names it (src/screensharing.h,
// docs/screen-sharing.md §5, §6): the compositor's `watch capture` lines to
// apps and what they capture, the portal's apps from PipeWire, the second of
// grace, and a fake compositor that restarts.

#include "screensharing.h"

#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <memory>

using namespace Qt::StringLiterals;

namespace {

QJsonObject output(const QString& name, const QString& make = {}, const QString& model = {},
    const QString& description = {})
{
    return { { u"type"_s, u"output"_s }, { u"name"_s, name }, { u"make"_s, make }, { u"model"_s, model },
        { u"description"_s, description } };
}

QJsonObject window(const QString& appId, const QString& title = u"Title"_s)
{
    return { { u"type"_s, u"window"_s }, { u"id"_s, u"w1"_s }, { u"app_id"_s, appId }, { u"title"_s, title } };
}

QJsonObject client(const QString& binary, const QJsonArray& targets, const QString& appId = {},
    const QString& windowId = {}, bool portal = false)
{
    return { { u"pid"_s, 42 }, { u"binary"_s, binary }, { u"app_id"_s, appId }, { u"window"_s, windowId },
        { u"portal"_s, portal }, { u"targets"_s, targets } };
}

QJsonObject state(const QJsonArray& clients)
{
    return { { u"clients"_s, clients } };
}

QByteArray line(const QJsonObject& object)
{
    return QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
}

// Start's names: OBS and Konsole are installed, wf-recorder isn't.
ScreenSharing::App resolve(const QStringList& candidates)
{
    for (const QString& c : candidates) {
        if (c == QLatin1String("com.obsproject.Studio") || c == QLatin1String("obs")) {
            return { u"com.obsproject.Studio.desktop"_s, u"OBS Studio"_s, u"com.obsproject.Studio"_s };
        }
        if (c == QLatin1String("org.kde.konsole")) {
            return { u"org.kde.konsole.desktop"_s, u"Konsole"_s, u"utilities-terminal"_s };
        }
    }
    return {};
}

QVariantMap firefox()
{
    return { { u"name"_s, u"Firefox"_s }, { u"icon"_s, u"firefox"_s }, { u"desktopId"_s, u"firefox.desktop"_s } };
}

QVariantMap user(const QVariantList& users, int index)
{
    return users.value(index).toMap();
}

} // namespace

class ScreenSharingTest : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void namesAnAppByItsWindowOrBinary()
    {
        const QVariantList users = ScreenSharing::describe(
            state({ client(u"obs"_s, { output(u"DP-3"_s) }, u"com.obsproject.Studio"_s, u"w9"_s),
                client(u"wf-recorder"_s, { output(u"DP-3"_s) }) }),
            resolve, {}, 1);
        QCOMPARE(users.size(), 2);
        QCOMPARE(user(users, 0).value("name").toString(), u"OBS Studio"_s);
        QCOMPARE(user(users, 0).value("icon").toString(), u"com.obsproject.Studio"_s);
        QCOMPARE(user(users, 0).value("desktopId").toString(), u"com.obsproject.Studio.desktop"_s);
        QCOMPARE(user(users, 0).value("window").toString(), u"w9"_s); // to bring it forward
        QCOMPARE(user(users, 0).value("what").toString(), u"Your screen"_s);
        // Not installed: its binary, and a generic icon.
        QCOMPARE(user(users, 1).value("name").toString(), u"wf-recorder"_s);
        QCOMPARE(user(users, 1).value("icon").toString(), u"video-display"_s);
        QCOMPARE(user(users, 1).value("desktopId").toString(), QString());
    }

    void namesWhatIsCaptured()
    {
        const QJsonArray targets { output(u"DP-3"_s, u"Dell"_s, u"U2720Q"_s),
            output(u"HDMI-A-1"_s, {}, {}, u"LG FULL HD"_s), output(u"HEADLESS-1"_s), window(u"org.kde.konsole"_s),
            window(u"org.unknown.App"_s), window(QString()) };
        const QVariantMap two = user(ScreenSharing::describe(state({ client(u"obs"_s, targets) }), resolve, {}, 2), 0);
        QCOMPARE(two.value("targets").toStringList(),
            QStringList({ u"Dell U2720Q"_s, u"LG FULL HD"_s, u"HEADLESS-1"_s, u"A window of Konsole"_s,
                u"A window of org.unknown.App"_s, u"A window"_s }));
        QVERIFY(two.value("screen").toBool());
        // With one output there is only one screen to name.
        const QVariantMap one =
            user(ScreenSharing::describe(
                     state({ client(u"obs"_s, { output(u"DP-3"_s, u"Dell"_s, u"U2720Q"_s) }) }), resolve, {}, 1),
                0);
        QCOMPARE(one.value("what").toString(), u"Your screen"_s);
    }

    void thePortalsAppsComeFromPipeWire()
    {
        const QJsonObject portal =
            state({ client(u"xdg-desktop-portal-wlr"_s, { window(u"org.kde.konsole"_s) }, {}, {}, true) });
        // Not linked yet (or no PipeWire): an app.
        QVariantList users = ScreenSharing::describe(portal, resolve, {}, 1);
        QCOMPARE(users.size(), 1);
        QCOMPARE(user(users, 0).value("name").toString(), u"An app"_s);
        QCOMPARE(user(users, 0).value("what").toString(), u"A window of Konsole"_s);
        QVERIFY(!user(users, 0).value("screen").toBool());
        // Linked: each app, with what the portal shares.
        users = ScreenSharing::describe(portal, resolve, { firefox(), QVariantMap { { u"name"_s, u"Discord"_s } } }, 1);
        QCOMPARE(users.size(), 2);
        QCOMPARE(user(users, 0).value("name").toString(), u"Firefox"_s);
        QCOMPARE(user(users, 0).value("desktopId").toString(), u"firefox.desktop"_s);
        QCOMPARE(user(users, 0).value("what").toString(), u"A window of Konsole"_s);
        QCOMPARE(user(users, 1).value("name").toString(), u"Discord"_s);
        QCOMPARE(user(users, 1).value("icon").toString(), u"video-display"_s);
    }

    void oneEntryPerApp()
    {
        // OBS through the portal and directly at once.
        const QVariantList users = ScreenSharing::describe(
            state({ client(u"xdg-desktop-portal-wlr"_s, { window(u"org.kde.konsole"_s) }, {}, {}, true),
                client(u"obs"_s, { output(u"DP-3"_s) }, u"com.obsproject.Studio"_s, u"w9"_s) }),
            resolve,
            { QVariantMap { { u"name"_s, u"OBS Studio"_s }, { u"desktopId"_s, u"com.obsproject.Studio.desktop"_s } } },
            1);
        QCOMPARE(users.size(), 1);
        QCOMPARE(user(users, 0).value("what").toString(), u"A window of Konsole, Your screen"_s);
        QVERIFY(user(users, 0).value("screen").toBool());
        QCOMPARE(user(users, 0).value("window").toString(), u"w9"_s);
    }

    void namesWhatTheCompositorLeavesOpen()
    {
        // Nothing to name it by: "An app". Two unknown clients with the same
        // binary: one entry, the window of the second kept. No targets: none.
        const QVariantList users = ScreenSharing::describe(
            state({ client(QString(), { output(u"DP-3"_s) }), client(u"recorder"_s, { output(u"DP-3"_s) }),
                client(u"recorder"_s, { window(u"org.kde.konsole"_s) }, {}, u"w2"_s), client(u"idle"_s, {}) }),
            resolve, {}, 1);
        QCOMPARE(users.size(), 2);
        QCOMPARE(user(users, 0).value("name").toString(), u"An app"_s);
        QCOMPARE(user(users, 1).value("name").toString(), u"recorder"_s);
        QCOMPARE(user(users, 1).value("what").toString(), u"Your screen, A window of Konsole"_s);
        QCOMPARE(user(users, 1).value("window").toString(), u"w2"_s);
        QVERIFY(user(users, 1).value("screen").toBool());
    }

    void summary()
    {
        QCOMPARE(ScreenSharing::summarize({}), QString());
        QVariantMap a { { u"name"_s, u"Firefox"_s }, { u"screen"_s, true } };
        QCOMPARE(ScreenSharing::summarize({ a }), u"Firefox is sharing your screen"_s);
        a[u"screen"_s] = false;
        QCOMPARE(ScreenSharing::summarize({ a }), u"Firefox is sharing a window"_s);
        const QVariantMap b { { u"name"_s, u"OBS Studio"_s }, { u"screen"_s, true } };
        QCOMPARE(ScreenSharing::summarize({ a, b }), u"These apps are sharing your screen:\nFirefox\nOBS Studio"_s);
    }

    // The model against a fake compositor: shows at once, stays a second,
    // starts over with a restarted compositor.
    void followsTheCompositor()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(u"vela.sock"_s);
        auto server = std::make_unique<QLocalServer>();
        QVERIFY(server->listen(path));
        ScreenSharing sharing(resolve, nullptr, path, 300);
        QSignalSpy changed(&sharing, &ScreenSharing::changed);

        QTRY_VERIFY(server->hasPendingConnections());
        QLocalSocket* compositor = server->nextPendingConnection();
        QTRY_VERIFY(compositor->bytesAvailable() || compositor->waitForReadyRead(100));
        QCOMPARE(compositor->readAll(), QByteArray("watch capture\n"));

        compositor->write(line(state({})));
        QTest::qWait(50);
        QVERIFY(!sharing.active());
        // Not a state: ignored. A line in two pieces: read once whole.
        compositor->write("not json\n{\"outputs\":[]}\n");
        const QByteArray whole = line(state({ client(u"obs"_s, { output(u"DP-3"_s) }) }));
        compositor->write(whole.left(10));
        QTest::qWait(50);
        QVERIFY(!sharing.active());
        compositor->write(whole.mid(10));
        QTRY_VERIFY(sharing.active());
        compositor->write(line(state({})));
        QTRY_VERIFY_WITH_TIMEOUT(!sharing.active(), 1000);

        compositor->write(line(state({ client(u"obs"_s, { output(u"DP-3"_s) }) })));
        QTRY_VERIFY(sharing.active());
        QCOMPARE(sharing.summary(), u"OBS Studio is sharing your screen"_s);

        // It ends: still shown for the grace, then gone.
        compositor->write(line(state({})));
        QTest::qWait(150);
        QVERIFY(sharing.active());
        QTRY_VERIFY_WITH_TIMEOUT(!sharing.active(), 1000);

        // Back within the grace: never hidden.
        compositor->write(line(state({ client(u"obs"_s, { output(u"DP-3"_s) }) })));
        QTRY_VERIFY(sharing.active());
        compositor->write(line(state({})));
        QTest::qWait(150);
        compositor->write(line(state({ client(u"obs"_s, { output(u"DP-3"_s) }) })));
        QTest::qWait(300);
        QVERIFY(sharing.active());

        // The compositor goes away: what it said goes too, after the grace.
        server.reset();
        QTRY_VERIFY_WITH_TIMEOUT(!sharing.active(), 1500);

        // A new one: the model watches again.
        server = std::make_unique<QLocalServer>();
        QVERIFY(server->listen(path));
        QTRY_VERIFY_WITH_TIMEOUT(server->hasPendingConnections(), 3000);
        compositor = server->nextPendingConnection();
        QTRY_VERIFY(compositor->bytesAvailable() || compositor->waitForReadyRead(100));
        QCOMPARE(compositor->readAll(), QByteArray("watch capture\n"));
        compositor->write(line(state({ client(u"obs"_s, { output(u"DP-3"_s) }) })));
        QTRY_VERIFY(sharing.active());
        QVERIFY(changed.count() > 0);
    }

    void portalAppsArriveLater()
    {
        QTemporaryDir dir;
        ScreenSharing sharing(resolve, nullptr, dir.filePath(u"none.sock"_s), 300);
        sharing.apply(line(state({ client(u"xdg-desktop-portal-wlr"_s, { output(u"DP-3"_s) }, {}, {}, true) })));
        QCOMPARE(sharing.summary(), u"An app is sharing your screen"_s);
        sharing.setPortalApps({ firefox() });
        QCOMPARE(sharing.summary(), u"Firefox is sharing your screen"_s);
        QSignalSpy changed(&sharing, &ScreenSharing::changed);
        sharing.setPortalApps({ firefox() }); // the same: nothing new
        QCOMPARE(changed.count(), 0);
    }

    // The language changes during a share: names and texts again, the share
    // itself untouched.
    void namedAgainAfterALanguageChange()
    {
        QTemporaryDir dir;
        QString name = u"Registratore"_s;
        ScreenSharing sharing([&name](const QStringList&) { return ScreenSharing::App { {}, name, {} }; }, nullptr,
            dir.filePath(u"none.sock"_s), 300);
        sharing.apply(line(state({ client(u"recorder"_s, { output(u"DP-3"_s) }) })));
        QCOMPARE(sharing.summary(), u"Registratore is sharing your screen"_s);
        name = u"Recorder"_s;
        QSignalSpy changed(&sharing, &ScreenSharing::changed);
        sharing.refresh();
        QCOMPARE(changed.count(), 1);
        QCOMPARE(sharing.summary(), u"Recorder is sharing your screen"_s);
        sharing.refresh(); // nothing new: nothing said
        QCOMPARE(changed.count(), 1);
    }

    // The session's socket ($XDG_RUNTIME_DIR/vela-$WAYLAND_DISPLAY.sock),
    // tried again until the compositor is there.
    void findsTheSessionsCompositor()
    {
        QTemporaryDir runtime;
        qputenv("XDG_RUNTIME_DIR", runtime.path().toUtf8());
        qputenv("WAYLAND_DISPLAY", "wayland-test");
        // Deleted on every return, the early ones of a failed QVERIFY included.
        auto sharing = std::make_unique<ScreenSharing>(resolve, nullptr, QString(), 300);
        QTest::qWait(200); // refused: nobody listens yet
        QLocalServer server;
        QVERIFY(server.listen(runtime.filePath(u"vela-wayland-test.sock"_s)));
        QTRY_VERIFY_WITH_TIMEOUT(server.hasPendingConnections(), 3000);
        QLocalSocket* compositor = server.nextPendingConnection();
        QTRY_VERIFY(compositor->bytesAvailable() || compositor->waitForReadyRead(100));
        QCOMPARE(compositor->readAll(), QByteArray("watch capture\n"));
        // One output on the offscreen platform: "Your screen".
        compositor->write(line(state({ client(u"obs"_s, { output(u"DP-3"_s, u"Dell"_s, u"U2720Q"_s) }) })));
        QTRY_VERIFY(sharing->active());
        QCOMPARE(sharing->users().first().toMap().value("what").toString(), u"Your screen"_s);
        sharing.reset();
    }
};

// A real QGuiApplication (offscreen): the screens are counted.
QTEST_MAIN(ScreenSharingTest)
#include "screensharing.moc"
