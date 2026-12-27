// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "powerstate.h"

#include "upowerbatteries.h"

#include <QDBusVariant>

#include <cmath>
#include <optional>

QVariant upowerProperty(const QVariantMap& properties, const char* name)
{
    const QVariant property = properties.value(QString::fromLatin1(name));
    if (property.metaType().id() == qMetaTypeId<QDBusVariant>()) {
        return property.value<QDBusVariant>().variant();
    }
    return property;
}

namespace {

enum Type : uint { LinePower = 1, Battery = 2, Ups = 3 };
using State = BatteryReading::State;

// Missing or malformed booleans must not become an offline line supply.
template <typename T> std::optional<T> property(const QVariantMap& properties, const char* name)
{
    const QVariant value = upowerProperty(properties, name);
    if (value.isNull() || value.metaType() != QMetaType::fromType<T>()) {
        return std::nullopt;
    }
    return value.value<T>();
}

BatteryReading combinedPacks(const QList<const QVariantMap*>& packs)
{
    if (packs.size() == 1) {
        return UPowerBatteries::read(UPowerBatteries::displayDevice, *packs.first());
    }

    // A UPS may occupy DisplayDevice. Only a complete set of Wh readings
    // can replace its percentage. Never average pack percentages.
    BatteryReading result;
    double remaining = 0;
    double capacity = 0;
    bool valid = true;
    bool charging = false;
    bool discharging = false;
    bool unknown = false;
    for (const QVariantMap* pack : packs) {
        const auto energy = property<double>(*pack, "Energy");
        const auto full = property<double>(*pack, "EnergyFull");
        if (energy && full && *energy >= 0 && *full > 0 && *energy <= *full) {
            remaining += *energy;
            capacity += *full;
        } else {
            valid = false;
        }

        const BatteryReading reading = UPowerBatteries::read(UPowerBatteries::displayDevice, *pack);
        if (pack == packs.first()) result = reading;
        charging |= reading.state == State::Charging;
        discharging |= reading.state == State::Discharging;
        unknown |= reading.state == State::Unknown;
        if (result.state != reading.state) result.state = State::Unknown;
        if (result.warning != reading.warning) result.warning = BatteryReading::Warning::Unknown;
    }
    result.name.clear();
    result.percentage = valid && std::isfinite(capacity) ? remaining / capacity * 100 : -1;
    // One pack can supply power while the others are full or waiting.
    // Opposing flows give no net direction without reliable rates.
    if (!unknown && charging != discharging) {
        result.state = charging ? State::Charging : State::Discharging;
    }
    result.setState(result.state);
    return result;
}

} // namespace

PowerState resolvePower(
    const QVariantMap& root, const QVariantMap& display, const QList<QVariantMap>& devices, bool complete)
{
    PowerState result;
    QList<const QVariantMap*> packs;
    bool linesKnown = true;
    bool hasLine = false;
    bool online = false;
    for (const QVariantMap& device : devices) {
        const auto type = property<uint>(device, "Type");
        if (!type) {
            complete = false;
        } else if (*type == LinePower) {
            hasLine = true;
            const auto connected = property<bool>(device, "Online");
            if (!connected) linesKnown = false;
            if (connected == true) online = true;
        } else if (*type == Battery) {
            const auto present = property<bool>(device, "IsPresent");
            const auto supply = property<bool>(device, "PowerSupply");
            if (present == false || supply == false) continue;
            if (present && supply) {
                packs.append(&device);
            } else {
                complete = false;
            }
        }
    }
    result.packCount = packs.size();
    const auto displayType = property<uint>(display, "Type");
    const bool aggregate = displayType == Battery && property<bool>(display, "IsPresent") == true;
    if (!packs.isEmpty()) {
        result.machine = MachineType::Laptop;
    } else if (complete && displayType && !aggregate) {
        result.machine = MachineType::Desktop;
    }
    if (aggregate) {
        result.battery = UPowerBatteries::read(UPowerBatteries::displayDevice, display);
    } else if (displayType == Ups && complete && !packs.isEmpty()) {
        result.battery = combinedPacks(packs);
    }

    if (!complete || !linesKnown || packs.isEmpty()) return result;

    // OnBattery describes DisplayDevice, possibly a UPS. False alone
    // does not imply AC, e.g. a full pack with the charger unplugged.
    const auto onBattery = property<bool>(root, "OnBattery");
    if (online) {
        if (displayType == Ups || onBattery != true) result.source = PowerSource::PluggedIn;
    } else if ((hasLine || (aggregate && onBattery == true)) && result.battery.state != State::Charging) {
        result.source = PowerSource::Battery;
    }
    return result;
}
