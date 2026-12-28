// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusVariant>
#include <QVariantMap>

#include <utility>

namespace vela::dbus {

inline constexpr QLatin1StringView propertiesInterface("org.freedesktop.DBus.Properties");

// The receiver owns the watcher and cancels delivery on destruction.
// Each caller decides how to handle errors and superseded requests.
template <typename Result, typename Callback> void watch(QObject* receiver, const QDBusPendingCall& call, Callback done)
{
    auto* watcher = new QDBusPendingCallWatcher(call, receiver);
    QObject::connect(watcher, &QDBusPendingCallWatcher::finished, receiver,
        [done = std::move(done)](QDBusPendingCallWatcher* watcher) {
            const QDBusPendingReply<Result> reply = *watcher;
            watcher->deleteLater();
            done(reply);
        });
}

template <typename Callback>
void getAll(QObject* receiver, const QDBusConnection& bus, const QString& service, const QString& path,
    const QString& interface, Callback done)
{
    auto call = QDBusMessage::createMethodCall(service, path, propertiesInterface, QStringLiteral("GetAll"));
    call << interface;
    watch<QVariantMap>(receiver, bus.asyncCall(call), std::move(done));
}

template <typename Callback>
void get(QObject* receiver, const QDBusConnection& bus, const QString& service, const QString& path,
    const QString& interface, const QString& name, Callback done)
{
    auto call = QDBusMessage::createMethodCall(service, path, propertiesInterface, QStringLiteral("Get"));
    call << interface << name;
    watch<QDBusVariant>(receiver, bus.asyncCall(call), std::move(done));
}

} // namespace vela::dbus
