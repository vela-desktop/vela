// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QDBusConnection>
#include <QObject>
#include <QStringList>

class QDBusPendingCallWatcher;

// Time & language > Date & time, with systemd-timedated: time zone and
// automatic sync (NTP). Changing them asks for the password (polkit).
class DateTime : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool available READ available NOTIFY changed)
    Q_PROPERTY(QString timezone READ timezone NOTIFY changed)
    Q_PROPERTY(bool ntp READ ntp NOTIFY changed)
    Q_PROPERTY(bool canNtp READ canNtp NOTIFY changed)
    Q_PROPERTY(QStringList timezones READ timezones CONSTANT)

public:
    explicit DateTime(QObject* parent = nullptr);
    explicit DateTime(const QDBusConnection& bus, QObject* parent = nullptr);

    bool available() const { return m_available; }
    QString timezone() const { return m_timezone; }
    bool ntp() const { return m_ntp; }
    bool canNtp() const { return m_canNtp; }
    QStringList timezones() const;

    Q_INVOKABLE void refresh();
    Q_INVOKABLE void setNtp(bool on);
    Q_INVOKABLE void setTimezone(const QString& zone);
    // The zone with its UTC offset: "(UTC+01:00) Europe/Rome".
    Q_INVOKABLE QString describe(const QString& zone) const;

signals:
    void changed();

private:
    QDBusPendingCallWatcher* call(const QString& method, const QVariantList& arguments);

    QDBusConnection m_bus;
    quint64 m_generation = 0;
    QDBusPendingCallWatcher* m_ntpWrite = nullptr;
    QDBusPendingCallWatcher* m_timezoneWrite = nullptr;
    bool m_available = false;
    QString m_timezone;
    bool m_ntp = false;
    bool m_canNtp = false;
};
