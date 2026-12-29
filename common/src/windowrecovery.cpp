// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "windowrecovery.h"

#include "backgroundeffects.h"
#include "controls.h"
#include "waylandpresence.h"

#include <QGuiApplication>
#include <QPointer>
#include <QQuickWindow>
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

class WindowRecovery final : public QObject {
public:
    explicit WindowRecovery(QObject* parent)
        : QObject(parent)
    {
        connect(qGuiApp, &QGuiApplication::screenRemoved, this, &WindowRecovery::checkDisplay);
        // Qt has only a placeholder screen after the last output goes
        // away. In that case reconnect removes no QScreen. Qt still
        // retires the compositor global before resetting its windows.
        auto* compositor = new WaylandPresence(&wl_compositor_interface, this);
        connect(compositor, &QWaylandClientExtension::activeChanged, this, [this, compositor] {
            if (!compositor->isActive()) {
                checkDisplay();
            }
        });
        connect(qGuiApp, &QCoreApplication::aboutToQuit, this, [this] { m_quitting = true; });
    }

    void add(QQuickWindow* window)
    {
        m_windows.removeAll(nullptr);
        m_windows.append(window);
    }

private:
    void checkDisplay()
    {
        auto* display = currentDisplay();
        if (m_quitting || m_reconnecting || !display || !wl_display_get_error(display)) {
            return; // an ordinary monitor change keeps the connection and the swapchains
        }
        // QtWayland removes the screens before it replaces the connection.
        // The scene graph can otherwise reuse a Vulkan swapchain pointing at
        // the old display. Release the platform windows on this side of the
        // change.
        m_reconnecting = true;
        if (auto* effects = vela::controls::effects()) {
            effects->shutdown();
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
                m_restore.append(qMakePair(window, window->visibility()));
            }
            window->destroy();
        }
        // Re-enter Qt only after it has finished recreating the seat,
        // registry and screens.
        QTimer::singleShot(0, this, &WindowRecovery::restoreWindows);
    }

    void restoreWindows()
    {
        if (m_quitting) {
            return;
        }
        auto* display = currentDisplay();
        if (!display || wl_display_get_error(display)) {
            // The replacement connection may itself be down.
            QTimer::singleShot(25, this, &WindowRecovery::restoreWindows);
            return;
        }
        const auto restore = std::exchange(m_restore, {});
        m_reconnecting = false;
        if (auto* effects = vela::controls::effects()) {
            effects->bindDisplay();
        }
        for (const auto& [window, visibility] : restore) {
            if (window && !window->isVisible()) {
                window->setVisibility(visibility);
            }
        }
    }

    bool m_reconnecting = false;
    bool m_quitting = false;
    QList<QPointer<QQuickWindow>> m_windows;
    QList<QPair<QPointer<QQuickWindow>, QWindow::Visibility>> m_restore;
};

} // namespace

namespace vela::controls {

void recoverAfterReconnect(QQuickWindow* window)
{
    if (!currentDisplay()) {
        return;
    }
    static QPointer<WindowRecovery> recovery;
    if (!recovery) {
        recovery = new WindowRecovery(qGuiApp);
    }
    recovery->add(window);
}

} // namespace vela::controls
