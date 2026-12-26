// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "touchscreenwatch.h"

#include <QGuiApplication>
#include <QMetaMethod>
#include <QtGui/qguiapplication_platform.h>
#include <QtWaylandClient/QWaylandClientExtension>

#include <wayland-client.h>

// Qt removes the old globals before reconnecting to a new compositor.
// Follow its registry so Settings keeps seeing hotplug after a restart.
// Vela has one seat. Settings only needs its capabilities. The shell
// also needs the serial of each press for notification activation.
class TouchscreenWatch::Seat final : public QWaylandClientExtension {
public:
    explicit Seat(TouchscreenWatch* watch)
        : QWaylandClientExtension(WL_SEAT_RELEASE_SINCE_VERSION)
    {
        setParent(watch);
        connect(this, &QWaylandClientExtension::activeChanged, watch, [this, watch] {
            if (!isActive()) {
                // The old connection may already have failed.
                if (m_touch) wl_touch_destroy(m_touch);
                m_touch = nullptr;
                if (m_seat) wl_seat_destroy(m_seat);
                m_seat = nullptr;
                watch->setAvailable(false);
            }
        });
    }

    ~Seat() override
    {
        if (m_touch) wl_touch_release(m_touch);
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
                static_cast<Seat*>(data)->capabilities(flags & WL_SEAT_CAPABILITY_TOUCH);
            },
            [](void*, wl_seat*, const char*) {},
        };
        wl_seat_add_listener(m_seat, &listener, this);
    }

    void capabilities(bool available)
    {
        auto* watch = static_cast<TouchscreenWatch*>(parent());
        if (!available && m_touch) {
            wl_touch_release(m_touch);
            m_touch = nullptr;
        }
        if (available && !m_touch && watch->isSignalConnected(QMetaMethod::fromSignal(&TouchscreenWatch::touchDown))) {
            static const wl_touch_listener listener {
                .down = [](void* data, wl_touch*, uint32_t serial, uint32_t, wl_surface* surface, int32_t id,
                            wl_fixed_t,
                            wl_fixed_t) { emit static_cast<TouchscreenWatch*>(data)->touchDown(surface, id, serial); },
                .up = [](void*, wl_touch*, uint32_t, uint32_t, int32_t) {},
                .motion = [](void*, wl_touch*, uint32_t, int32_t, wl_fixed_t, wl_fixed_t) {},
                .frame = [](void*, wl_touch*) {},
                .cancel = [](void*, wl_touch*) {},
                .shape = nullptr,
                .orientation = nullptr,
            };
            m_touch = wl_seat_get_touch(m_seat);
            wl_touch_add_listener(m_touch, &listener, watch);
        }
        watch->setAvailable(available);
    }

    wl_seat* m_seat = nullptr;
    wl_touch* m_touch = nullptr;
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
