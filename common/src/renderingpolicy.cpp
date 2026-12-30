// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "renderingpolicy.h"
#include "processenvironment.h"
#include "waylandpresence.h"

#include <QGuiApplication>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSurfaceFormat>
#include <QtGui/qguiapplication_platform.h>

#include <mutex>
#include <wayland-util.h>

namespace {

std::once_flag textOnce;
std::once_flag antialiasingOnce;

// Qt already has the registry. Match only the name without binding an
// object, starting a second connection or making a display round trip.
bool advertised(const char* name)
{
    const wl_interface global { name, 1, 0, nullptr, 0, nullptr };
    return WaylandPresence(&global, nullptr).isActive();
}

} // namespace

namespace vela::rendering {

/** Select stable scalable glyph rendering before any Qt Quick text is constructed. */
void configureTextRenderer()
{
    std::call_once(textOnce, [] {
        // Native bitmaps snap and stretch under transforms. Never switch text
        // renderers between idle and animation, which could also shift metrics.
        QQuickWindow::setTextRenderType(QQuickWindow::QtTextRendering);
    });
}

/** Request neutral distance-field coverage without overriding the user's AA choice. */
void configureGrayscaleAntialiasing()
{
    std::call_once(antialiasingOnce, [] {
        // Qt exposes SDF AA through the environment, not QQuickWindow.
        // Respect explicit overrides, including an empty value.
        process::setPrivateEnvironmentDefault("QSG_DISTANCEFIELD_ANTIALIASING", "gray");
    });
}

/** Configure the two text policies once, before QGuiApplication starts its scene graph. */
void configureApplication()
{
    configureTextRenderer();
    configureGrayscaleAntialiasing();
}

void selectVulkan()
{
    // Qt can select an enumerated GPU that cannot present to a SHM-only
    // Wayland display. Prefer the CPU Vulkan device only on such a Vela
    // display. Keep the preference private to this process.
    if (qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>() && advertised("vela_surface_discovery_v1")
        && !advertised("zwp_linux_dmabuf_v1")) {
        process::setPrivateEnvironmentDefault("QSG_RHI_PREFER_SOFTWARE_RENDERER", "1");
    }
    QQuickWindow::setSceneGraphBackend(QStringLiteral("rhi"));
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Vulkan);
    // A surface that is covered, or on a dark output, gets no Wayland frame
    // callbacks. A FIFO present waits for one: the render thread stops there
    // and the GUI thread with it at the next synchronization, for every window
    // of the process. Prefer mailbox.
    QSurfaceFormat format = QSurfaceFormat::defaultFormat();
    format.setSwapInterval(0);
    QSurfaceFormat::setDefaultFormat(format);
}

void requireVulkan(QQuickWindow* window)
{
    QObject::connect(
        window, &QQuickWindow::sceneGraphInitialized, window,
        [window, name = QCoreApplication::applicationName().toUtf8()] {
            if (window->rendererInterface()->graphicsApi() != QSGRendererInterface::Vulkan) {
                qFatal("%s requires the Vulkan scene graph", name.constData());
            }
            static std::once_flag logged;
            std::call_once(logged, [&name] { qInfo("%s: Qt Quick renders with Vulkan", name.constData()); });
        },
        Qt::DirectConnection);
}

} // namespace vela::rendering
