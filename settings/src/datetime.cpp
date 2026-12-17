// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "datetime.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDateTime>
#include <QTimeZone>
#include <QVariantMap>

namespace {

const QString timedated = QStringLiteral("org.freedesktop.timedate1");
const QString timedatedPath = QStringLiteral("/org/freedesktop/timedate1");
constexpr QLatin1StringView propertiesInterface("org.freedesktop.DBus.Properties");

} // namespace

DateTime::DateTime(QObject* parent)
    : DateTime(QDBusConnection::systemBus(), parent)
{
}

DateTime::DateTime(const QDBusConnection& bus, QObject* parent)
    : QObject(parent)
    , m_bus(bus)
    , m_timezone(QString::fromUtf8(QTimeZone::systemTimeZoneId()))
{
    // Read when Date & time opens (refresh()), not at startup, so opening
    // Settings never activates systemd-timedated synchronously.
}

void DateTime::refresh()
{
    const quint64 generation = ++m_generation;
    if (!m_bus.isConnected()) {
        m_ntpWrite = nullptr;
        m_timezoneWrite = nullptr;
        m_available = false;
        m_timezone = QString::fromUtf8(QTimeZone::systemTimeZoneId());
        m_ntp = false;
        m_canNtp = false;
        emit changed();
        return;
    }
    QDBusMessage getAll =
        QDBusMessage::createMethodCall(timedated, timedatedPath, propertiesInterface, QStringLiteral("GetAll"));
    getAll << timedated;
    auto* watcher = new QDBusPendingCallWatcher(m_bus.asyncCall(getAll), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, generation](QDBusPendingCallWatcher* w) {
        w->deleteLater();
        if (generation != m_generation) {
            return;
        }
        const QDBusPendingReply<QVariantMap> reply = *w;
        const QVariantMap props = reply.isError() ? QVariantMap() : reply.value();
        m_available = !reply.isError();
        // Reopening the page or finishing one write can refresh both fields
        // while the other is still waiting for authorization.
        if (!m_timezoneWrite) {
            m_timezone = props.value(QStringLiteral("Timezone")).toString();
            if (m_timezone.isEmpty()) {
                m_timezone = QString::fromUtf8(QTimeZone::systemTimeZoneId());
            }
        }
        if (!m_ntpWrite) {
            m_ntp = props.value(QStringLiteral("NTP")).toBool();
        }
        m_canNtp = props.value(QStringLiteral("CanNTP")).toBool();
        emit changed();
    });
}

QStringList DateTime::timezones() const
{
    QStringList out;
    for (const QByteArray& id : QTimeZone::availableTimeZoneIds()) {
        // Only "Continent/City" names, like timedatectl list-timezones.
        if (id.contains('/') && !id.startsWith("Etc/") && !id.startsWith("SystemV/") && !id.startsWith("posix/")
            && !id.startsWith("right/")) {
            out << QString::fromUtf8(id);
        }
    }
    return out;
}

QString DateTime::describe(const QString& zone) const
{
    const QTimeZone tz(zone.toUtf8());
    if (!tz.isValid()) {
        return zone;
    }
    const int offset = tz.offsetFromUtc(QDateTime::currentDateTimeUtc());
    const int hours = std::abs(offset) / 3600;
    const int minutes = std::abs(offset) % 3600 / 60;
    return QStringLiteral("(UTC%1%2:%3) %4")
        .arg(offset < 0 ? u'-' : u'+')
        .arg(hours, 2, 10, QLatin1Char('0'))
        .arg(minutes, 2, 10, QLatin1Char('0'))
        .arg(QString(zone).replace(u'_', u' '));
}

QDBusPendingCallWatcher* DateTime::call(const QString& method, const QVariantList& arguments)
{
    if (!m_bus.isConnected()) {
        refresh();
        return nullptr;
    }
    ++m_generation; // A read made before this request can no longer publish its snapshot.
    QDBusMessage message = QDBusMessage::createMethodCall(timedated, timedatedPath, timedated, method);
    message.setArguments(arguments);
    message.setInteractiveAuthorizationAllowed(true);
    auto* watcher = new QDBusPendingCallWatcher(m_bus.asyncCall(message, 120000), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher* w) {
        w->deleteLater();
        if (w == m_ntpWrite) {
            m_ntpWrite = nullptr;
        } else if (w == m_timezoneWrite) {
            m_timezoneWrite = nullptr;
        } else {
            return; // A newer request for this field superseded this one.
        }
        refresh(); // Reconcile success, refusal and timeout with the service.
    });
    return watcher;
}

void DateTime::setNtp(bool on)
{
    m_ntpWrite = call(QStringLiteral("SetNTP"), { on, true });
    if (m_ntpWrite) {
        m_ntp = on;
        emit changed();
    }
}

void DateTime::setTimezone(const QString& zone)
{
    m_timezoneWrite = call(QStringLiteral("SetTimezone"), { zone, true });
    if (m_timezoneWrite) {
        m_timezone = zone;
        emit changed();
    }
}
