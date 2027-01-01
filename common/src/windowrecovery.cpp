// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "backgroundeffects.h"
#include "controls.h"
#include "waylandpresence.h"

#include <QGuiApplication>
#include <QPointer>
#include <QQuickWindow>
#include <QScreen>
#include <QTimer>
#include <QtGui/qguiapplication_platform.h>

#include <utility>

#include <wayland-client.h>

namespace {

wl_display* currentDisplay()
{
    auto* wayland = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
    return wayland ? wayland->display() : nullptr;
}

} // namespace

namespace vela::controls {

void Application::watchDisplay()
{
    if (qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>()) {
        connect(qGuiApp, &QGuiApplication::screenRemoved, this, &Application::checkDisplay);
        // Qt has only a placeholder screen after the last output goes
        // away. In that case reconnect removes no QScreen. Qt still
        // retires the compositor global before resetting its windows.
        auto* compositor = new WaylandPresence(&wl_compositor_interface, this);
        connect(compositor, &QWaylandClientExtension::activeChanged, this, [this, compositor] {
            if (!compositor->isActive()) {
                checkDisplay();
            }
        });
    }
    connect(qGuiApp, &QCoreApplication::aboutToQuit, this, [this] { m_quitting = true; });
}

void Application::checkDisplay()
{
    auto* display = currentDisplay();
    if (m_quitting || m_reconnecting || !display || !wl_display_get_error(display)) {
        return; // an ordinary monitor change keeps the connection and the swapchains
    }

    // QtWayland removes the screens before it replaces the connection.
    // The scene graph can otherwise reuse a Vulkan swapchain pointing at
    // the old display. Release the platform windows on this side of the
    // change, retaining the engines, QML items and application models.
    m_reconnecting = true;
    emit displayLost();
    if (auto* background = effects()) {
        background->shutdown();
    }
    auto windows = m_windows;
    // Qt Quick Dialogs can have a Vulkan window of their own. Retire
    // these before the native parent can send its transients a close.
    const auto topLevels = QGuiApplication::topLevelWindows();
    for (QWindow* candidate : topLevels) {
        auto* child = qobject_cast<QQuickWindow*>(candidate);
        if (child && !windows.contains(child)) {
            windows.prepend(child);
        }
    }
    auto* active = QGuiApplication::focusWindow();
    for (const auto& window : std::as_const(windows)) {
        if (!window || !window->handle()) {
            continue;
        }
        // The native helper is owned by a Qt dialog. Re-showing only
        // its window leaves a visible dialog that cannot be dismissed.
        // Follow its normal close path instead and let the owner reopen.
        const bool helper = !m_windows.contains(window) && window->transientParent();
        if (helper && window->isVisible()) {
            window->close();
            if (!window || !window->handle()) {
                continue;
            }
        }
        if (window->isVisible() && !helper) {
            const auto view = qMakePair(window, window->visibility());
            if (window == active) {
                m_restore.append(view);
            } else {
                m_restore.prepend(view);
            }
        }
        window->destroy();
    }

    // Re-enter Qt only after it has finished recreating the seat, registry
    // and screens. A window or its entire engine may have gone away.
    QTimer::singleShot(0, this, &Application::restoreWindows);
}

void Application::restoreWindows()
{
    if (m_quitting) {
        return;
    }
    auto* display = currentDisplay();
    if (!display || wl_display_get_error(display)) {
        // A monitor might have vanished just before Qt noticed the
        // disconnect, or the replacement connection may itself be down.
        QTimer::singleShot(25, this, &Application::restoreWindows);
        return;
    }
    const auto restore = std::exchange(m_restore, {});
    m_reconnecting = false;
    if (auto* background = effects()) {
        background->bindDisplay();
    }
    emit displayRestored();
    for (const auto& [window, visibility] : restore) {
        if (window && !window->isVisible()) {
            window->setVisibility(visibility);
        }
    }
}

} // namespace vela::controls
