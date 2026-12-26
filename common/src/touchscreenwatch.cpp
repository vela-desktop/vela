// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "touchscreenwatch.h"

#include <QGuiApplication>
#include <QtGui/qguiapplication_platform.h>

#include <cstring>
#include <wayland-client.h>

TouchscreenWatch::TouchscreenWatch(QObject* parent)
    : QObject(parent)
{
    auto* wayland = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
    wl_display* display = wayland ? wayland->display() : nullptr;
    if (!display) {
        return;
    }
    static const wl_registry_listener listener { global, removed };
    m_registry = wl_display_get_registry(display);
    wl_registry_add_listener(m_registry, &listener, this);
    connect(qGuiApp, &QCoreApplication::aboutToQuit, this, &TouchscreenWatch::shutdown);
}

TouchscreenWatch::~TouchscreenWatch()
{
    shutdown();
}

void TouchscreenWatch::shutdown()
{
    if (m_seat) {
        wl_seat_release(m_seat);
        m_seat = nullptr;
    }
    if (m_registry) {
        wl_registry_destroy(m_registry);
        m_registry = nullptr;
    }
}

void TouchscreenWatch::global(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t version)
{
    auto* self = static_cast<TouchscreenWatch*>(data);
    // Vela has one seat. Bind our own proxy for capabilities only. Qt
    // owns the event loop and remains the only consumer of touch events.
    if (self->m_seat || std::strcmp(interface, wl_seat_interface.name) != 0
        || version < WL_SEAT_RELEASE_SINCE_VERSION) {
        return;
    }
    self->m_name = name;
    self->m_seat =
        static_cast<wl_seat*>(wl_registry_bind(registry, name, &wl_seat_interface, WL_SEAT_RELEASE_SINCE_VERSION));
    static const wl_seat_listener listener { capabilities, [](void*, wl_seat*, const char*) {} };
    wl_seat_add_listener(self->m_seat, &listener, self);
}

void TouchscreenWatch::removed(void* data, wl_registry*, uint32_t name)
{
    auto* self = static_cast<TouchscreenWatch*>(data);
    if (self->m_seat && name == self->m_name) {
        wl_seat_release(self->m_seat);
        self->m_seat = nullptr;
        capabilities(self, nullptr, 0);
    }
}

void TouchscreenWatch::capabilities(void* data, wl_seat*, uint32_t flags)
{
    auto* self = static_cast<TouchscreenWatch*>(data);
    const bool available = flags & WL_SEAT_CAPABILITY_TOUCH;
    if (available != self->m_available) {
        self->m_available = available;
        emit self->availableChanged(available);
    }
}
