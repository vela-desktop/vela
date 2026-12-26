// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "powerpolicy.h"
#include "updatescope.h"
#include "../portal/portalprobe.h"

#include <QDBusConnection>
#include <QFileSystemWatcher>
#include <QJsonObject>
#include <QLocalServer>
#include <QTimer>

class SleepGuard;
class UPowerBatteries;

class PowerController final : public QObject {
    Q_OBJECT
public:
    PowerController(
        SleepGuard* guard, UPowerBatteries* batteries, const QDBusConnection& bus, QObject* parent = nullptr);
    ~PowerController() override;

signals:
    void failure(const QString& reason);

private slots:
    void logindChanged(const QString& interface, const QVariantMap& changed, const QStringList& invalidated);

private:
    void snapshot(const QJsonObject& message);
    void watch();
    void refresh();
    void sync();
    void accept();
    void publish();
    void check();
    void checkFailed();
    void advance();
    bool ready() const;
    PowerPolicy::Source source() const;
    QByteArray ticket() const;

    SleepGuard* m_guard;
    UPowerBatteries* m_batteries;
    QDBusConnection m_bus;
    UpdateScope m_scopes;
    PortalProbe m_portal;
    PowerPolicy m_policy;
    QJsonObject m_state;
    QFileSystemWatcher m_files;
    QTimer m_reload;
    QTimer m_retry;
    QLocalServer m_server;
    QList<QLocalSocket*> m_clients;
    QByteArray m_sent;
    QByteArray m_checking;
    QByteArray m_authorized;
    QString m_version;
    qint64 m_policyId = 0;
    quint64 m_query = 0;
    int m_attempt = 0;
    int m_restart = 0;
    bool m_valid = false;
    bool m_havePolicy = false;
    bool m_canSuspend = false;
    bool m_systemBlocked = true;
    bool m_waitScope = false;
    bool m_reported = false;
};
