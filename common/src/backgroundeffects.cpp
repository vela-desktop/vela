// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "backgroundeffects.h"

#include <QGuiApplication>
#include <QRectF>
#include <QtDebug>
#include <QtGui/qguiapplication_platform.h>

#include "surfacewatch.h"
#include "vela-surface-discovery-v1-client-protocol.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

#include <wayland-client.h>

#include "ext-background-effect-v1-client-protocol.h"

struct EffectCallbacks {
    static void global(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t version)
    {
        auto* self = static_cast<BackgroundEffects*>(data);
        if (!strcmp(interface, wl_compositor_interface.name)) {
            self->m_compositorName = name;
            self->m_compositor = static_cast<wl_compositor*>(
                wl_registry_bind(registry, name, &wl_compositor_interface, std::min(version, 4u)));
            self->updateAvailability();
        } else if (!strcmp(interface, vela_surface_discovery_v1_interface.name)) {
            self->m_discoveryName = name;
            self->m_discoveryVersion = std::min(version, 2u);
            self->bindDiscovery();
        } else if (!strcmp(interface, ext_background_effect_manager_v1_interface.name)) {
            self->m_managerName = name;
            self->m_manager = static_cast<ext_background_effect_manager_v1*>(
                wl_registry_bind(registry, name, &ext_background_effect_manager_v1_interface, 1));
            ext_background_effect_manager_v1_add_listener(self->m_manager, &managerListener, self);
        }
    }
    static void globalRemove(void* data, wl_registry*, uint32_t name)
    {
        auto* self = static_cast<BackgroundEffects*>(data);
        if (name == self->m_discoveryName) {
            self->m_discoveryName = 0;
            // A readiness change can add or retire a window. Walk a
            // snapshot, as for the other global and capability changes.
            const auto entries = self->m_entries;
            for (auto* entry : entries) {
                if (entry->watch) {
                    entry->watch->setConnection(nullptr);
                }
            }
            self->dropDiscovery();
        } else if (name == self->m_managerName) {
            self->m_managerName = 0;
            self->m_hasBlur = false;
            ext_background_effect_manager_v1_destroy(std::exchange(self->m_manager, nullptr));
        } else if (name == self->m_compositorName) {
            self->m_compositorName = 0;
            wl_compositor_destroy(std::exchange(self->m_compositor, nullptr));
        }
        self->updateAvailability();
    }
    static constexpr wl_registry_listener registryListener { global, globalRemove };

    static void pointerHover(void* data, vela_surface_discovery_v1*, uint32_t allowed)
    {
        emit static_cast<BackgroundEffects*>(data)->pointerHover(allowed != 0);
    }
    static constexpr vela_surface_discovery_v1_listener discoveryListener { pointerHover };

    static void capabilities(void* data, ext_background_effect_manager_v1*, uint32_t flags)
    {
        auto* self = static_cast<BackgroundEffects*>(data);
        self->m_hasBlur = flags & EXT_BACKGROUND_EFFECT_MANAGER_V1_CAPABILITY_BLUR;
        self->updateAvailability();
    }
    static constexpr ext_background_effect_manager_v1_listener managerListener { capabilities };
};

BackgroundEffects::BackgroundEffects(QObject* parent)
    : QObject(parent)
{
    bindDisplay();
    connect(qGuiApp, &QCoreApplication::aboutToQuit, this, &BackgroundEffects::shutdown);
}

void BackgroundEffects::bindDisplay()
{
    auto* wayland = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
    if (m_registry || !wayland || !wayland->display()) {
        return;
    }
    m_registry = wl_display_get_registry(wayland->display());
    wl_registry_add_listener(m_registry, &EffectCallbacks::registryListener, this);
    // Global and capability arrive with Qt's events: regions asked for earlier
    // are applied then (see capabilities).
    wl_display_flush(wayland->display());
}

BackgroundEffects::~BackgroundEffects()
{
    shutdown();
}

void BackgroundEffects::shutdown()
{
    if (!m_registry) {
        return;
    }
    m_hasBlur = false;
    updateAvailability();
    const auto entries = m_entries;
    for (auto* entry : entries) {
        if (entry->watch) {
            entry->watch->setConnection(nullptr);
        }
    }
    dropDiscovery();
    if (m_manager) {
        ext_background_effect_manager_v1_destroy(std::exchange(m_manager, nullptr));
    }
    if (m_compositor) {
        wl_compositor_destroy(std::exchange(m_compositor, nullptr));
    }
    wl_registry_destroy(std::exchange(m_registry, nullptr));
    m_discoveryName = 0;
    m_managerName = 0;
    m_compositorName = 0;
}

void BackgroundEffects::dropDiscovery()
{
    if (m_connection.manager) {
        vela_surface_discovery_v1_destroy(std::exchange(m_connection.manager, nullptr));
        emit pointerHoverEnded();
    }
}

void BackgroundEffects::bindDiscovery()
{
    if (!m_discoveryName || m_connection.manager || m_entries.isEmpty() || !m_registry) {
        return;
    }
    m_connection.manager = static_cast<vela_surface_discovery_v1*>(
        wl_registry_bind(m_registry, m_discoveryName, &vela_surface_discovery_v1_interface, m_discoveryVersion));
    vela_surface_discovery_v1_add_listener(m_connection.manager, &EffectCallbacks::discoveryListener, this);
    const auto entries = m_entries;
    for (auto* entry : entries) {
        if (entry->watch) {
            entry->watch->setConnection(&m_connection);
        }
    }
    updateAvailability();
}

void BackgroundEffects::updateAvailability()
{
    const bool blur = m_hasBlur && m_connection.manager && m_compositor;
    if (blur != m_blurAvailable) {
        m_blurAvailable = blur;
        const auto entries = m_entries;
        for (auto* entry : entries) {
            apply(*entry);
        }
        emit blurAvailableChanged();
    }
}

WindowEffect* BackgroundEffects::forWindow(QWindow* window)
{
    if (!window) {
        return nullptr;
    }
    auto*& entry = m_entries[window];
    if (!entry) {
        entry = new WindowEffect(this);
        entry->window = window;
        connect(window, &QObject::destroyed, this, [this, window] {
            auto* old = m_entries.take(window);
            old->watch = nullptr;
            drop(*old);
            old->deleteLater();
        });
    }
    return entry;
}

void BackgroundEffects::registerWindow(QWindow* window, const QString& scope, std::function<QString()> requestedOutput)
{
    auto* entry = forWindow(window);
    if (!entry) {
        return;
    }
    if (entry->watch) {
        // A hidden shell window can acquire a different layer role on
        // its next show. Keep one set of connections for its lifetime.
        entry->watch->setRole(scope, std::move(requestedOutput));
        return;
    }
    entry->watch = SurfaceWatch::get(window);
    entry->watch->setRole(scope, std::move(requestedOutput));
    connect(entry->watch, &SurfaceWatch::lost, entry, [this, entry] { drop(*entry); });
    connect(entry->watch, &SurfaceWatch::ready, entry, [this, entry](wl_surface* surface) {
        if (!entry->effect) {
            apply(*entry, surface);
        }
    });
    if (m_connection.manager) {
        entry->watch->setConnection(&m_connection);
    } else {
        bindDiscovery();
    }
}

// A rounded rectangle as rows of pixels: only those entirely inside.
static QRegion roundedRegion(const QRect& rect, int radius)
{
    radius = std::min({ radius, rect.width() / 2, rect.height() / 2 });
    if (radius <= 0) {
        return QRegion(rect);
    }
    QRegion region(rect.adjusted(0, radius, 0, -radius));
    for (int i = 0; i < radius; ++i) {
        const double dy = radius - i; // the row's narrowest point, at its top edge
        const int inset = static_cast<int>(std::ceil(radius - std::sqrt(radius * radius - dy * dy)));
        region += QRect(rect.x() + inset, rect.y() + i, rect.width() - 2 * inset, 1);
        region += QRect(rect.x() + inset, rect.bottom() - i, rect.width() - 2 * inset, 1);
    }
    return region;
}

void BackgroundEffects::ownShadowMaterial(QQuickItem* shadow) const
{
    if (!shadow) {
        return;
    }
    // RectangularShadow in Qt 6.9–6.12 can leave its default ShaderEffect
    // without a QObject owner. Its visual parent is set separately, once
    // the shadow has a window and a size. A closed menu would leak one
    // effect per strip. The older QML fallback has no material property.
    auto* material = shadow->property("material").value<QQuickItem*>();
    if (material && material != shadow && !material->parent()
        && (!material->parentItem() || material->parentItem() == shadow)) {
        material->setParent(shadow);
    }
}

void BackgroundEffects::setBlur(QWindow* window, const QVariantList& rects, qreal radius)
{
    if (!window) {
        return;
    }
    QRegion region;
    for (const QVariant& value : rects) {
        region += roundedRegion(value.toRectF().toAlignedRect(), radius > 0 ? qRound(radius) : 0);
    }
    auto& entry = *forWindow(window);
    // QML can set the region during construction, before C++ registers
    // the layer. The first announcement will use the latest region.
    if (entry.region != region) {
        entry.region = region;
        apply(entry);
    }
}

void BackgroundEffects::drop(WindowEffect& entry)
{
    if (entry.effect) {
        ext_background_effect_surface_v1_destroy(entry.effect);
        entry.effect = nullptr;
        emit entry.readyChanged();
    }
}

void BackgroundEffects::apply(WindowEffect& entry, wl_surface* surface)
{
    if (!m_blurAvailable || !entry.window || !entry.watch) {
        drop(entry);
        return;
    }
    const bool creating = !entry.effect;
    if (creating) {
        // The panel may still be outside its window at discovery. Bind
        // now so its first visible region needs no further round trip.
        if (!surface) {
            entry.watch->refresh();
            return;
        }
        entry.effect = ext_background_effect_manager_v1_get_background_effect(m_manager, surface);
    }
    if (entry.region.isEmpty()) {
        ext_background_effect_surface_v1_set_blur_region(entry.effect, nullptr);
    } else {
        wl_region* region = wl_compositor_create_region(m_compositor);
        for (const QRect& rect : entry.region) {
            wl_region_add(region, rect.x(), rect.y(), rect.width(), rect.height());
        }
        ext_background_effect_surface_v1_set_blur_region(entry.effect, region);
        wl_region_destroy(region);
    }
    // Double-buffered state: applies from the next commit, which we ask for at
    // once.
    entry.window->requestUpdate();
    if (creating) {
        emit entry.readyChanged();
    }
}
