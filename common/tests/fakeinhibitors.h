// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// logind's Inhibit for tests, on the private session bus. It keeps one end of
// a pipe for each lock, as logind does, and sees the other one close. A test
// points DBUS_SYSTEM_BUS_ADDRESS to that bus before any use of it.

#include <QDBusConnection>
#include <QDBusError>
#include <QDBusMessage>
#include <QDBusUnixFileDescriptor>
#include <QDBusVirtualObject>
#include <QStringList>

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

class FakeInhibitors final : public QDBusVirtualObject {
public:
    QList<QStringList> requests; // what, who, why, mode
    bool refuse = false;
    bool delay = false; // answers only when answer() is called

    ~FakeInhibitors() override
    {
        for (const int fd : std::as_const(m_locks)) {
            ::close(fd);
        }
    }

    bool start()
    {
        return m_bus.registerVirtualObject(QStringLiteral("/org/freedesktop/login1"), this)
            && m_bus.registerService(QStringLiteral("org.freedesktop.login1"));
    }

    // The locks still open somewhere.
    int held()
    {
        m_locks.removeIf([](int fd) {
            pollfd state { fd, 0, 0 };
            const bool closed = ::poll(&state, 1, 0) > 0 && (state.revents & POLLHUP);
            if (closed) {
                ::close(fd);
            }
            return closed;
        });
        return int(m_locks.size());
    }

    void answer()
    {
        const auto waiting = std::exchange(m_waiting, {});
        for (const QDBusMessage& call : waiting) {
            grant(call);
        }
    }

    QString introspect(const QString&) const override { return {}; }

    bool handleMessage(const QDBusMessage& call, const QDBusConnection&) override
    {
        if (call.member() != QLatin1String("Inhibit") || call.signature() != QLatin1String("ssss")) {
            return false;
        }
        QStringList request;
        const QVariantList arguments = call.arguments();
        for (const QVariant& argument : arguments) {
            request << argument.toString();
        }
        requests << request;
        if (refuse) {
            return m_bus.send(call.createErrorReply(QDBusError::AccessDenied, QStringLiteral("Refused")));
        }
        if (delay) {
            m_waiting << call;
        } else {
            grant(call);
        }
        return true;
    }

private:
    void grant(const QDBusMessage& call)
    {
        int ends[2];
        if (::pipe2(ends, O_CLOEXEC) != 0) {
            qFatal("pipe2 failed");
        }
        m_locks << ends[0];
        {
            const QDBusUnixFileDescriptor lock(ends[1]); // its own copy
            m_bus.send(call.createReply(QVariant::fromValue(lock)));
        }
        ::close(ends[1]);
    }

    // Not the connection of the code under test: a call to oneself never
    // reaches the bus.
    QDBusConnection m_bus =
        QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("fake-inhibitors"));
    QList<int> m_locks;
    QList<QDBusMessage> m_waiting;
};
