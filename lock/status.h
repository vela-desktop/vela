// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusServiceWatcher>
#include <QLocale>
#include <QVariantMap>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cmath>
#include <cstring>
#include <iterator>
#include <string_view>

namespace vela::lock {

// The same three commands as the hardware media keys. Keep player discovery
// and metadata entirely in the shell. Never wait for the shell to respond.
inline void mediaKey(int button)
{
    static constexpr std::string_view commands[] = { "media previous\n", "media play-pause\n", "media next\n" };
    const QByteArray runtime = qgetenv("XDG_RUNTIME_DIR");
    const QByteArray display = qgetenv("WAYLAND_DISPLAY");
    if (button < 0 || button >= std::ssize(commands) || runtime.isEmpty() || display.isEmpty()
        || display.contains('/')) {
        return;
    }
    const QByteArray path = runtime + "/vela-shell-" + display + ".sock";
    sockaddr_un address {};
    if (size_t(path.size()) >= sizeof(address.sun_path)) {
        return;
    }
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, path.constData(), size_t(path.size()));
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd >= 0) {
        if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0) {
            const auto command = commands[button];
            send(fd, command.data(), command.size(), MSG_NOSIGNAL);
        }
        close(fd);
    }
}

struct Battery {
    QString text;
    bool charging = false;

    bool operator==(const Battery&) const = default;

    static Battery fromProperties(const QVariantMap& props)
    {
        bool ok = false;
        const double percent = props.value(QStringLiteral("Percentage")).toDouble(&ok);
        if (!props.value(QStringLiteral("IsPresent")).toBool() || props.value(QStringLiteral("Type")).toUInt() != 2
            || !ok || !std::isfinite(percent) || percent < 0 || percent > 100) {
            return {};
        }
        const uint state = props.value(QStringLiteral("State")).toUInt();
        const QLocale locale;
        QString label = locale.toString(qRound(percent)) + locale.percent();
        const qint64 seconds = props.value(QStringLiteral("TimeToEmpty")).toLongLong();
        if (state == 2 && seconds >= 60 && seconds < 1000 * 3600) {
            label += QStringLiteral("  %1:%2").arg(seconds / 3600).arg(seconds / 60 % 60, 2, 10, QLatin1Char('0'));
        }
        return { label, state == 1 || state == 4 };
    }
};

// UPower's aggregate device only. An absent service, a desktop with no
// battery and a failed read all leave the corner empty.
class BatteryMonitor : public QObject {
    Q_OBJECT

public:
    void start(const QDBusConnection& bus)
    {
        m_bus = bus;
        if (!m_bus.isConnected()) {
            return;
        }
        m_bus.connect(QStringLiteral("org.freedesktop.login1"), QStringLiteral("/org/freedesktop/login1"),
            QStringLiteral("org.freedesktop.login1.Manager"), QStringLiteral("PrepareForSleep"), this,
            SIGNAL(sleepChanged(bool)));
        m_watcher.setConnection(m_bus);
        m_watcher.addWatchedService(m_service);
        connect(&m_watcher, &QDBusServiceWatcher::serviceOwnerChanged, this, &BatteryMonitor::refresh);
        m_bus.connect(m_service, m_path, m_properties, QStringLiteral("PropertiesChanged"), this, SLOT(refresh()));
        refresh();
    }

    Battery reading;

Q_SIGNALS:
    void changed();
    void sleepChanged(bool starting);

private Q_SLOTS:
    void refresh()
    {
        QDBusMessage get = QDBusMessage::createMethodCall(m_service, m_path, m_properties, QStringLiteral("GetAll"));
        get.setAutoStartService(false);
        get << QStringLiteral("org.freedesktop.UPower.Device");
        auto* watcher = new QDBusPendingCallWatcher(m_bus.asyncCall(get, 2000), this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this, generation = ++m_generation](QDBusPendingCallWatcher* call) {
                call->deleteLater();
                if (generation != m_generation) {
                    return;
                }
                const QDBusPendingReply<QVariantMap> reply = *call;
                const Battery next = reply.isError() ? Battery {} : Battery::fromProperties(reply.value());
                if (next != reading) {
                    reading = next;
                    Q_EMIT changed();
                }
            });
    }

private:
    const QString m_service = QStringLiteral("org.freedesktop.UPower");
    const QString m_path = QStringLiteral("/org/freedesktop/UPower/devices/DisplayDevice");
    const QString m_properties = QStringLiteral("org.freedesktop.DBus.Properties");
    QDBusConnection m_bus { QString() };
    QDBusServiceWatcher m_watcher;
    quint64 m_generation = 0;
};

} // namespace vela::lock
