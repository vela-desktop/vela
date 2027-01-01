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
            self->m_compositor = static_cast<wl_compositor*>(
                wl_registry_bind(registry, name, &wl_compositor_interface, std::min(version, 4u)));
        } else if (!strcmp(interface, vela_surface_discovery_v1_interface.name)) {
            self->m_discoveryName = name;
            self->bindDiscovery();
        } else if (!strcmp(interface, ext_background_effect_manager_v1_interface.name)) {
            self->m_manager = static_cast<ext_background_effect_manager_v1*>(
                wl_registry_bind(registry, name, &ext_background_effect_manager_v1_interface, 1));
            ext_background_effect_manager_v1_add_listener(self->m_manager, &managerListener, self);
        }
    }
    static void globalRemove(void*, wl_registry*, uint32_t) { }
    static constexpr wl_registry_listener registryListener { global, globalRemove };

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
    // A new compositor announces its own capabilities.
    m_hasBlur = false;
    updateAvailability();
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
    for (auto& entry : m_entries) {
        if (entry.watch) {
            entry.watch->setManager(nullptr);
        }
        drop(entry);
    }
    if (m_discovery) {
        vela_surface_discovery_v1_destroy(m_discovery);
        m_discovery = nullptr;
    }
    if (m_manager) {
        ext_background_effect_manager_v1_destroy(m_manager);
        m_manager = nullptr;
    }
    if (m_compositor) {
        wl_compositor_destroy(m_compositor);
        m_compositor = nullptr;
    }
    wl_registry_destroy(m_registry);
    m_registry = nullptr;
    m_discoveryName = 0;
}

void BackgroundEffects::bindDiscovery()
{
    // Files installs the shared controls but registers no windows.
    if (!m_discoveryName || m_discovery || m_entries.isEmpty()) {
        return;
    }
    m_discovery = static_cast<vela_surface_discovery_v1*>(
        wl_registry_bind(m_registry, m_discoveryName, &vela_surface_discovery_v1_interface, 1));
    for (auto& entry : m_entries) {
        if (entry.watch) {
            entry.watch->setManager(m_discovery);
        }
    }
    updateAvailability();
}

void BackgroundEffects::updateAvailability()
{
    const bool blur = m_hasBlur && m_discovery;
    if (blur != m_blurAvailable) {
        m_blurAvailable = blur;
        for (auto& entry : m_entries) {
            apply(entry);
        }
        emit blurAvailableChanged();
    }
}

BackgroundEffects::Entry& BackgroundEffects::entryFor(QWindow* window)
{
    auto& entry = m_entries[window];
    if (!entry.window) {
        entry.window = window;
        connect(window, &QObject::destroyed, this, [this, window] {
            auto entry = m_entries.take(window);
            drop(entry);
        });
    }
    return entry;
}

void BackgroundEffects::registerWindow(QWindow* window, const QString& scope, std::function<QString()> requestedOutput)
{
    auto& entry = entryFor(window);
    if (entry.watch) {
        // A hidden shell window can acquire a different layer role on
        // its next show. Keep one set of connections for its lifetime.
        if (!entry.watch->isWatching()) {
            entry.watch->setRole(scope, std::move(requestedOutput));
        }
        return;
    }
    entry.watch = SurfaceWatch::get(window);
    entry.watch->setRole(scope, std::move(requestedOutput));
    connect(entry.watch, &SurfaceWatch::lost, this, [this, window] {
        auto it = m_entries.find(window);
        if (it != m_entries.end()) {
            drop(*it);
        }
    });
    connect(entry.watch, &SurfaceWatch::ready, this, [this, window](wl_surface* surface) {
        auto& current = m_entries[window];
        if (!current.effect) {
            apply(current, surface);
        }
    });
    if (m_discovery) {
        entry.watch->setManager(m_discovery);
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

void BackgroundEffects::setBlur(QWindow* window, const QVariantList& rects, qreal radius)
{
    if (!window) {
        return;
    }
    QRegion region;
    for (const QVariant& value : rects) {
        region += roundedRegion(value.toRectF().toAlignedRect(), radius > 0 ? qRound(radius) : 0);
    }
    Entry& entry = entryFor(window);
    // QML can set the region during construction, before C++ registers
    // the layer. The first announcement will use the latest region.
    if (entry.region != region) {
        entry.region = region;
        apply(entry);
    }
}

void BackgroundEffects::drop(Entry& entry)
{
    if (entry.effect) {
        ext_background_effect_surface_v1_destroy(entry.effect);
        entry.effect = nullptr;
    }
}

void BackgroundEffects::apply(Entry& entry, wl_surface* surface)
{
    if (!m_manager || !m_compositor || !entry.window || !entry.watch) {
        return;
    }
    if (!entry.effect) {
        // The panel may still be outside its window at discovery. Bind
        // now so its first visible region needs no further round trip.
        if (!surface) {
            entry.watch->refresh();
            return;
        }
        entry.effect = ext_background_effect_manager_v1_get_background_effect(m_manager, surface);
    }
    if (!m_blurAvailable) {
        return;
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
}
