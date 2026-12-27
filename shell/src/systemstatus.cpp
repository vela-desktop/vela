// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "systemstatus.h"

#include "batteryicon.h"
#include "bluetooth/bluetooth.h"
#include "upowerbatteries.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusVariant>

#include <cmath>
#include <optional>
#include <utility>

namespace {

const QString nm = QStringLiteral("org.freedesktop.NetworkManager");
const QString nmPath = QStringLiteral("/org/freedesktop/NetworkManager");
const QString propertiesInterface = QStringLiteral("org.freedesktop.DBus.Properties");

template <typename Callback>
void asyncGetAll(QDBusConnection bus, const QString& service, const QString& path, const QString& interface,
    QObject* receiver, Callback&& callback)
{
    if (!bus.isConnected()) {
        return;
    }
    QDBusMessage call = QDBusMessage::createMethodCall(service, path, propertiesInterface, QStringLiteral("GetAll"));
    call << interface;
    auto* watcher = new QDBusPendingCallWatcher(bus.asyncCall(call), receiver);
    QObject::connect(watcher, &QDBusPendingCallWatcher::finished, receiver,
        [cb = std::forward<Callback>(callback)](QDBusPendingCallWatcher* w) {
            w->deleteLater();
            const QDBusPendingReply<QVariantMap> reply = *w;
            cb(reply.isError() ? std::optional<QVariantMap>() : std::optional<QVariantMap>(reply.value()));
        });
}

template <typename Callback>
void asyncGet(QDBusConnection bus, const QString& service, const QString& path, const QString& interface,
    const QString& name, QObject* receiver, Callback&& callback)
{
    if (!bus.isConnected()) {
        return;
    }
    QDBusMessage call = QDBusMessage::createMethodCall(service, path, propertiesInterface, QStringLiteral("Get"));
    call << interface << name;
    auto* watcher = new QDBusPendingCallWatcher(bus.asyncCall(call), receiver);
    QObject::connect(watcher, &QDBusPendingCallWatcher::finished, receiver,
        [cb = std::forward<Callback>(callback)](QDBusPendingCallWatcher* w) {
            w->deleteLater();
            const QDBusPendingReply<QDBusVariant> reply = *w;
            cb(reply.isError() ? std::optional<QVariant>() : std::optional<QVariant>(reply.value().variant()));
        });
}

void dbusSet(QDBusConnection bus, const QString& service, const QString& path, const QString& interface,
    const QString& name, const QVariant& value)
{
    if (!bus.isConnected()) {
        return;
    }
    QDBusMessage call = QDBusMessage::createMethodCall(service, path, propertiesInterface, QStringLiteral("Set"));
    call << interface << name << QVariant::fromValue(QDBusVariant(value));
    bus.asyncCall(call);
}

} // namespace

SystemStatus::SystemStatus(vela::bluetooth::Bluetooth* bluetooth, UPowerBatteries* batteries, QObject* parent)
    : QObject(parent)
    , m_bluetooth(bluetooth)
{
    QDBusConnection system = QDBusConnection::systemBus();
    connect(this, &SystemStatus::networkChanged, this, &SystemStatus::airplaneChanged);
    connect(m_bluetooth, &vela::bluetooth::Bluetooth::changed, this, &SystemStatus::refreshBluetooth);
    refreshBluetooth();

    // --- Network: NetworkManager.
    system.connect(nm, nmPath, propertiesInterface, QStringLiteral("PropertiesChanged"), this,
        SLOT(onPropertiesChanged(QString, QVariantMap, QStringList)));
    m_networkReady = !system.isConnected();
    refreshNetwork();

    // --- Battery: the same snapshot used for system alerts.
    const bool ownBatteries = !batteries;
    if (ownBatteries) {
        batteries = new UPowerBatteries(system, this);
    }
    connect(batteries, &UPowerBatteries::powerChanged, this, [this, batteries] {
        m_power = batteries->powerState();
        emit batteryChanged();
    });
    m_power = batteries->powerState();
    if (ownBatteries) {
        batteries->start();
    }

    // --- Power profiles.
    system.connect(QStringLiteral("org.freedesktop.UPower.PowerProfiles"), QStringLiteral("/org/freedesktop/UPower/PowerProfiles"),
        propertiesInterface, QStringLiteral("PropertiesChanged"), this, SLOT(refreshPowerProfile()));
    refreshPowerProfile();
}

SystemStatus::~SystemStatus() = default;

// ---------------------------------------------------------------- network --

void SystemStatus::onPropertiesChanged(const QString& interface, const QVariantMap&, const QStringList&)
{
    if (interface == nm) {
        refreshNetwork();
    }
}

void SystemStatus::refreshNetwork()
{
    const int generation = ++m_networkGeneration;
    QDBusConnection system = QDBusConnection::systemBus();
    asyncGetAll(system, nm, nmPath, nm, this, [this, system, generation](std::optional<QVariantMap> props) {
        if (generation != m_networkGeneration) {
            return;
        }
        m_networkReady = true;
        const auto deferred = std::exchange(m_deferredWifi, std::nullopt);
        if (!props) {
            m_wifiRequest.cancel();
            m_networkConnected = false;
            m_wifiEnabled = false;
            m_wifiAvailable = false;
            m_networkName.clear();
            m_networkWireless = false;
            m_wifiStrength = 0;
            emit networkChanged();
            return;
        }
        const uint state = props->value(QStringLiteral("State")).toUInt();
        m_networkConnected = state >= 60; // NM_STATE_CONNECTED_SITE and above
        m_wifiEnabled = props->value(QStringLiteral("WirelessEnabled")).toBool();
        m_wifiRequest.reported(m_wifiEnabled);
        m_wifiAvailable = props->value(QStringLiteral("WirelessHardwareEnabled")).toBool();
        if (deferred && m_wifiAvailable && *deferred != m_wifiEnabled) {
            setWifiEnabled(*deferred);
        }
        const QDBusObjectPath primary =
            qvariant_cast<QDBusObjectPath>(props->value(QStringLiteral("PrimaryConnection")));
        if (primary.path().isEmpty() || primary.path() == QLatin1String("/")) {
            m_networkName.clear();
            m_networkWireless = false;
            m_wifiStrength = 0;
            emit networkChanged();
            return;
        }
        emit networkChanged();
        const QString activeInterface = nm + QStringLiteral(".Connection.Active");
        asyncGetAll(system, nm, primary.path(), activeInterface, this,
            [this, system, generation](std::optional<QVariantMap> active) {
                if (generation != m_networkGeneration) {
                    return;
                }
                if (!active) {
                    m_networkName.clear();
                    m_networkWireless = false;
                    m_wifiStrength = 0;
                    emit networkChanged();
                    return;
                }
                m_networkName = active->value(QStringLiteral("Id")).toString();
                const QString type = active->value(QStringLiteral("Type")).toString();
                m_networkWireless = type == QLatin1String("802-11-wireless");
                if (!m_networkWireless) {
                    m_wifiStrength = 0;
                    emit networkChanged();
                    return;
                }
                const QDBusObjectPath ap =
                    qvariant_cast<QDBusObjectPath>(active->value(QStringLiteral("SpecificObject")));
                if (ap.path().isEmpty() || ap.path() == QLatin1String("/")) {
                    m_wifiStrength = 0;
                    emit networkChanged();
                    return;
                }
                emit networkChanged();
                asyncGet(system, nm, ap.path(), nm + QStringLiteral(".AccessPoint"), QStringLiteral("Strength"), this,
                    [this, generation](std::optional<QVariant> strength) {
                        if (generation != m_networkGeneration) {
                            return;
                        }
                        m_wifiStrength = strength ? strength->toInt() : 0;
                        emit networkChanged();
                    });
            });
    });
}

void SystemStatus::setWifiEnabled(bool on)
{
    // Bluetooth can expose airplane mode before the first network snapshot.
    // Show the latest intent now, but time only the actual Set request.
    if (!m_networkReady) {
        m_deferredWifi = on;
        emit networkChanged();
        return;
    }
    const Requested::Id request = m_wifiRequest.ask(on);
    QDBusMessage call = QDBusMessage::createMethodCall(nm, nmPath, propertiesInterface, QStringLiteral("Set"));
    call << nm << QStringLiteral("WirelessEnabled") << QVariant::fromValue(QDBusVariant(on));
    auto* reply = new QDBusPendingCallWatcher(QDBusConnection::systemBus().asyncCall(call), this);
    connect(reply, &QDBusPendingCallWatcher::finished, this, [this, request](QDBusPendingCallWatcher* w) {
        w->deleteLater();
        if (w->isError()) {
            m_wifiRequest.refused(request);
        }
    });
}

QString SystemStatus::networkIcon() const
{
    if (!m_networkConnected) {
        return QStringLiteral("network-offline");
    }
    if (!m_networkWireless) {
        return QStringLiteral("network-wired");
    }
    return m_wifiStrength > 75 ? QStringLiteral("network-wireless-signal-excellent")
        : m_wifiStrength > 50  ? QStringLiteral("network-wireless-signal-good")
        : m_wifiStrength > 25  ? QStringLiteral("network-wireless-signal-ok")
                               : QStringLiteral("network-wireless-signal-weak");
}

// --------------------------------------------------------- airplane mode --

// Bluetooth counts when there is an adapter, or a blocked platform switch
// that turning it on unblocks (docs/bluetooth.md §6.3).
void SystemStatus::refreshBluetooth()
{
    if (m_bluetooth->running()) {
        m_bluetoothWasPresent = m_bluetooth->available() || m_bluetooth->platformBlocked();
        m_bluetoothWasPowered = m_bluetooth->powered();
    }
    emit airplaneChanged();
}

bool SystemStatus::airplaneMode() const
{
    // The daemon can restart without switching BlueZ's radio off. Until the
    // new owner reports its state, do not mistake unknown for powered-off.
    const bool bluetooth = m_bluetooth->running()
        ? (m_bluetooth->available() || m_bluetooth->platformBlocked()) : m_bluetoothWasPresent;
    const bool powered = m_bluetooth->running() ? m_bluetooth->powered() : m_bluetoothWasPowered;
    const bool wifi = m_wifiAvailable || m_deferredWifi.has_value();
    return (!wifi || !wifiEnabled()) && (!bluetooth || !powered) && (wifi || bluetooth);
}

void SystemStatus::setAirplaneMode(bool on)
{
    if (!m_networkReady || m_wifiAvailable) {
        setWifiEnabled(!on);
    }
    if (m_bluetooth->powered() == on) {
        m_bluetooth->setPowered(!on);
    }
}

// ----------------------------------------------------------------- battery --

int SystemStatus::batteryPercent() const
{
    const double percent = m_power.battery.percentage;
    return percent >= 0 && percent <= 100 ? int(std::lround(percent)) : -1;
}

QString SystemStatus::batteryIconName() const
{
    const int percent = batteryPercent();
    if (percent < 0) {
        return QStringLiteral("battery-missing-symbolic|battery-missing");
    }
    // A full pack can be offline. Only use its charged icon with confirmed line power.
    const bool fullOnAC =
        m_power.battery.state == BatteryReading::State::FullyCharged && m_power.shown == PowerSource::PluggedIn;
    return vela::battery::iconName(percent, batteryCharging() || fullOnAC);
}

// Only what the other label doesn't already say: "Charging" needs no
// "Plugged in", and "On battery" no "Discharging".
QString SystemStatus::powerSourceLabel() const
{
    using State = BatteryReading::State;
    const State state = m_power.battery.state;
    switch (m_power.shown) {
    case PowerSource::Battery: return QString::fromLatin1(QT_TR_NOOP("On battery"));
    case PowerSource::PluggedIn:
        return state == State::Charging || state == State::FullyCharged ? QString()
                                                                        : QString::fromLatin1(QT_TR_NOOP("Plugged in"));
    case PowerSource::Unknown: return {};
    }
    Q_UNREACHABLE();
}

QString SystemStatus::batteryStateLabel() const
{
    using State = BatteryReading::State;
    const bool onBattery = m_power.shown == PowerSource::Battery;
    switch (m_power.battery.state) {
    case State::Charging: return QString::fromLatin1(QT_TR_NOOP("Charging"));
    case State::Discharging: return onBattery ? QString() : QString::fromLatin1(QT_TR_NOOP("Discharging"));
    case State::Empty: return QString::fromLatin1(QT_TR_NOOP("Empty"));
    case State::FullyCharged: return onBattery ? QString() : QString::fromLatin1(QT_TR_NOOP("Fully charged"));
    case State::PendingCharge: return QString::fromLatin1(QT_TR_NOOP("Charging paused"));
    case State::PendingDischarge: return onBattery ? QString() : QString::fromLatin1(QT_TR_NOOP("Discharging paused"));
    case State::Unknown:
        return m_power.shown == PowerSource::Unknown ? QString::fromLatin1(QT_TR_NOOP("Battery state unknown"))
                                                     : QString();
    }
    Q_UNREACHABLE();
}

// ---------------------------------------------------------- power profiles --

void SystemStatus::refreshPowerProfile()
{
    const int generation = ++m_powerProfileGeneration;
    const QString service = QStringLiteral("org.freedesktop.UPower.PowerProfiles");
    const QString path = QStringLiteral("/org/freedesktop/UPower/PowerProfiles");
    asyncGetAll(QDBusConnection::systemBus(), service, path, service, this,
        [this, generation](std::optional<QVariantMap> props) {
            if (generation != m_powerProfileGeneration) {
                return;
            }
            m_powerProfiles.clear();
            if (!props || !props->contains(QStringLiteral("ActiveProfile"))) {
                m_powerProfilesAvailable = false;
                m_powerProfile.clear();
                emit powerProfileChanged();
                return;
            }
            m_powerProfilesAvailable = true;
            m_powerProfile = props->value(QStringLiteral("ActiveProfile")).toString();
            // The offered profiles: aa{sv}, each with the "Profile" key.
            const QDBusArgument list = props->value(QStringLiteral("Profiles")).value<QDBusArgument>();
            if (list.currentType() == QDBusArgument::ArrayType) {
                list.beginArray();
                while (!list.atEnd()) {
                    QVariantMap entry;
                    list >> entry;
                    m_powerProfiles << entry.value(QStringLiteral("Profile")).toString();
                }
                list.endArray();
            }
            emit powerProfileChanged();
        });
}

void SystemStatus::setPowerSaver(bool on)
{
    setPowerProfile(on ? QStringLiteral("power-saver") : QStringLiteral("balanced"));
}

void SystemStatus::setPowerProfile(const QString& profile)
{
    dbusSet(QDBusConnection::systemBus(), QStringLiteral("org.freedesktop.UPower.PowerProfiles"),
        QStringLiteral("/org/freedesktop/UPower/PowerProfiles"), QStringLiteral("org.freedesktop.UPower.PowerProfiles"),
        QStringLiteral("ActiveProfile"), profile);
}

#include "moc_systemstatus.cpp"
