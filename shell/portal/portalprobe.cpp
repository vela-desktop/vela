// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "portalprobe.h"

#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusConnection>
#include <QUuid>

namespace {
constexpr QLatin1StringView frontend("org.freedesktop.portal.Desktop");
constexpr QLatin1StringView backend("org.freedesktop.impl.portal.desktop.vela");
}

PortalProbe::PortalProbe(QObject* parent)
    : QObject(parent)
    , m_watcher(frontend, QDBusConnection::sessionBus())
{
    m_watcher.addWatchedService(backend);
    connect(&m_watcher, &QDBusServiceWatcher::serviceOwnerChanged, this,
        [this](const QString& name, const QString& old, const QString& owner) {
            // Do not turn activation during a probe into a retry loop.
            if (name == frontend && !owner.isEmpty()) {
                m_restarted = false;
                if (m_active && (!m_probing || !old.isEmpty())) probe();
            } else if (name == backend && !old.isEmpty() && m_active && !m_restarted) {
                m_restarted = true;
                probe();
            }
        });
}

void PortalProbe::setActive(bool eligible)
{
    if (m_active != eligible) {
        m_active = eligible;
        m_restarted = false;
        if (eligible) probe();
    }
}

void PortalProbe::probe()
{
    if (m_probing) {
        m_again = true;
        return;
    }
    m_probing = true;
    const auto bus = QDBusConnection::sessionBus();
    auto call = QDBusMessage::createMethodCall(frontend, QStringLiteral("/org/freedesktop/portal/desktop"),
        QStringLiteral("org.freedesktop.portal.Inhibit"), QStringLiteral("Inhibit"));
    const QString token = QStringLiteral("vela_") + QUuid::createUuid().toString(QUuid::Id128);
    call << QString() << uint(4) << QVariantMap { { QStringLiteral("handle_token"), token } };
    auto* watcher = new QDBusPendingCallWatcher(bus.asyncCall(call), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, bus, watcher, token] {
        watcher->deleteLater();
        const QDBusPendingReply<QDBusObjectPath> reply = *watcher;
        // A timeout can follow acquisition. Close the unique, predictable
        // request path even when its reply was lost.
        const auto expected = QStringLiteral("/org/freedesktop/portal/desktop/request/")
            + bus.baseService().mid(1).replace(u'.', u'_') + u'/' + token;
        auto close = QDBusMessage::createMethodCall(frontend, reply.isError() ? expected : reply.value().path(),
            QStringLiteral("org.freedesktop.portal.Request"), QStringLiteral("Close"));
        close.setAutoStartService(false);
        auto* closing = new QDBusPendingCallWatcher(bus.asyncCall(close, 3000), this);
        connect(closing, &QDBusPendingCallWatcher::finished, this, [this, closing, acquired = !reply.isError()] {
            closing->deleteLater();
            // A successful round trip proves recovery. Permit a later
            // independent crash to trigger a new probe, without looping
            // if activation or Close itself repeatedly kills the backend.
            if (acquired && !closing->isError() && !m_again) m_restarted = false;
            m_probing = false;
            const bool repeat = m_again && m_active;
            m_again = false;
            if (repeat) probe();
        });
    });
}
