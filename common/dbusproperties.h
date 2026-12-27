// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// A D-Bus object's properties, read without waiting for the service:
//
//     vela::dbus::getAll(bus, service, path, interface, this,
//         [this](const std::optional<QVariantMap>& properties) { ... });
//
// The callback runs in the receiver's thread, unless the receiver is gone,
// always later than the call, with nothing if the service refused, didn't
// answer or isn't there, or without a bus. Replies can arrive after the
// service restarted or after a later call's: a caller that cares compares a
// generation of its own.

#include <QDBusConnection>
#include <QDBusError>
#include <QDBusMessage>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusVariant>
#include <QVariantMap>

#include <optional>
#include <utility>

namespace vela::dbus {

inline QDBusPendingCall askProperties(const QDBusConnection& bus, const QString& service, const QString& path,
    const QString& method, const QVariantList& arguments, int timeoutMs)
{
    if (!bus.isConnected()) {
        // Qt would never finish this one.
        return QDBusPendingCall::fromError(QDBusError(QDBusError::Disconnected, QStringLiteral("No bus")));
    }
    QDBusMessage call =
        QDBusMessage::createMethodCall(service, path, QStringLiteral("org.freedesktop.DBus.Properties"), method);
    call.setArguments(arguments);
    return bus.asyncCall(call, timeoutMs);
}

template <typename Callback>
void getAll(const QDBusConnection& bus, const QString& service, const QString& path, const QString& interface,
    QObject* receiver, Callback&& callback, int timeoutMs = -1)
{
    auto* watcher = new QDBusPendingCallWatcher(
        askProperties(bus, service, path, QStringLiteral("GetAll"), { interface }, timeoutMs), receiver);
    QObject::connect(watcher, &QDBusPendingCallWatcher::finished, receiver,
        [callback = std::forward<Callback>(callback)](QDBusPendingCallWatcher* w) {
            w->deleteLater();
            const QDBusPendingReply<QVariantMap> reply = *w;
            callback(reply.isError() ? std::optional<QVariantMap>() : std::optional<QVariantMap>(reply.value()));
        });
}

template <typename Callback>
void get(const QDBusConnection& bus, const QString& service, const QString& path, const QString& interface,
    const QString& name, QObject* receiver, Callback&& callback, int timeoutMs = -1)
{
    auto* watcher = new QDBusPendingCallWatcher(
        askProperties(bus, service, path, QStringLiteral("Get"), { interface, name }, timeoutMs), receiver);
    QObject::connect(watcher, &QDBusPendingCallWatcher::finished, receiver,
        [callback = std::forward<Callback>(callback)](QDBusPendingCallWatcher* w) {
            w->deleteLater();
            const QDBusPendingReply<QDBusVariant> reply = *w;
            callback(reply.isError() ? std::optional<QVariant>() : std::optional<QVariant>(reply.value().variant()));
        });
}

} // namespace vela::dbus
