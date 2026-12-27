// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// One observer for the system's power source, charge and battery alerts.
// Follow the daemon, DisplayDevice and physical devices on the same bus.
// Signals trigger asynchronous reads. A new read, rescan or owner change
// invalidates older replies.

#include "powerstate.h"

#include <QDBusConnection>
#include <QDBusContext>
#include <QDBusObjectPath>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <QVariantMap>

class QDBusServiceWatcher;

class UPowerBatteries : public QObject, protected QDBusContext {
    Q_OBJECT

public:
    explicit UPowerBatteries(const QDBusConnection& bus = QDBusConnection::systemBus(), QObject* parent = nullptr);
    ~UPowerBatteries() override;

    // Starts following UPower; the readings come as signals.
    void start();
    const PowerState& powerState() const { return m_power; }
    void rescan();

    // A device's properties (org.freedesktop.UPower.Device) as a reading.
    static BatteryReading read(const QString& path, const QVariantMap& properties);
    // Excluded from individual alerts, still needed for the system snapshot.
    static bool ignored(const QString& path, const QVariantMap& properties);
    // The identity of a device: its vendor and serial, its native path, or
    // its object path (§4.3).
    static QString identity(const QString& path, const QVariantMap& properties);

    static const QString displayDevice;

Q_SIGNALS:
    void powerChanged();
    void changed(const BatteryReading& reading);
    void removed(const QString& id);

private Q_SLOTS:
    void deviceAdded(const QDBusObjectPath& path);
    void deviceRemoved(const QDBusObjectPath& path);
    void propertiesChanged(const QString& interface, const QVariantMap& changed, const QStringList& invalidated);
    void prepareForSleep(bool sleeping);

private:
    struct Device {
        quint64 request = 0; // the last read asked, unique across devices
        QString id; // fixed at the first reading, for as long as it stays
        QVariantMap properties;
        bool current = false;
        int failures = 0; // reads failed in a row
    };

    void enumerate();
    void addDevice(const QString& path);
    void removeDevice(const QString& path);
    void refresh(const QString& path);
    void resetDevices();
    void keepShown();
    void invalidateSource();
    void updatePower();

    QDBusConnection m_bus;
    QDBusServiceWatcher* m_serviceWatcher = nullptr;
    QHash<QString, Device> m_devices;
    QSet<QString> m_inventoryChanges;
    bool m_enumerated = false;
    int m_enumerationFailures = 0;
    PowerState m_power;
    PowerSource m_candidate = PowerSource::Unknown;
    QTimer m_settle;
    QTimer m_forget;
    QTimer m_recheck;
    int m_conflicts = 0;
    quint64 m_generation = 0;
    quint64 m_requests = 0;
};
