// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// D-Bus calls that never wait for the service:
//
//     vela::dbus::call(bus, message, this,
//         [this](const QDBusPendingReply<QString>& reply) { ... });
//     vela::dbus::getAll(bus, service, path, interface, this,
//         [this](const std::optional<QVariantMap>& properties) { ... });
//
// The callback runs in the receiver's thread, unless the receiver is gone,
// and always later than the call. It also runs if the service refused, didn't
// answer or isn't there, or without a bus: call() then gives an error, get()
// and getAll() nothing. Replies can arrive after the service restarted or
// after a later call's: a caller that cares compares a generation of its own.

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

// The callback takes the QDBusPendingReply<...> it expects, or the
// QDBusPendingCall as it is.
template <typename Callback>
void call(
    const QDBusConnection& bus, const QDBusMessage& message, QObject* receiver, Callback&& callback, int timeoutMs = -1)
{
    // Without a bus Qt would never finish the call.
    const QDBusPendingCall pending = bus.isConnected()
        ? bus.asyncCall(message, timeoutMs)
        : QDBusPendingCall::fromError(QDBusError(QDBusError::Disconnected, QStringLiteral("No bus")));
    auto* watcher = new QDBusPendingCallWatcher(pending, receiver);
    QObject::connect(watcher, &QDBusPendingCallWatcher::finished, receiver,
        [callback = std::forward<Callback>(callback)](QDBusPendingCallWatcher* w) {
            w->deleteLater();
            const QDBusPendingCall& finished = *w;
            callback(finished);
        });
    // The receiver owns the watcher even if destroyed before the reply (#496).
} // NOLINT(clang-analyzer-cplusplus.NewDeleteLeaks)

inline QDBusMessage propertiesCall(
    const QString& service, const QString& path, const QString& method, const QVariantList& arguments)
{
    QDBusMessage message =
        QDBusMessage::createMethodCall(service, path, QStringLiteral("org.freedesktop.DBus.Properties"), method);
    message.setArguments(arguments);
    return message;
}

template <typename Callback>
void getAll(const QDBusConnection& bus, const QString& service, const QString& path, const QString& interface,
    QObject* receiver, Callback&& callback, int timeoutMs = -1)
{
    call(
        bus, propertiesCall(service, path, QStringLiteral("GetAll"), { interface }), receiver,
        [callback = std::forward<Callback>(callback)](const QDBusPendingReply<QVariantMap>& reply) {
            callback(reply.isError() ? std::optional<QVariantMap>() : std::optional<QVariantMap>(reply.value()));
        },
        timeoutMs);
}

template <typename Callback>
void get(const QDBusConnection& bus, const QString& service, const QString& path, const QString& interface,
    const QString& name, QObject* receiver, Callback&& callback, int timeoutMs = -1)
{
    call(
        bus, propertiesCall(service, path, QStringLiteral("Get"), { interface, name }), receiver,
        [callback = std::forward<Callback>(callback)](const QDBusPendingReply<QDBusVariant>& reply) {
            callback(reply.isError() ? std::optional<QVariant>() : std::optional<QVariant>(reply.value().variant()));
        },
        timeoutMs);
}

} // namespace vela::dbus
