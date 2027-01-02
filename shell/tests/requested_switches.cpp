// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Switches backed by a service move at once (requested.h): Wi-Fi in quick
// settings (SystemStatus), and airplane mode. A fake NetworkManager on a
// private bus answers slowly, announces other changes on the way, refuses,
// or never does it. Bluetooth's switch is vela-bluetooth's client, tested
// in tests/bluetooth with airplane mode over both radios; here there is no
// vela-bluetooth.

#include "bluetooth/bluetooth.h"
#include "requested.h"
#include "systemstatus.h"
#include "upowerbatteries.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusVariant>
#include <QDBusVirtualObject>
#include <QElapsedTimer>
#include <QProcess>
#include <QSignalSpy>
#include <QTest>
#include <QThread>
#include <QTimer>

#include <atomic>

namespace {

const QString nm = QStringLiteral("org.freedesktop.NetworkManager");
const QString nmPath = QStringLiteral("/org/freedesktop/NetworkManager");
constexpr QLatin1StringView nmActivePath("/org/freedesktop/NetworkManager/ActiveConnection/1");
constexpr QLatin1StringView nmApPath("/org/freedesktop/NetworkManager/AccessPoint/1");
constexpr QLatin1StringView upower("org.freedesktop.UPower");
constexpr QLatin1StringView upowerRoot("/org/freedesktop/UPower");
constexpr QLatin1StringView upowerDisplayPath("/org/freedesktop/UPower/devices/DisplayDevice");
constexpr QLatin1StringView packPath("/org/freedesktop/UPower/devices/battery_BAT0");
constexpr QLatin1StringView linePath("/org/freedesktop/UPower/devices/line_power_AC");
constexpr QLatin1StringView powerProfiles("org.freedesktop.UPower.PowerProfiles");
constexpr QLatin1StringView powerProfilesPath("/org/freedesktop/UPower/PowerProfiles");
const QString properties = QStringLiteral("org.freedesktop.DBus.Properties");

// How the fake service answers a Set.
enum class Answer {
    Slow, // accepts, says something else changed, does it 300 ms later
    Refuse, // an error
    Never, // accepts and never does it
};

// NetworkManager's WirelessEnabled. It lives in its own thread: the clients
// read properties with blocking calls.
class FakeServices : public QDBusVirtualObject {
public:
    std::atomic<Answer> answer { Answer::Slow };
    std::atomic<bool> wireless { true };
    std::atomic<int> getAllDelayMs { 0 };
    std::atomic<bool> activeWifi { false };
    std::atomic<bool> batteryPresent { false };
    std::atomic<uint> batteryState { 1 };
    std::atomic<int> chargeTenths { 644 };
    std::atomic<bool> pluggedIn { true };
    std::atomic<bool> powerProfilesEnabled { false };
    QString bus;

    QString introspect(const QString&) const override { return {}; }

    bool handleMessage(const QDBusMessage& message, const QDBusConnection& connection) override
    {
        if (message.interface() == upower && message.member() == QLatin1String("EnumerateDevices")) {
            const QList<QDBusObjectPath> paths { QDBusObjectPath(QString(packPath)),
                QDBusObjectPath(QString(linePath)) };
            connection.send(message.createReply(QVariant::fromValue(paths)));
            return true;
        }
        if (message.interface() != properties) {
            return false;
        }
        const QString name = message.arguments().value(1).toString();
        if (message.member() == QLatin1String("Get")) {
            if (message.path() == nmApPath && name == QLatin1String("Strength")) {
                connection.send(message.createReply(QVariant::fromValue(QDBusVariant(static_cast<uchar>(82)))));
                return true;
            }
            connection.send(message.createReply(QVariant::fromValue(QDBusVariant(get(name)))));
            return true;
        }
        if (message.member() == QLatin1String("GetAll")) {
            const int delay = getAllDelayMs.load();
            const QString path = message.path();
            auto sendReply = [this, message, connection, path] {
                if (path == nmActivePath) {
                    QVariantMap active {
                        { QStringLiteral("Id"), QStringLiteral("VelaWiFi") },
                        { QStringLiteral("Type"), QStringLiteral("802-11-wireless") },
                        { QStringLiteral("SpecificObject"), QVariant::fromValue(QDBusObjectPath(nmApPath)) },
                    };
                    QDBusConnection(connection).send(message.createReply(QVariant::fromValue(active)));
                    return;
                }
                if (path == upowerRoot) {
                    // A full pack can report OnBattery false even on an offline line.
                    QVariantMap root { { QStringLiteral("OnBattery"), false } };
                    connection.send(message.createReply(QVariant::fromValue(root)));
                    return;
                }
                if (path == linePath) {
                    QVariantMap line { { QStringLiteral("Type"), 1u }, { QStringLiteral("Online"), bool(pluggedIn) } };
                    connection.send(message.createReply(QVariant::fromValue(line)));
                    return;
                }
                if (path == upowerDisplayPath || path == packPath) {
                    QVariantMap device {
                        { QStringLiteral("IsPresent"), bool(batteryPresent) },
                        { QStringLiteral("PowerSupply"), true },
                        { QStringLiteral("Type"), 2u },
                        { QStringLiteral("State"), uint(batteryState) },
                    };
                    if (const int tenths = chargeTenths.load(); tenths >= 0) {
                        device.insert(QStringLiteral("Percentage"), tenths / 10.0);
                    }
                    QDBusConnection(connection).send(message.createReply(QVariant::fromValue(device)));
                    return;
                }
                if (path == powerProfilesPath) {
                    if (!powerProfilesEnabled) {
                        QDBusConnection(connection)
                            .send(message.createErrorReply(QStringLiteral("org.freedesktop.DBus.Error.ServiceUnknown"),
                                QStringLiteral("disabled")));
                        return;
                    }
                    QList<QVariantMap> offered {
                        { { QStringLiteral("Profile"), QStringLiteral("power-saver") } },
                        { { QStringLiteral("Profile"), QStringLiteral("balanced") } },
                        { { QStringLiteral("Profile"), QStringLiteral("performance") } },
                    };
                    QVariantMap pp {
                        { QStringLiteral("ActiveProfile"), QStringLiteral("balanced") },
                        { QStringLiteral("Profiles"), QVariant::fromValue(offered) },
                    };
                    QDBusConnection(connection).send(message.createReply(QVariant::fromValue(pp)));
                    return;
                }
                const QString primaryPath = activeWifi ? QString(nmActivePath) : QStringLiteral("/");
                QVariantMap all {
                    { QStringLiteral("State"), 70u },
                    { QStringLiteral("WirelessEnabled"), bool(wireless) },
                    { QStringLiteral("WirelessHardwareEnabled"), true },
                    { QStringLiteral("PrimaryConnection"), QVariant::fromValue(QDBusObjectPath(primaryPath)) },
                };
                QDBusConnection(connection).send(message.createReply(QVariant::fromValue(all)));
            };
            if (delay > 0) {
                QTimer::singleShot(delay, this, sendReply);
            } else {
                sendReply();
            }
            return true;
        }
        if (message.member() != QLatin1String("Set")) {
            return false;
        }
        const bool value = message.arguments().value(2).value<QDBusVariant>().variant().toBool();
        if (answer == Answer::Refuse) {
            connection.send(message.createErrorReply(QStringLiteral("org.freedesktop.NetworkManager.PermissionDenied"), QStringLiteral("no")));
            return true;
        }
        connection.send(message.createReply());
        if (answer == Answer::Never) {
            return true;
        }
        // On the way, another property changes: each one makes the client
        // read the state again, still the old one.
        changed(connection, nmPath, nm, { { QStringLiteral("State"), 20u } });
        QTimer::singleShot(300, this, [this, connection, value] {
            wireless = value;
            changed(connection, nmPath, nm, { { QStringLiteral("WirelessEnabled"), value } });
        });
        return true;
    }

    QVariant get(const QString& name) const
    {
        if (name == QLatin1String("WirelessEnabled")) {
            return bool(wireless);
        }
        if (name == QLatin1String("WirelessHardwareEnabled")) {
            return true;
        }
        if (name == QLatin1String("PrimaryConnection")) {
            return QVariant::fromValue(QDBusObjectPath(QStringLiteral("/")));
        }
        return 0u;
    }

    static void changed(const QDBusConnection& connection, const QString& path, const QString& interface, const QVariantMap& values)
    {
        QDBusMessage signal = QDBusMessage::createSignal(path, properties, QStringLiteral("PropertiesChanged"));
        signal << interface << values << QStringList();
        QDBusConnection(connection).send(signal);
    }
};

} // namespace


class RequestedSwitches : public QObject {
    Q_OBJECT

    QProcess daemon;
    QThread serviceThread;
    FakeServices* fake = nullptr;
    // Its own connection, where nobody serves org.vela.Bluetooth.
    QString address;

private slots:
    void initTestCase()
    {
        qDBusRegisterMetaType<QList<QVariantMap>>();
        daemon.start(QStringLiteral("dbus-daemon"), { QStringLiteral("--session"), QStringLiteral("--nofork"), QStringLiteral("--print-address=1") });
        QVERIFY2(daemon.waitForStarted() && daemon.waitForReadyRead(), "dbus-daemon is needed");
        address = QString::fromUtf8(daemon.readAllStandardOutput().trimmed());
        qputenv("DBUS_SYSTEM_BUS_ADDRESS", address.toUtf8());

        serviceThread.start();
        fake = new FakeServices;
        fake->bus = QStringLiteral("fake-services");
        fake->moveToThread(&serviceThread);
        bool ok = false;
        QMetaObject::invokeMethod(fake, [&] {
            QDBusConnection bus = QDBusConnection::connectToBus(address, fake->bus);
            ok = bus.registerService(nm) && bus.registerService(upower) && bus.registerService(powerProfiles)
                && bus.registerVirtualObject(QStringLiteral("/"), fake, QDBusConnection::SubPath);
        }, Qt::BlockingQueuedConnection);
        QVERIFY(ok);
        QVERIFY(QDBusConnection::connectToBus(address, QStringLiteral("no-bluetooth")).isConnected());
    }

    void cleanupTestCase()
    {
        QMetaObject::invokeMethod(fake, [this] {
            QDBusConnection::disconnectFromBus(fake->bus);
            delete fake;
        }, Qt::BlockingQueuedConnection);
        serviceThread.quit();
        serviceThread.wait();
        QDBusConnection::disconnectFromBus(QStringLiteral("no-bluetooth"));
        daemon.kill();
        daemon.waitForFinished();
    }

    void init()
    {
        fake->answer = Answer::Slow;
        fake->wireless = true;
        fake->getAllDelayMs = 0;
        fake->activeWifi = false;
        fake->batteryPresent = false;
        fake->batteryState = 1;
        fake->chargeTenths = 644;
        fake->pluggedIn = true;
        fake->powerProfilesEnabled = false;
    }

    void requestedAlone()
    {
        int changes = 0;
        Requested request([&] { ++changes; }, 100);
        QCOMPARE(request.value(false), false);
        request.ask(true);
        QCOMPARE(changes, 1);
        QCOMPARE(request.value(false), true);
        request.reported(false); // the service, still on its way
        QCOMPARE(request.value(false), true);
        request.refused(0); // a request never made
        QCOMPARE(request.value(false), true);
        request.reported(true);
        QVERIFY(!request.wanted());
        QCOMPARE(changes, 1);
        // Never reported: back to the service's value when it times out.
        request.ask(true);
        QTRY_COMPARE(changes, 3);
        QCOMPARE(request.value(false), false);
        const Requested::Id off = request.ask(false);
        request.refused(off);
        QCOMPARE(changes, 5);
        QCOMPARE(request.value(true), true);
    }

    // On, off, on again: the first request's late refusal is the first's,
    // even though it asked for the same value as the last.
    void requestedOldRefusalLeavesTheLastAlone()
    {
        Requested request([] {}, 1000);
        const Requested::Id first = request.ask(true);
        request.ask(false);
        const Requested::Id last = request.ask(true);
        QVERIFY(request.pending(last));
        QVERIFY(!request.pending(first));
        request.refused(first);
        QCOMPARE(request.wanted(), std::optional<bool>(true));
        QCOMPARE(request.value(false), true);
        request.refused(last);
        QVERIFY(!request.wanted());
    }

    // Whose refusal is still worth telling: the last request's, until the
    // service does it, even once its time ran out.
    void requestedRelevantRefusals()
    {
        int changes = 0;
        Requested request([&] { ++changes; }, 50);
        QVERIFY(!request.relevant(0));
        const Requested::Id first = request.ask(true);
        QVERIFY(request.relevant(first));
        const Requested::Id last = request.ask(false);
        QVERIFY(!request.relevant(first));
        QTRY_VERIFY(!request.wanted());
        QVERIFY(request.relevant(last));
        const Requested::Id done = request.ask(true);
        request.reported(true);
        QVERIFY(!request.relevant(done));
    }

    // The service left: neither direction stays asked, and the old deadline
    // doesn't go off.
    void requestedCanceled()
    {
        int changes = 0;
        Requested request([&] { ++changes; }, 50);
        for (const bool wanted : { true, false }) {
            const Requested::Id id = request.ask(wanted);
            const int asked = changes;
            request.cancel();
            QVERIFY(!request.wanted());
            QVERIFY(!request.relevant(id));
            QCOMPARE(request.value(!wanted), !wanted);
            QTest::qWait(100);
            QCOMPARE(changes, asked);
        }
    }

    // Without Bluetooth, airplane mode is Wi-Fi alone.
    void airplaneModeShowsAtOnce()
    {
        vela::bluetooth::Bluetooth bluetooth(QDBusConnection(QStringLiteral("no-bluetooth")), true);
        SystemStatus status(&bluetooth);
        QTRY_VERIFY(status.wifiAvailable());
        QTRY_VERIFY(status.wifiEnabled());
        QVERIFY(!status.airplaneMode());
        status.setAirplaneMode(true);
        QVERIFY(status.airplaneMode());
        QVERIFY(!status.wifiEnabled());
        QTRY_VERIFY(!fake->wireless);
        QVERIFY(status.airplaneMode());
    }

    void airplaneBeforeFirstNetworkReply()
    {
        // The first snapshot takes longer than the five-second Set timeout.
        fake->getAllDelayMs = 6000;
        vela::bluetooth::Bluetooth bluetooth(QDBusConnection(QStringLiteral("no-bluetooth")), true);
        SystemStatus status(&bluetooth);
        status.setAirplaneMode(true);
        QVERIFY(status.airplaneMode());
        QTRY_VERIFY_WITH_TIMEOUT(status.wifiAvailable(), 9000);
        QVERIFY(!status.wifiEnabled());
        QTRY_VERIFY(!fake->wireless);
        QVERIFY(status.airplaneMode());
    }

    void airplaneReversedBeforeFirstNetworkReply()
    {
        fake->getAllDelayMs = 150;
        fake->wireless = false;
        vela::bluetooth::Bluetooth bluetooth(QDBusConnection(QStringLiteral("no-bluetooth")), true);
        SystemStatus status(&bluetooth);
        status.setAirplaneMode(true);
        status.setAirplaneMode(false);
        QTRY_VERIFY(status.wifiAvailable());
        QTRY_VERIFY(fake->wireless);
        QVERIFY(!status.airplaneMode());
    }

    void wifiShowsAtOnceAndRefusedGoesBack()
    {
        vela::bluetooth::Bluetooth bluetooth(QDBusConnection(QStringLiteral("no-bluetooth")), true);
        SystemStatus status(&bluetooth);
        QTRY_VERIFY(status.wifiEnabled());
        QVERIFY(status.wifiRadioEnabled());
        status.setWifiEnabled(false);
        QVERIFY(!status.wifiEnabled());
        QVERIFY(status.wifiRadioEnabled());
        for (int i = 0; i < 10; ++i) {
            QTest::qWait(50);
            QVERIFY2(!status.wifiEnabled(), "the switch went back while NetworkManager worked");
        }
        QTRY_VERIFY(!fake->wireless);
        QTRY_VERIFY(!status.wifiRadioEnabled());
        fake->answer = Answer::Refuse;
        status.setWifiEnabled(true);
        QVERIFY(status.wifiEnabled());
        QVERIFY(!status.wifiRadioEnabled());
        QTRY_VERIFY_WITH_TIMEOUT(!status.wifiEnabled(), 1000);
        QVERIFY(!status.wifiRadioEnabled());
    }

    // Slow D-Bus services must not block SystemStatus construction.
    void startupDoesNotBlockOnSlowService()
    {
        fake->getAllDelayMs = 250;
        vela::bluetooth::Bluetooth bluetooth(QDBusConnection(QStringLiteral("no-bluetooth")), true);
        QElapsedTimer timer;
        timer.start();
        SystemStatus status(&bluetooth);
        QVERIFY2(
            timer.elapsed() < 150, qPrintable(QStringLiteral("constructor blocked for %1 ms").arg(timer.elapsed())));
        QVERIFY(!status.wifiAvailable());
        QTRY_VERIFY_WITH_TIMEOUT(status.wifiAvailable(), 1500);
        QVERIFY(status.wifiEnabled());
        QVERIFY(status.networkConnected());
    }

    // Async GetAll populates active Wi-Fi + AP strength, UPower battery, and PowerProfiles.
    void asyncNetworkBatteryAndPowerProfiles()
    {
        fake->activeWifi = true;
        fake->batteryPresent = true;
        fake->powerProfilesEnabled = true;
        vela::bluetooth::Bluetooth bluetooth(QDBusConnection(QStringLiteral("no-bluetooth")), true);
        SystemStatus status(&bluetooth);
        QTRY_COMPARE_WITH_TIMEOUT(status.networkName(), QStringLiteral("VelaWiFi"), 1500);
        QVERIFY(status.networkConnected());
        QVERIFY(status.networkWireless());
        QTRY_COMPARE_WITH_TIMEOUT(status.wifiStrength(), 82, 1500);
        QCOMPARE(status.networkIcon(), QStringLiteral("network-wireless-signal-excellent"));
        QTRY_COMPARE_WITH_TIMEOUT(status.batteryPercent(), 64, 1500);
        QVERIFY(status.batteryPresent());
        QVERIFY(status.batteryCharging());
        QCOMPARE(status.batteryStateLabel(), QStringLiteral("Charging"));
        QTRY_VERIFY_WITH_TIMEOUT(status.powerSaverAvailable(), 1500);
        QCOMPARE(status.powerProfile(), QStringLiteral("balanced"));
        QCOMPARE(status.powerProfiles(),
            (QStringList { QStringLiteral("power-saver"), QStringLiteral("balanced"), QStringLiteral("performance") }));
    }

    // The shell connects to an observer that may already have a reading.
    // A weak charger can keep supplying power even as the battery discharges.
    void sourceAndChargeAreIndependent()
    {
        fake->batteryPresent = true;
        fake->batteryState = 5; // pending charge
        fake->chargeTenths = 800;
        UPowerBatteries batteries;
        batteries.start();
        QTRY_COMPARE(batteries.powerState().source, PowerSource::PluggedIn);

        vela::bluetooth::Bluetooth bluetooth(QDBusConnection(QStringLiteral("no-bluetooth")), true);
        SystemStatus status(&bluetooth, &batteries);
        QCOMPARE(status.powerSourceLabel(), QStringLiteral("Plugged in"));
        QCOMPARE(status.batteryPercent(), 80);
        QCOMPARE(status.batteryStateLabel(), QStringLiteral("Charging paused"));
        QVERIFY(!status.batteryCharging());
        QVERIFY(!status.batteryIconName().contains(QStringLiteral("-charging")));

        auto update = [this](uint state, int tenths) {
            fake->batteryState = state;
            fake->chargeTenths = tenths;
            FakeServices::changed(QDBusConnection(fake->bus), QString(upowerDisplayPath),
                QStringLiteral("org.freedesktop.UPower.Device"), { { QStringLiteral("State"), state } });
        };
        QSignalSpy changes(&status, &SystemStatus::batteryChanged);
        update(2, 790);
        QTRY_COMPARE(status.batteryStateLabel(), QStringLiteral("Discharging"));
        QVERIFY(!changes.isEmpty());
        QTRY_COMPARE(status.powerSourceLabel(), QStringLiteral("Plugged in"));
        QCOMPARE(status.batteryPercent(), 79);

        update(6, 790);
        QTRY_COMPARE(status.batteryStateLabel(), QStringLiteral("Discharging paused"));
        update(3, 0);
        QTRY_COMPARE(status.batteryStateLabel(), QStringLiteral("Empty"));
        QCOMPARE(status.batteryPercent(), 0);
        update(0, -1);
        QTRY_COMPARE(status.batteryStateLabel(), QString()); // "Plugged in" is what is known
        QVERIFY(status.batteryPresent());
        QCOMPARE(status.batteryPercent(), -1);
        QVERIFY(status.batteryIconName().contains(QStringLiteral("battery-missing")));
    }

    void fullPackOffline()
    {
        fake->batteryPresent = true;
        fake->batteryState = 4;
        fake->chargeTenths = 1000;
        fake->pluggedIn = false;
        vela::bluetooth::Bluetooth bluetooth(QDBusConnection(QStringLiteral("no-bluetooth")), true);
        SystemStatus status(&bluetooth);
        QCOMPARE(status.powerSourceLabel(), QString());
        QTRY_COMPARE(status.powerSourceLabel(), QStringLiteral("On battery"));
        QCOMPARE(status.batteryStateLabel(), QString());
        QVERIFY(!status.batteryCharging());
        QVERIFY(!status.batteryIconName().contains(QStringLiteral("-charging")));
    }
};

QTEST_GUILESS_MAIN(RequestedSwitches)
#include "requested_switches.moc"
