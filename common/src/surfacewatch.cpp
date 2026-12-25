// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "surfacewatch.h"

#include "vela-surface-discovery-v1-client-protocol.h"

#include <QPlatformSurfaceEvent>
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
    m_scope = scope;
    m_requestedOutput = std::move(requestedOutput);
}

void SurfaceWatch::setManager(vela_surface_discovery_v1* manager)
{
    stop();
    m_manager = manager;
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
    if (m_watch || !m_manager) {
        return;
    }
    if (m_scope.isEmpty()) {
        m_watch = vela_surface_discovery_v1_watch_toplevel(m_manager);
    } else {
        const QString output = m_requestedOutput ? m_requestedOutput() : QString();
        m_watch =
            vela_surface_discovery_v1_watch_layer(m_manager, m_scope.toUtf8().constData(), output.toUtf8().constData());
    }
    static const vela_surface_watch_v1_listener listener {
        [](void* data, vela_surface_watch_v1*, wl_surface* surface) {
            auto* self = static_cast<SurfaceWatch*>(data);
            self->m_pending = false;
            self->m_surface = surface;
            self->m_available = surface != nullptr;
            if (surface) {
                emit self->ready(surface);
            } else {
                emit self->lost();
            }
        },
    };
    vela_surface_watch_v1_add_listener(m_watch, &listener, this);
}

void SurfaceWatch::stop()
{
    if (m_watch) {
        // Destroy the proxy too. Events queued for this generation cannot
        // reach a replacement, even if Qt reuses its underlying wl_surface.
        vela_surface_watch_v1_destroy(m_watch);
        m_watch = nullptr;
        m_surface = nullptr;
        m_pending = false;
        m_available = false;
        emit lost();
    }
}

void SurfaceWatch::refresh()
{
    // One reply serves all dirty taskbar buttons on this output.
    if (m_available && !m_pending) {
        m_pending = true;
        vela_surface_watch_v1_refresh(m_watch);
    }
}

#include "moc_surfacewatch.cpp"
