// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <gio/gio.h>

#include <QByteArray>

namespace vela::secrets {

inline GVariant* call(GDBusConnection* bus, const char* destination, const char* path, const char* interface,
    const char* method, GVariant* args, const GVariantType* reply, GCancellable* cancel)
{
    return g_dbus_connection_call_sync(
        bus, destination, path, interface, method, args, reply, G_DBUS_CALL_FLAGS_NO_AUTO_START, 3000, cancel, nullptr);
}

inline QByteArray owner(GDBusConnection* bus, GCancellable* cancel)
{
    g_autoptr(GVariant) result = call(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
        "GetNameOwner", g_variant_new("(s)", "org.freedesktop.secrets"), G_VARIANT_TYPE("(s)"), cancel);
    if (!result) return {};
    const char* name = nullptr;
    g_variant_get(result, "(&s)", &name);
    return name;
}

inline guint32 ownerPid(GDBusConnection* bus, const QByteArray& name, GCancellable* cancel)
{
    if (!g_dbus_is_unique_name(name.constData())) return 0;
    g_autoptr(GVariant) result = call(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
        "GetConnectionUnixProcessID", g_variant_new("(s)", name.constData()), G_VARIANT_TYPE("(u)"), cancel);
    guint32 pid = 0;
    if (result) g_variant_get(result, "(u)", &pid);
    return pid;
}

inline GVariant* property(GDBusConnection* bus, const char* destination, const char* path, const char* interface,
    const char* prop, const GVariantType* type, GCancellable* cancel)
{
    g_autoptr(GVariant) reply = call(bus, destination, path, "org.freedesktop.DBus.Properties", "Get",
        g_variant_new("(ss)", interface, prop), G_VARIANT_TYPE("(v)"), cancel);
    if (!reply) return nullptr;
    g_autoptr(GVariant) value = nullptr;
    g_variant_get(reply, "(v)", &value);
    return g_variant_is_of_type(value, type) ? g_steal_pointer(&value) : nullptr;
}

} // namespace vela::secrets
