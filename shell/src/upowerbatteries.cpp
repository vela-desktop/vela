// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "upowerbatteries.h"

#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusServiceWatcher>
#include <QTimer>

#include <cmath>
#include <utility>

namespace {

const QString service = QStringLiteral("org.freedesktop.UPower");
const QString root = QStringLiteral("/org/freedesktop/UPower");
const QString deviceInterface = QStringLiteral("org.freedesktop.UPower.Device");
const QString propertiesInterface = QStringLiteral("org.freedesktop.DBus.Properties");

// A read that fails (UPower busy, a timeout) is asked again, a little later
// each time, a few times at most.
constexpr int retries = 3;
constexpr int retryDelayMs = 1000;

// UPower's Type, State, BatteryLevel and WarningLevel values.
enum Type : uint { Unknown = 0, LinePower = 1, Battery = 2, Ups = 3 };
enum Level : uint { LevelUnknown = 0, LevelNone = 1, WarningDischarging = 2, LevelLow = 3, LevelCritical = 4, LevelAction = 5 };

// Do not mistake a partial GetAll for an unplug or for a peripheral.
bool usable(const QString& path, const QVariantMap& properties)
{
    const auto flag = [&](const char* name) { return upowerProperty(properties, name).typeId() == QMetaType::Bool; };
    if (path == root) {
        return flag("OnBattery");
    }
    const QVariant type = upowerProperty(properties, "Type");
    if (type.typeId() != QMetaType::UInt) {
        return false;
    }
    if (type.toUInt() == LinePower) {
        return flag("Online");
    }
    return type.toUInt() != Battery
        || (flag("IsPresent") && (path == UPowerBatteries::displayDevice || flag("PowerSupply")));
}

} // namespace

const QString UPowerBatteries::displayDevice = QStringLiteral("/org/freedesktop/UPower/devices/DisplayDevice");

UPowerBatteries::UPowerBatteries(const QDBusConnection& bus, QObject* parent)
    : QObject(parent)
    , m_bus(bus)
{
    m_settle.setSingleShot(true);
    m_settle.setTimerType(Qt::PreciseTimer);
    m_settle.setInterval(1000);
    connect(&m_settle, &QTimer::timeout, this, [this] {
        m_conflicts = 0;
        m_power.source = m_candidate;
        Q_EMIT powerChanged();
    });
    // A source being checked again keeps its name for a while: "unknown" for
    // the second a charger takes to settle says nothing true.
    m_forget.setSingleShot(true);
    m_forget.setInterval(3000);
    connect(&m_forget, &QTimer::timeout, this, [this] {
        m_power.shown = PowerSource::Unknown;
        Q_EMIT powerChanged();
    });
    m_recheck.setSingleShot(true);
    connect(&m_recheck, &QTimer::timeout, this, [this] {
        const bool usePacks = upowerProperty(m_devices.value(displayDevice).properties, "Type").toUInt() == Ups;
        for (auto it = m_devices.cbegin(); it != m_devices.cend(); ++it) {
            const uint type = upowerProperty(it->properties, "Type").toUInt();
            if (it.key() == root || it.key() == displayDevice || type == LinePower
                || (usePacks && type == Battery && it->id.isEmpty())) {
                refresh(it.key());
            }
        }
    });
}

UPowerBatteries::~UPowerBatteries() = default;

void UPowerBatteries::start()
{
    if (m_serviceWatcher) {
        return;
    }
    m_serviceWatcher = new QDBusServiceWatcher(service, m_bus, QDBusServiceWatcher::WatchForOwnerChange, this);
    connect(m_serviceWatcher, &QDBusServiceWatcher::serviceOwnerChanged, this,
        [this](const QString&, const QString&, const QString& newOwner) {
            resetDevices();
            if (!newOwner.isEmpty()) {
                rescan();
            }
        });
    m_bus.connect(service, root, service, QStringLiteral("DeviceAdded"), this, SLOT(deviceAdded(QDBusObjectPath)));
    m_bus.connect(service, root, service, QStringLiteral("DeviceRemoved"), this, SLOT(deviceRemoved(QDBusObjectPath)));
    // Install the match before enumeration. It also covers a device that
    // appears while EnumerateDevices is in flight.
    m_bus.connect(service, QString(), propertiesInterface, QStringLiteral("PropertiesChanged"), this,
        SLOT(propertiesChanged(QString, QVariantMap, QStringList)));
    m_bus.connect(QStringLiteral("org.freedesktop.login1"), QStringLiteral("/org/freedesktop/login1"),
        QStringLiteral("org.freedesktop.login1.Manager"), QStringLiteral("PrepareForSleep"), this,
        SLOT(prepareForSleep(bool)));
    rescan();
}

QString UPowerBatteries::identity(const QString& path, const QVariantMap& properties)
{
    const QString serial = upowerProperty(properties, "Serial").toString();
    if (!serial.isEmpty()) {
        // A device's object path can change when it reconnects
        // (hidpp_battery_0, then _1); its serial doesn't.
        return QStringLiteral("serial:%1:%2").arg(upowerProperty(properties, "Vendor").toString(), serial);
    }
    const QString native = upowerProperty(properties, "NativePath").toString();
    return native.isEmpty() ? QStringLiteral("path:") + path : QStringLiteral("native:") + native;
}

bool UPowerBatteries::ignored(const QString& path, const QVariantMap& properties)
{
    if (path == displayDevice) {
        return false;
    }
    const uint type = upowerProperty(properties, "Type").toUInt();
    // Publish a single system reading, even when a UPS occupies DisplayDevice.
    const QVariant supply = upowerProperty(properties, "PowerSupply");
    return type == LinePower || type == Ups || supply.toBool()
        || (type == Battery && supply.typeId() != QMetaType::Bool);
}

BatteryReading UPowerBatteries::read(const QString& path, const QVariantMap& properties)
{
    BatteryReading reading;
    reading.system = path == displayDevice;
    reading.id = reading.system ? QStringLiteral("system") : identity(path, properties);
    reading.name = upowerProperty(properties, "Model").toString().trimmed();
    reading.type = upowerProperty(properties, "Type").toUInt();

    const QVariant isPresent = upowerProperty(properties, "IsPresent");
    if (reading.system) {
        // A desktop's DisplayDevice is there too, of unknown type, not present.
        reading.present = reading.type == Battery && isPresent.toBool();
    } else {
        // IsPresent only means something for a battery bay: Bluetooth
        // headsets leave it false while reporting their charge.
        reading.present = reading.type != Unknown && !(reading.type == Battery && isPresent.isValid() && !isPresent.toBool());
    }

    const uint state = upowerProperty(properties, "State").toUInt();
    if (state <= static_cast<uint>(BatteryReading::State::PendingDischarge)) {
        reading.setState(static_cast<BatteryReading::State>(state));
    }

    bool valid = false;
    const double percentage = upowerProperty(properties, "Percentage").toDouble(&valid);
    if (valid && std::isfinite(percentage) && percentage >= 0.0 && percentage <= 100.0) {
        reading.percentage = percentage;
    }

    // UPower's WarningLevel already weighs the coarse BatteryLevel and its
    // own thresholds (UPower.conf). A coarse level of Unknown, though, is
    // never trusted: its percentage is a guess ("should be ignored").
    const QVariant batteryLevel = upowerProperty(properties, "BatteryLevel");
    const QVariant warning = upowerProperty(properties, "WarningLevel");
    if (batteryLevel.isValid() && batteryLevel.toUInt() == LevelUnknown) {
        reading.warning = BatteryReading::Warning::Unknown;
    } else if (warning.isValid()) {
        switch (warning.toUInt()) {
        case LevelNone:
        case WarningDischarging: reading.warning = BatteryReading::Warning::None; break;
        case LevelLow: reading.warning = BatteryReading::Warning::Low; break;
        case LevelCritical:
        case LevelAction: reading.warning = BatteryReading::Warning::Critical; break;
        default: reading.warning = BatteryReading::Warning::Unknown; break;
        }
    }
    // A device with a coarse level has no percentage at all: UPower's is
    // made up from the level ("should be ignored") and never shown.
    const bool coarse = batteryLevel.isValid() && batteryLevel.toUInt() != LevelNone;
    if (!reading.system && coarse) {
        reading.percentage = -1;
    }
    // A peripheral just connected can say 0% before its first real reading.
    if (!reading.system && !coarse && reading.percentage == 0.0 && !reading.discharging) {
        reading.warning = BatteryReading::Warning::Unknown;
        reading.percentage = -1;
    }
    return reading;
}

void UPowerBatteries::prepareForSleep(bool sleeping)
{
    if (!sleeping) {
        rescan();
    }
}

void UPowerBatteries::rescan()
{
    ++m_generation;
    m_enumerated = false;
    m_inventoryChanges.clear();
    m_enumerationFailures = 0;
    m_conflicts = 0;
    invalidateSource();
    for (Device& device : m_devices) {
        device.current = false;
        device.failures = 0;
    }
    if (m_power.battery.present) {
        // Settings can change before the fresh reading arrives. The alert
        // engine must not re-evaluate the old percentage in that interval.
        Q_EMIT removed(m_power.battery.id);
        m_power.battery = PowerState {}.battery;
        Q_EMIT powerChanged();
    }
    // DisplayDevice is not enumerated. Read it independently so a failed
    // inventory cannot suppress an otherwise valid charge or critical alert.
    addDevice(root);
    addDevice(displayDevice);
    enumerate();
}

void UPowerBatteries::enumerate()
{
    const quint64 generation = m_generation;
    m_inventoryChanges.clear();
    const QDBusMessage call = QDBusMessage::createMethodCall(service, root, service, QStringLiteral("EnumerateDevices"));
    auto* watcher = new QDBusPendingCallWatcher(m_bus.asyncCall(call), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, generation] {
        const QDBusPendingReply<QList<QDBusObjectPath>> reply = *watcher;
        watcher->deleteLater();
        if (generation != m_generation) {
            return;
        }
        if (reply.isError()) {
            if (++m_enumerationFailures <= retries) {
                QTimer::singleShot(retryDelayMs * m_enumerationFailures, this, [this, generation] {
                    if (generation == m_generation) {
                        enumerate();
                    }
                });
            }
            return;
        }
        // A signal during enumeration is newer than the list. Never restore
        // a removed path or discard a new instance at a reused path.
        QSet<QString> missing;
        for (auto it = m_devices.cbegin(); it != m_devices.cend(); ++it) {
            if (it.key() != root && it.key() != displayDevice && !m_inventoryChanges.contains(it.key())) {
                missing.insert(it.key());
            }
        }
        for (const QDBusObjectPath& path : reply.value()) {
            if (path.path() != root && path.path() != displayDevice && !m_inventoryChanges.contains(path.path())) {
                missing.remove(path.path());
                addDevice(path.path());
            }
        }
        for (const QString& path : std::as_const(missing)) {
            removeDevice(path);
        }
        m_inventoryChanges.clear();
        m_enumerated = true;
        updatePower();
    });
}

void UPowerBatteries::deviceAdded(const QDBusObjectPath& path)
{
    if (!m_enumerated) {
        m_inventoryChanges.insert(path.path());
    }
    invalidateSource();
    addDevice(path.path());
}

void UPowerBatteries::deviceRemoved(const QDBusObjectPath& path)
{
    if (!m_enumerated) {
        m_inventoryChanges.insert(path.path());
    }
    removeDevice(path.path());
    updatePower();
}

void UPowerBatteries::addDevice(const QString& path)
{
    if (path.isEmpty()) {
        return;
    }
    m_devices[path].current = false;
    refresh(path);
}

void UPowerBatteries::removeDevice(const QString& path)
{
    auto it = m_devices.find(path);
    if (it == m_devices.end()) {
        return;
    }
    const QString id = it->id;
    m_devices.erase(it);
    if (!id.isEmpty()) {
        Q_EMIT removed(id);
    }
}

void UPowerBatteries::resetDevices()
{
    ++m_generation; // replies from the previous UPower are dropped
    m_settle.stop();
    m_recheck.stop();
    m_candidate = PowerSource::Unknown;
    m_enumerated = false;
    m_inventoryChanges.clear();
    const QStringList paths = m_devices.keys();
    for (const QString& path : paths) {
        removeDevice(path);
    }
    if (m_power.battery.present) {
        Q_EMIT removed(m_power.battery.id);
    }
    m_forget.stop();
    m_power.source = m_power.shown = PowerSource::Unknown;
    m_power.battery = PowerState {}.battery;
    Q_EMIT powerChanged();
}

void UPowerBatteries::keepShown()
{
    if (m_power.shown != PowerSource::Unknown && !m_forget.isActive()) {
        m_forget.start();
    }
}

void UPowerBatteries::invalidateSource()
{
    m_settle.stop();
    m_recheck.stop();
    m_candidate = PowerSource::Unknown;
    keepShown();
    if (m_power.source != PowerSource::Unknown) {
        m_power.source = PowerSource::Unknown;
        Q_EMIT powerChanged();
    }
}

void UPowerBatteries::propertiesChanged(
    const QString& interface, const QVariantMap& changed, const QStringList& invalidated)
{
    if (!calledFromDBus()) {
        return;
    }
    const QString path = message().path();
    auto it = m_devices.find(path);
    if (it == m_devices.end() || interface != (path == root ? service : deviceInterface)) {
        return;
    }
    const auto touched = [&](const QString& name) {
        return invalidated.contains(name)
            || (changed.contains(name) && changed.value(name) != it->properties.value(name));
    };
    if (path == root && it->current && !touched(QStringLiteral("OnBattery"))) {
        return;
    }
    // A newer signal can undo a pending change before its GetAll returns.
    // Always supersede the outstanding read even when the value is back to
    // the one we last published.
    const bool mayCharge = m_candidate == PowerSource::Battery && touched(QStringLiteral("State"))
        && (invalidated.contains(QStringLiteral("State"))
            || upowerProperty(changed, "State").toUInt() == static_cast<uint>(BatteryReading::State::Charging));
    if (path == root || touched(QStringLiteral("Type")) || touched(QStringLiteral("PowerSupply"))
        || (it->id.isEmpty()
            && (touched(QStringLiteral("Online")) || touched(QStringLiteral("IsPresent")) || mayCharge))) {
        it->current = false;
        invalidateSource(); // before the reply, even if another device answers first
    }
    refresh(path);
}

void UPowerBatteries::updatePower()
{
    QList<QVariantMap> devices;
    bool complete = m_enumerated;
    bool hasLine = false;
    for (auto it = m_devices.cbegin(); it != m_devices.cend(); ++it) {
        if (it.key() == root || it.key() == displayDevice || (!it->id.isEmpty() && it->current)) {
            continue;
        }
        complete &= it->current;
        hasLine |= upowerProperty(it->properties, "Type").toUInt() == LinePower;
        devices.append(it->properties);
    }
    const Device daemon = m_devices.value(root);
    const Device display = m_devices.value(displayDevice);
    PowerState next =
        resolvePower(daemon.properties, display.current ? display.properties : QVariantMap(), devices, complete);
    // Keep the last known machine type during enumeration. A laptop
    // stays a laptop even with all of its packs temporarily removed.
    if (next.machine == MachineType::Unknown || m_power.machine == MachineType::Laptop) {
        next.machine = m_power.machine;
    }
    if (!complete) {
        next.packCount = m_power.packCount;
    }
    if (!daemon.current || !display.current) {
        next.source = PowerSource::Unknown;
    }
    // A contradictory snapshot may be the last signal in a negotiation.
    // Only re-read relevant endpoints and never poll an idle desktop.
    if (complete && daemon.current && display.current && hasLine && next.packCount > 0
        && next.source == PowerSource::Unknown) {
        if (!m_recheck.isActive() && m_conflicts < retries) {
            m_recheck.start(++m_conflicts * retryDelayMs);
        }
    } else {
        m_recheck.stop();
    }
    // Charge and alerts update immediately. Only the source must remain
    // stable through USB-C negotiation. Unrelated readings cannot extend it.
    if (next.source != m_candidate) {
        m_candidate = next.source;
        m_settle.stop();
        if (m_candidate != PowerSource::Unknown) {
            m_settle.start();
        }
    }
    next.shown = next.source;
    if (next.shown != PowerSource::Unknown) {
        m_forget.stop();
    } else {
        next.shown = m_power.shown;
        keepShown();
    }
    if (m_settle.isActive()) {
        next.source = PowerSource::Unknown;
    }
    if (next == m_power) {
        return;
    }
    const bool batteryChanged = next.battery != m_power.battery;
    m_power = next;
    if (batteryChanged) {
        if (next.battery.present) {
            Q_EMIT changed(next.battery);
        } else {
            Q_EMIT removed(next.battery.id);
        }
    }
    Q_EMIT powerChanged();
}

void UPowerBatteries::refresh(const QString& path)
{
    auto it = m_devices.find(path);
    if (it == m_devices.end()) {
        return;
    }
    // Numbered across devices: a device removed and added again at the same
    // path doesn't take a number its previous self is still waiting on.
    const quint64 request = it->request = ++m_requests;
    const quint64 generation = m_generation;
    QDBusMessage call = QDBusMessage::createMethodCall(service, path, propertiesInterface, QStringLiteral("GetAll"));
    call << (path == root ? service : deviceInterface);
    auto* watcher = new QDBusPendingCallWatcher(m_bus.asyncCall(call), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, path, request, generation] {
        const QDBusPendingReply<QVariantMap> reply = *watcher;
        watcher->deleteLater();
        auto it = m_devices.find(path);
        if (generation != m_generation || it == m_devices.end() || it->request != request) {
            return;
        }
        if (reply.isError() || !usable(path, reply.value())) {
            if (it->id.isEmpty() || !it->current) {
                it->current = false;
                updatePower();
            }
            if (++it->failures <= retries) {
                QTimer::singleShot(retryDelayMs * it->failures, this, [this, path, request, generation] {
                    // Unless it went, or was read again meanwhile.
                    if (auto it = m_devices.find(path);
                        generation == m_generation && it != m_devices.end() && it->request == request) {
                        refresh(path);
                    }
                });
            }
            return;
        }
        it->failures = 0;
        const bool knownPeripheral = it->current && !it->id.isEmpty();
        it->properties = reply.value();
        it->current = true;
        if (path == root || path == displayDevice || ignored(path, it->properties)) {
            if (!it->id.isEmpty()) {
                const QString previous = std::exchange(it->id, {});
                Q_EMIT removed(previous);
            }
            updatePower();
            return;
        }
        BatteryReading reading = read(path, it->properties);
        if (it->id.isEmpty()) {
            it->id = reading.id;
        }
        reading.id = it->id; // a serial seen later doesn't change who it is
        Q_EMIT changed(reading);
        if (!knownPeripheral) {
            updatePower();
        }
    });
}

#include "moc_upowerbatteries.cpp"
