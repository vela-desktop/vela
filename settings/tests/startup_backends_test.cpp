// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Settings' startup-sensitive backends (About, DateTime, TrayIcons, AppModel):
// constructors must never block on slow D-Bus services or GPU probing, and
// non-Home queries must stay deferred until requested.

#include "about.h"
#include "appmodel.h"
#include "datetime.h"
#include "settingspages.h"
#include "trayicons.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVariant>
#include <QDBusVirtualObject>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJSValue>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>
#include <QTimer>
#include <QTranslator>

#include <functional>
#include <memory>

namespace {

constexpr QLatin1StringView hostnamed("org.freedesktop.hostname1");
constexpr QLatin1StringView hostnamedPath("/org/freedesktop/hostname1");
constexpr QLatin1StringView timedated("org.freedesktop.timedate1");
constexpr QLatin1StringView timedatedPath("/org/freedesktop/timedate1");
constexpr QLatin1StringView watcherService("org.kde.StatusNotifierWatcher");
constexpr QLatin1StringView watcherPath("/StatusNotifierWatcher");
constexpr QLatin1StringView propertiesInterface("org.freedesktop.DBus.Properties");

class DelayedService : public QDBusVirtualObject {
public:
    QVariantMap properties;
    int delayMs = 0;
    bool holdSnapshot = false;
    std::function<void()> releaseSnapshot;
    int getAllCalls = 0;
    int getCalls = 0;
    QString lastRenamed;
    QList<QDBusMessage> writes;
    QDBusConnection connection { QString() };

    QString introspect(const QString&) const override { return {}; }

    bool handleMessage(const QDBusMessage& message, const QDBusConnection&) override
    {
        if (message.interface() == propertiesInterface && message.member() == QLatin1String("GetAll")) {
            ++getAllCalls;
            const QVariantMap snapshot = properties;
            auto reply = [conn = connection, message, snapshot] {
                QDBusConnection(conn).send(message.createReply(QVariant::fromValue(snapshot)));
            };
            if (holdSnapshot) {
                releaseSnapshot = reply;
            } else if (delayMs > 0) {
                QTimer::singleShot(delayMs, this, reply);
            } else {
                reply();
            }
            return true;
        }
        if (message.interface() == propertiesInterface && message.member() == QLatin1String("Get")) {
            ++getCalls;
            const QString name = message.arguments().value(1).toString();
            connection.send(message.createReply(QVariant::fromValue(QDBusVariant(properties.value(name)))));
            return true;
        }
        if (message.interface() == timedated
            && (message.member() == QLatin1String("SetNTP") || message.member() == QLatin1String("SetTimezone"))) {
            message.setDelayedReply(true);
            writes.append(message);
            return true;
        }
        if (message.interface() == hostnamed && message.member() == QLatin1String("SetStaticHostname")) {
            lastRenamed = message.arguments().value(0).toString();
            properties.insert(QStringLiteral("StaticHostname"), lastRenamed);
            connection.send(message.createReply());
            return true;
        }
        return false;
    }
};

struct Peer {
    QString name;
    QDBusConnection connection;
    DelayedService object;

    Peer(const QString& name, const QString& service, const QString& path, const QVariantMap& props)
        : name(name)
        , connection(QDBusConnection::connectToBus(QDBusConnection::SessionBus, name))
    {
        object.properties = props;
        object.connection = connection;
        connection.registerService(service);
        connection.registerVirtualObject(path, &object);
    }

    ~Peer()
    {
        connection.unregisterObject(QStringLiteral("/"), QDBusConnection::UnregisterTree);
        QDBusConnection::disconnectFromBus(name);
    }
};

bool hasDeviceRow(const QVariantList& rows, const QString& label, const QString& value)
{
    for (const QVariant& item : rows) {
        const QVariantMap map = item.toMap();
        if (map.value(QStringLiteral("label")).toString() == label
            && map.value(QStringLiteral("value")).toString() == value) {
            return true;
        }
    }
    return false;
}

} // namespace

class StartupBackendsTest : public QObject {
    Q_OBJECT

private slots:
    void touchPagesFollowTheSeatInAnOpenSearch()
    {
        SettingsPages catalog;
        QQmlEngine engine;
        QQmlComponent component(&engine, QUrl::fromLocalFile(QFINDTESTDATA("../qml/SettingsSearch.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        std::unique_ptr<QObject> search(
            component.createWithInitialProperties({ { QStringLiteral("catalog"), QVariant::fromValue(&catalog) },
                { QStringLiteral("query"), QStringLiteral("touchscreen") } }));
        QVERIFY2(search, qPrintable(component.errorString()));
        const auto pages = [&] {
            QStringList out;
            const auto results = search->property("results").value<QJSValue>();
            const int size = results.property(QStringLiteral("length")).toInt();
            for (int i = 0; i < size; ++i) {
                out.append(results.property(i).property(QStringLiteral("page")).toString());
            }
            return out;
        };
        QVERIFY(pages().isEmpty());
        catalog.setHasTouchscreen(true);
        QVERIFY(pages().contains(QStringLiteral("touch")));
        QVERIFY(pages().contains(QStringLiteral("touchscreen")));
        catalog.setHasTouchscreen(false);
        QVERIFY(pages().isEmpty());
        // The current page and history stay valid across a removal.
        QVERIFY(catalog.pages().contains(QStringLiteral("touchscreen")));
        search->setProperty("query", QStringLiteral("touchpad"));
        QVERIFY(pages().contains(QStringLiteral("touchpad")));
    }

    void searchRetranslatesWithoutChangingEngineLanguage()
    {
        class Italian : public QTranslator {
        public:
            bool isEmpty() const override { return false; }
            QString translate(const char* context, const char* source, const char*, int) const override
            {
                return QLatin1String(context) == QLatin1String("SettingsCatalog")
                        && QLatin1String(source) == QLatin1String("Network")
                    ? QStringLiteral("Rete")
                    : QString();
            }
        } italian;
        QQmlEngine engine;
        QQmlComponent component(&engine, QUrl::fromLocalFile(QFINDTESTDATA("../qml/SettingsSearch.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        const QVariantMap entry { { QStringLiteral("text"), QStringLiteral("Network") },
            { QStringLiteral("keys"), QStringLiteral("wifi") }, { QStringLiteral("page"), QStringLiteral("network") },
            { QStringLiteral("reveal"), QString() } };
        const QVariantMap catalog { { QStringLiteral("entries"), QVariantList { entry } } };
        std::unique_ptr<QObject> search(component.createWithInitialProperties(
            { { QStringLiteral("catalog"), catalog }, { QStringLiteral("query"), QStringLiteral("net") } }));
        QVERIFY2(search, qPrintable(component.errorString()));
        auto first = [&] {
            return search->property("results")
                .value<QJSValue>()
                .property(0)
                .property(QStringLiteral("text"))
                .toString();
        };
        QCOMPARE(first(), QStringLiteral("Network"));
        QVERIFY(QCoreApplication::installTranslator(&italian));
        engine.retranslate();
        search->setProperty("query", QStringLiteral("rete"));
        QCOMPARE(first(), QStringLiteral("Rete"));
        QCoreApplication::removeTranslator(&italian);
        engine.retranslate();
        search->setProperty("query", QStringLiteral("wifi"));
        QCOMPARE(first(), QStringLiteral("Network"));
    }

    // A page is found under the name the window gives it.
    void searchNamesAPageAsItsWindow()
    {
        QQmlEngine engine;
        QQmlComponent component(&engine, QUrl::fromLocalFile(QFINDTESTDATA("../qml/SettingsSearch.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        const QVariantMap entry { { QStringLiteral("text"), QStringLiteral("Power") },
            { QStringLiteral("keys"), QStringLiteral("sleep") }, { QStringLiteral("page"), QStringLiteral("power") },
            { QStringLiteral("reveal"), QString() } };
        const auto titled = [](const char* title) {
            return QVariantMap { { QStringLiteral("power"),
                QVariantMap { { QStringLiteral("title"), QLatin1String(title) } } } };
        };
        const QVariantMap catalog { { QStringLiteral("entries"), QVariantList { entry } },
            { QStringLiteral("pages"), titled("Power") } };
        std::unique_ptr<QObject> search(component.createWithInitialProperties(
            { { QStringLiteral("catalog"), catalog }, { QStringLiteral("pages"), titled("Power & battery") },
                { QStringLiteral("query"), QStringLiteral("battery") } }));
        QVERIFY2(search, qPrintable(component.errorString()));
        QCOMPARE(search->property("results").value<QJSValue>().property(0).property(QStringLiteral("text")).toString(),
            QStringLiteral("Power & battery"));
    }

    void aboutIsAsyncAndDefersGraphicsUntilDetails()
    {
        Peer peer(QStringLiteral("hostnamed-peer"), hostnamed, hostnamedPath,
            {
                { QStringLiteral("StaticHostname"), QStringLiteral("vela-box") },
                { QStringLiteral("HardwareVendor"), QStringLiteral("Vela") },
                { QStringLiteral("HardwareModel"), QStringLiteral("Workstation") },
                { QStringLiteral("Chassis"), QStringLiteral("laptop") },
            });
        peer.object.delayMs = 150;

        int graphicsCalls = 0;
        std::function<void(QStringList)> finishGraphics;
        QElapsedTimer timer;
        timer.start();
        About about(QDBusConnection::sessionBus(), [&](QObject*, std::function<void(QStringList)> done) {
            ++graphicsCalls;
            finishGraphics = std::move(done);
        });
        QVERIFY2(timer.elapsed() < 100, qPrintable(QStringLiteral("About blocked for %1 ms").arg(timer.elapsed())));
        QCOMPARE(graphicsCalls, 0);
        QVERIFY(!about.hostname().isEmpty());

        QTRY_COMPARE_WITH_TIMEOUT(about.hostname(), QStringLiteral("vela-box"), 1500);
        QCOMPARE(about.model(), QStringLiteral("Vela Workstation"));
        QCOMPARE(about.chassisIcon(), QStringLiteral("computer-laptop"));
        QCOMPARE(graphicsCalls, 0);

        // Opening AboutPage loads local specs immediately and starts async GPU query once.
        about.loadDetails();
        about.loadDetails();
        QCOMPARE(graphicsCalls, 1);
        QVERIFY(finishGraphics);
        QVERIFY(hasDeviceRow(about.device(), QStringLiteral("Device name"), QStringLiteral("vela-box")));
        QVERIFY(hasDeviceRow(about.device(), QStringLiteral("Model"), QStringLiteral("Vela Workstation")));
        QVERIFY(!about.system().isEmpty());

        QSignalSpy detailsChanged(&about, &About::detailsChanged);
        finishGraphics({ QStringLiteral("AMD Radeon RX 9070 XT") });
        QCOMPARE(detailsChanged.count(), 1);
        QVERIFY(hasDeviceRow(about.device(), QStringLiteral("Graphics card"), QStringLiteral("AMD Radeon RX 9070 XT")));
        QVERIFY(about.asText().contains(QStringLiteral("AMD Radeon RX 9070 XT")));

        // Rename updates both hostname and Device name row asynchronously.
        about.rename(QStringLiteral("vela-renamed"));
        QTRY_COMPARE(about.hostname(), QStringLiteral("vela-renamed"));
        QCOMPARE(peer.object.lastRenamed, QStringLiteral("vela-renamed"));
        QVERIFY(hasDeviceRow(about.device(), QStringLiteral("Device name"), QStringLiteral("vela-renamed")));
    }

    void renameWinsOverLateHostDetails()
    {
        Peer peer(QStringLiteral("rename-peer"), hostnamed, hostnamedPath,
            { { QStringLiteral("StaticHostname"), QStringLiteral("old-name") },
                { QStringLiteral("HardwareModel"), QStringLiteral("Workstation") } });
        peer.object.holdSnapshot = true;
        About about(QDBusConnection::sessionBus(), {});
        about.loadDetails();
        QTRY_VERIFY(peer.object.releaseSnapshot);
        about.rename(QStringLiteral("new-name"));
        QTRY_COMPARE(about.hostname(), QStringLiteral("new-name"));
        peer.object.releaseSnapshot();
        QTRY_COMPARE(about.model(), QStringLiteral("Workstation"));
        QCOMPARE(about.hostname(), QStringLiteral("new-name"));
        QVERIFY(hasDeviceRow(about.device(), QStringLiteral("Device name"), QStringLiteral("new-name")));
    }

    void renameToRuntimeNameBeforeHostDetails()
    {
        Peer peer(QStringLiteral("fallback-peer"), hostnamed, hostnamedPath,
            { { QStringLiteral("StaticHostname"), QStringLiteral("static-name") },
                { QStringLiteral("HardwareModel"), QStringLiteral("Workstation") } });
        peer.object.holdSnapshot = true;
        About about(QDBusConnection::sessionBus(), {});
        QTRY_VERIFY(peer.object.releaseSnapshot);
        const QString runtime = about.hostname();
        QVERIFY(!runtime.isEmpty());
        QSignalSpy renamed(&about, &About::hostnameChanged);
        about.rename(runtime);
        QTRY_COMPARE_WITH_TIMEOUT(peer.object.lastRenamed, runtime, 1500);
        QTRY_COMPARE(renamed.count(), 1);
        peer.object.releaseSnapshot();
        QTRY_COMPARE(about.model(), QStringLiteral("Workstation"));
        QCOMPARE(about.hostname(), runtime);
    }

    void dateTimeIsLazyAndAsync()
    {
        Peer peer(QStringLiteral("timedated-peer"), timedated, timedatedPath,
            {
                { QStringLiteral("Timezone"), QStringLiteral("Europe/Rome") },
                { QStringLiteral("NTP"), true },
                { QStringLiteral("CanNTP"), true },
            });
        peer.object.delayMs = 150;

        DateTime dt(QDBusConnection::sessionBus());
        QTest::qWait(50);
        QCOMPARE(peer.object.getAllCalls, 0);
        QVERIFY(!dt.available());
        // Minimal systems may have no configured local zone before timedated replies.
        QCOMPARE(dt.timezone(), QString::fromUtf8(QTimeZone::systemTimeZoneId()));

        QElapsedTimer timer;
        timer.start();
        dt.refresh();
        QVERIFY2(timer.elapsed() < 100,
            qPrintable(QStringLiteral("DateTime::refresh blocked for %1 ms").arg(timer.elapsed())));
        QTRY_VERIFY_WITH_TIMEOUT(dt.available(), 1500);
        QCOMPARE(dt.timezone(), QStringLiteral("Europe/Rome"));
        QVERIFY(dt.ntp());
        QVERIFY(dt.canNtp());
        QCOMPARE(peer.object.getAllCalls, 1);
    }

    void timeWritesOutliveOlderSnapshots()
    {
        Peer peer(QStringLiteral("time-write-peer"), timedated, timedatedPath,
            { { QStringLiteral("Timezone"), QStringLiteral("Europe/Rome") }, { QStringLiteral("NTP"), true },
                { QStringLiteral("CanNTP"), true } });
        DateTime dt(QDBusConnection::sessionBus());
        dt.refresh();
        QTRY_VERIFY(dt.available());

        peer.object.holdSnapshot = true;
        dt.refresh();
        QTRY_VERIFY(peer.object.releaseSnapshot);
        dt.setNtp(false);
        dt.setTimezone(QStringLiteral("Europe/Paris"));
        QVERIFY(!dt.ntp());
        QCOMPARE(dt.timezone(), QStringLiteral("Europe/Paris"));
        QTRY_COMPARE(peer.object.writes.size(), 2);

        QSignalSpy changed(&dt, &DateTime::changed);
        peer.object.holdSnapshot = false;
        peer.object.releaseSnapshot();
        QTest::qWait(100);
        QCOMPARE(changed.count(), 0);
        // Reopening the page while authorization is pending must also preserve both fields.
        dt.refresh();
        QTRY_COMPARE(changed.count(), 1);
        QVERIFY(!dt.ntp());
        QCOMPARE(dt.timezone(), QStringLiteral("Europe/Paris"));

        // A refusal restores just the failed setting while the other write waits.
        QVERIFY(peer.connection.send(peer.object.writes.at(0).createErrorReply(
            QStringLiteral("org.freedesktop.DBus.Error.AccessDenied"), QStringLiteral("denied"))));
        QTRY_VERIFY(dt.ntp());
        QCOMPARE(dt.timezone(), QStringLiteral("Europe/Paris"));
        peer.object.properties.insert(QStringLiteral("Timezone"), QStringLiteral("Europe/Paris"));
        QVERIFY(peer.connection.send(peer.object.writes.at(1).createReply()));
        QTRY_COMPARE(changed.count(), 3);
        QCOMPARE(dt.timezone(), QStringLiteral("Europe/Paris"));
    }

    void timeWriteReversalIgnoresOlderRefusal()
    {
        Peer peer(QStringLiteral("time-reversal-peer"), timedated, timedatedPath,
            { { QStringLiteral("NTP"), true }, { QStringLiteral("CanNTP"), true } });
        DateTime dt(QDBusConnection::sessionBus());
        dt.refresh();
        QTRY_VERIFY(dt.available());
        dt.setNtp(false);
        dt.setNtp(true);
        QTRY_COMPARE(peer.object.writes.size(), 2);
        peer.object.properties.insert(QStringLiteral("NTP"), false);
        QSignalSpy changed(&dt, &DateTime::changed);
        QVERIFY(peer.connection.send(peer.object.writes.first().createErrorReply(
            QStringLiteral("org.freedesktop.DBus.Error.AccessDenied"), QStringLiteral("denied"))));
        QTRY_VERIFY(!changed.isEmpty());
        QVERIFY(dt.ntp());
        QVERIFY(peer.connection.send(peer.object.writes.last().createErrorReply(
            QStringLiteral("org.freedesktop.DBus.Error.AccessDenied"), QStringLiteral("denied"))));
        QTRY_VERIFY(!dt.ntp());
    }

    void lateTimezoneWriteRefreshesAfterReversal()
    {
        const QString rome = QStringLiteral("Europe/Rome");
        const QString paris = QStringLiteral("Europe/Paris");
        Peer peer(QStringLiteral("timezone-reversal-peer"), timedated, timedatedPath,
            { { QStringLiteral("Timezone"), rome } });
        DateTime dt(QDBusConnection::sessionBus());
        dt.refresh();
        QTRY_VERIFY(dt.available());
        dt.setTimezone(paris);
        dt.setTimezone(rome);
        QTRY_COMPARE(peer.object.writes.size(), 2);

        // Returning to Rome completes while the first request still awaits authorization.
        QSignalSpy changed(&dt, &DateTime::changed);
        QVERIFY(peer.connection.send(peer.object.writes.last().createReply()));
        QTRY_VERIFY(!changed.isEmpty());
        QCOMPARE(dt.timezone(), rome);

        peer.object.properties.insert(QStringLiteral("Timezone"), paris);
        QVERIFY(peer.connection.send(peer.object.writes.first().createReply()));
        QTRY_COMPARE(dt.timezone(), paris);
    }

    void timeWriteWithoutBusReverts()
    {
        DateTime dt(QDBusConnection(QStringLiteral("no-time-service")));
        const QString zone = dt.timezone();
        dt.setTimezone(QStringLiteral("Test/Unavailable"));
        QTRY_COMPARE_WITH_TIMEOUT(dt.timezone(), zone, 1000);
    }

    void trayIconsDeferredDoesNotQueryUntilStarted()
    {
        Peer watcher(QStringLiteral("sni-watcher-peer"), watcherService, watcherPath,
            { { QStringLiteral("RegisteredStatusNotifierItems"), QStringList {} } });

        TrayIcons tray(nullptr, false);
        QTest::qWait(50);
        QCOMPARE(watcher.object.getCalls, 0);

        tray.ensureStarted();
        QTRY_COMPARE(watcher.object.getCalls, 1);
    }

    void appModelEnsureLoadedRunsOnce()
    {
        QTemporaryDir xdg;
        QVERIFY(xdg.isValid());
        const QString appsDir = xdg.filePath(QStringLiteral("data/applications"));
        QVERIFY(QDir().mkpath(appsDir));
        QFile desktop(appsDir + QStringLiteral("/vela-demo.desktop"));
        QVERIFY(desktop.open(QIODevice::WriteOnly));
        desktop.write("[Desktop Entry]\nType=Application\nName=Demo App\nExec=/bin/true\n");
        desktop.close();

        const auto save = [](const char* key) {
            return qScopeGuard([key, value = qgetenv(key)] {
                if (value.isNull()) {
                    qunsetenv(key);
                } else {
                    qputenv(key, value);
                }
            });
        };
        const auto oldDataHome = save("XDG_DATA_HOME");
        const auto oldDataDirs = save("XDG_DATA_DIRS");
        const auto oldSystem = save("FLATPAK_SYSTEM_DIR");
        const auto oldUser = save("FLATPAK_USER_DIR");
        qputenv("XDG_DATA_HOME", xdg.filePath(QStringLiteral("data")).toUtf8());
        qputenv("XDG_DATA_DIRS", xdg.filePath(QStringLiteral("data")).toUtf8());
        qputenv("FLATPAK_SYSTEM_DIR", xdg.filePath(QStringLiteral("flatpak")).toUtf8());
        qunsetenv("FLATPAK_USER_DIR");

        AppModel apps;
        QVERIFY(!apps.loaded());
        QCOMPARE(apps.count(), 0);

        apps.ensureLoaded();
        QVERIFY(apps.loaded());
        QCOMPARE(apps.count(), 1);
        const int rev = apps.catalogRevision();

        apps.ensureLoaded();
        QCOMPARE(apps.catalogRevision(), rev);
    }
};

QTEST_GUILESS_MAIN(StartupBackendsTest)
#include "startup_backends_test.moc"
