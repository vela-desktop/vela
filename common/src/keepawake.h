// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Holds off automatic suspend for as long as the object lives:
//
//     const KeepAwake awake(tr("Working on files"));
//
// The screen can still turn off and lock, and the user can still choose to
// suspend. Never blocks, on any thread, and needs no event loop. Without
// logind it does nothing: nothing suspends automatically either.
//
// `systemd-inhibit --list` shows `why` to every user of the computer: no file
// names in it. In a script use `systemd-inhibit --what=idle`.

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCall>
#include <QGuiApplication>

class KeepAwake {
public:
    explicit KeepAwake(const QString& why)
        : m_inhibitor(QDBusConnection::systemBus().asyncCall(request(why)))
    {
    }
    Q_DISABLE_COPY_MOVE(KeepAwake)

private:
    static QDBusMessage request(const QString& why)
    {
        auto call = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.login1"),
            QStringLiteral("/org/freedesktop/login1"), QStringLiteral("org.freedesktop.login1.Manager"),
            QStringLiteral("Inhibit"));
        call << QStringLiteral("idle") << QGuiApplication::applicationDisplayName() << why << QStringLiteral("block");
        call.setAutoStartService(false);
        return call;
    }

    // The reply owns logind's descriptor. Closing it, here with its last
    // reference or when the process dies, ends the inhibition.
    QDBusPendingCall m_inhibitor;
};
