// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "batteryalerts.h"

#include <QList>
#include <QVariantMap>

enum class PowerSource { Unknown, Battery, PluggedIn };
enum class MachineType { Unknown, Laptop, Desktop };

struct PowerState {
    MachineType machine = MachineType::Unknown;
    PowerSource source = PowerSource::Unknown; // settled, what the policy follows
    PowerSource shown = PowerSource::Unknown; // what the desktop says, at once
    BatteryReading battery { .id = QStringLiteral("system"), .name = {}, .system = true, .present = false };
    int packCount = 0;
    bool operator==(const PowerState&) const = default;
};

QVariant upowerProperty(const QVariantMap& properties, const char* name);

// devices contains only enumerated physical devices. Until the inventory
// is complete a confirmed DisplayDevice reading can still be shown.
PowerState resolvePower(
    const QVariantMap& root, const QVariantMap& display, const QList<QVariantMap>& devices, bool complete);
