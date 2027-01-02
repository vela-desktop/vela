// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QDBusConnection>
#include <QObject>
#include <QStringList>
#include <QVariantList>

#include <functional>

// System > About, like Windows: the device specifications (name, processor,
// RAM, graphics card...) and the operating system's, and "Rename this PC"
// (systemd-hostnamed, polkit asks for the password).
class About : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString hostname READ hostname NOTIFY hostnameChanged)
    Q_PROPERTY(QString userName READ userName CONSTANT) // the full name, otherwise the login
    // [{label, value}]
    Q_PROPERTY(QVariantList device READ device NOTIFY detailsChanged)
    Q_PROPERTY(QVariantList system READ system NOTIFY detailsChanged)
    Q_PROPERTY(QString model READ model NOTIFY hostChanged) // "Micro-Star MS-7E49", if the firmware says so
    Q_PROPERTY(QString chassisIcon READ chassisIcon NOTIFY hostChanged)

public:
    using GraphicsQuery = std::function<void(QObject* owner, std::function<void(QStringList)> done)>;

    explicit About(QObject* parent = nullptr);
    About(const QDBusConnection& bus, GraphicsQuery graphicsQuery, QObject* parent = nullptr);

    QString hostname() const { return m_hostname; }
    QString userName() const;
    QVariantList device();
    QVariantList system();
    QString model() const { return m_model; }
    QString chassisIcon() const { return m_chassisIcon; }

    // Populate Device/System specifications and query GPUs asynchronously.
    // Called when AboutPage opens so startup never probes PCI devices.
    Q_INVOKABLE void loadDetails() { ensureDetails(true); }
    Q_INVOKABLE void rename(const QString& name);
    // The specifications as text, for "Copy".
    Q_INVOKABLE QString asText();

signals:
    void hostnameChanged();
    void hostChanged();
    void detailsChanged();
    void renameFailed(const QString& message);

private:
    void fetchHost();
    void ensureDetails(bool notify);
    void rebuildDevice();

    QDBusConnection m_bus;
    GraphicsQuery m_graphicsQuery;
    QString m_hostname;
    QString m_cpu;
    QString m_memory;
    QString m_machineId;
    QStringList m_gpus;
    QVariantList m_device;
    QVariantList m_system;
    QString m_model;
    QString m_chassisIcon = QStringLiteral("computer");
    bool m_staticHostnameKnown = false;
    bool m_detailsLoaded = false;
};
