// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QRegion>
#include <QVariantList>
#include <QWindow>

#include <functional>

class SurfaceWatch;
struct vela_surface_discovery_v1;
struct wl_surface;
struct wl_registry;
struct wl_compositor;
struct ext_background_effect_manager_v1;
struct ext_background_effect_surface_v1;

// The blur behind the shell's panels (taskbar, Start menu, menus,
// notifications, Alt+Tab), asked of the compositor with the standard
// ext-background-effect-v1 protocol (docs/renderer.md §8.3). The compositor
// blurs what's behind the region and clips it with the panel's alpha: rounded
// corners stay rounded.
//
// From QML: Effects.setBlur(window, [Qt.rect(...), ...]) whenever the area
// changes; Effects.blurAvailable tells whether the compositor can do it (if
// not, panels go back to opaque).
class BackgroundEffects : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool blurAvailable READ blurAvailable NOTIFY blurAvailableChanged)

public:
    explicit BackgroundEffects(QObject* parent = nullptr);
    ~BackgroundEffects() override;
    // Either side of a Wayland reconnect (windowrecovery.cpp). Registered
    // windows and their regions are kept.
    void shutdown();
    void bindDisplay();

    // Register before showing. A layer reads its requested output on each
    // show. Register again between roles to change a hidden layer's scope.
    // An empty scope selects the app's single xdg_toplevel.
    void registerWindow(QWindow* window, const QString& scope = {}, std::function<QString()> requestedOutput = {});
    bool blurAvailable() const { return m_blurAvailable; }
    // Files can identify Vela from the registry even without a window
    // registered for blur. This follows the display across reconnects.
    Q_INVOKABLE bool hasVelaSurfaceDiscovery() const { return m_discoveryName != 0; }
    // Rectangles in window coordinates; empty list: no blur. radius: their
    // corners are rounded (a floating taskbar's pills): the pixels the curve
    // crosses stay unblurred, so there the panel's own antialiased edge meets
    // the background.
    Q_INVOKABLE void setBlur(QWindow* window, const QVariantList& rects, qreal radius = 0);

signals:
    void blurAvailableChanged();

private:
    friend struct EffectCallbacks;
    struct Entry {
        QPointer<QWindow> window;
        QRegion region;
        ext_background_effect_surface_v1* effect = nullptr;
        SurfaceWatch* watch = nullptr;
    };
    Entry& entryFor(QWindow* window);
    void bindDiscovery();
    void updateAvailability();
    void apply(Entry& entry, wl_surface* surface = nullptr);
    void drop(Entry& entry);

    uint32_t m_discoveryName = 0;
    vela_surface_discovery_v1* m_discovery = nullptr;
    bool m_hasBlur = false;
    wl_registry* m_registry = nullptr;
    wl_compositor* m_compositor = nullptr;
    ext_background_effect_manager_v1* m_manager = nullptr;
    bool m_blurAvailable = false;
    QHash<QWindow*, Entry> m_entries;
};
