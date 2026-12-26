// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "touchscreenwatch.h"

#include <QGuiApplication>
#include <QtGui/qguiapplication_platform.h>
#include <QtWaylandClient/QWaylandClientExtension>

#include <wayland-client.h>

// Qt removes the old globals before reconnecting to a new compositor.
// Follow its registry so Settings keeps seeing hotplug after a restart.
// Vela has one seat. Only Qt's own proxy receives the actual touch events.
class TouchscreenWatch::Seat final : public QWaylandClientExtension {
public:
    explicit Seat(TouchscreenWatch* watch)
        : QWaylandClientExtension(WL_SEAT_RELEASE_SINCE_VERSION)
    {
        setParent(watch);
        connect(this, &QWaylandClientExtension::activeChanged, watch, [this, watch] {
            if (!isActive()) {
                // The old connection may already have failed.
                if (m_seat) wl_seat_destroy(m_seat);
                m_seat = nullptr;
                watch->setAvailable(false);
            }
        });
    }

    ~Seat() override
    {
        if (m_seat) wl_seat_release(m_seat);
    }

private:
    const wl_interface* extensionInterface() const override { return &wl_seat_interface; }

    void bind(wl_registry* registry, int id, int version) override
    {
        if (version < WL_SEAT_RELEASE_SINCE_VERSION) return;
        m_seat =
            static_cast<wl_seat*>(wl_registry_bind(registry, id, &wl_seat_interface, WL_SEAT_RELEASE_SINCE_VERSION));
        static const wl_seat_listener listener {
            [](void* data, wl_seat*, uint32_t flags) {
                static_cast<TouchscreenWatch*>(data)->setAvailable(flags & WL_SEAT_CAPABILITY_TOUCH);
            },
            [](void*, wl_seat*, const char*) {},
        };
        wl_seat_add_listener(m_seat, &listener, parent());
    }

    wl_seat* m_seat = nullptr;
};

TouchscreenWatch::TouchscreenWatch(QObject* parent)
    : QObject(parent)
{
    auto* wayland = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
    if (wayland && wayland->display()) new Seat(this);
}

void TouchscreenWatch::setAvailable(bool available)
{
    if (m_available == available) return;
    m_available = available;
    emit availableChanged(available);
}
