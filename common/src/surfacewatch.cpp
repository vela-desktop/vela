// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "surfacewatch.h"

#include "vela-surface-discovery-v1-client-protocol.h"

#include <QPlatformSurfaceEvent>
#include <QTimer>
#include <QWindow>

#include <utility>

SurfaceWatch* SurfaceWatch::get(QWindow* window)
{
    auto* watch = window->findChild<SurfaceWatch*>(QString(), Qt::FindDirectChildrenOnly);
    return watch ? watch : new SurfaceWatch(window);
}

SurfaceWatch::SurfaceWatch(QWindow* window)
    : QObject(window)
    , m_window(window)
{
    window->installEventFilter(this);
}

SurfaceWatch::~SurfaceWatch()
{
    stop();
}

void SurfaceWatch::setRole(const QString& scope, std::function<QString()> requestedOutput)
{
    // A showing owns its role even while another window with the same
    // role prevents discovery. stop() must remove the original key.
    if (m_showing) {
        return;
    }
    m_scope = scope;
    m_requestedOutput = std::move(requestedOutput);
}

void SurfaceWatch::setConnection(Connection* connection)
{
    stop();
    m_connection = connection;
    if (m_window->isVisible()) {
        start();
    }
}

bool SurfaceWatch::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::Show) {
        start();
    } else if (event->type() == QEvent::Hide) {
        stop();
    } else if (event->type() == QEvent::PlatformSurface) {
        if (static_cast<QPlatformSurfaceEvent*>(event)->surfaceEventType()
            == QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed) {
            stop();
        } else if (m_window->isVisible()) {
            start();
        }
    }
    return QObject::eventFilter(watched, event);
}

void SurfaceWatch::start()
{
    if (m_showing || !m_connection) {
        return;
    }
    m_showing = true;
    m_output = !m_scope.isEmpty() && m_requestedOutput ? m_requestedOutput() : QString();
    const auto key = std::pair(m_scope, m_output);
    auto& owners = m_connection->owners;
    auto* previous = owners.value(key);
    owners.insert(key, this);
    if (previous) {
        // B can be shown before its role exists. At this point even a
        // fresh reply to B would name A. Drop A's proxy and queued replies.
        previous->unsubscribe();
        return;
    }
    subscribe();
}

void SurfaceWatch::subscribe()
{
    if (!m_showing || m_watch || m_connection->owners.count({ m_scope, m_output }) != 1) {
        return;
    }
    if (m_scope.isEmpty()) {
        m_watch = vela_surface_discovery_v1_watch_toplevel(m_connection->manager);
    } else {
        m_watch = vela_surface_discovery_v1_watch_layer(
            m_connection->manager, m_scope.toUtf8().constData(), m_output.toUtf8().constData());
    }
    static const vela_surface_watch_v1_listener listener {
        [](void* data, vela_surface_watch_v1*, wl_surface* surface) {
            auto* self = static_cast<SurfaceWatch*>(data);
            self->m_pending = false;
            const auto* old = std::exchange(self->m_surface, surface);
            if (surface) {
                emit self->ready(surface);
            } else if (old) {
                // Initial null is just a role that has not arrived yet.
                emit self->lost();
            }
        },
    };
    vela_surface_watch_v1_add_listener(m_watch, &listener, this);
}

void SurfaceWatch::unsubscribe()
{
    if (m_watch) {
        // Destroy the proxy too. Events queued for this generation cannot
        // reach a replacement, even if Qt reuses its underlying wl_surface.
        vela_surface_watch_v1_destroy(m_watch);
        m_watch = nullptr;
        m_surface = nullptr;
        m_pending = false;
        emit lost();
    }
}

void SurfaceWatch::stop()
{
    if (!std::exchange(m_showing, false)) {
        return;
    }
    const auto key = std::pair(m_scope, m_output);
    auto& owners = m_connection->owners;
    owners.remove(key, this);
    if (owners.count(key) == 1) {
        // Hide can precede the request that destroys this role. Ask again
        // after Qt has finished hiding the window, using a fresh proxy.
        auto* remaining = owners.value(key);
        QTimer::singleShot(0, remaining, &SurfaceWatch::subscribe);
    }
    unsubscribe();
}

void SurfaceWatch::refresh()
{
    // One reply serves all dirty taskbar buttons on this output.
    if (m_surface && !m_pending) {
        m_pending = true;
        vela_surface_watch_v1_refresh(m_watch);
    }
}

#include "moc_surfacewatch.cpp"
