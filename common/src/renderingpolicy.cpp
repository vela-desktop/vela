// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "renderingpolicy.h"
#include "processenvironment.h"

#include <QCoreApplication>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QSurfaceFormat>

#include <mutex>

namespace {

std::once_flag textOnce;
std::once_flag antialiasingOnce;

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

/** Set the process defaults before Qt or the Vulkan loader can start workers. */
void configureApplication()
{
    configureTextRenderer();
    configureGrayscaleAntialiasing();
    // Mesa Venus can commit the final frame on a worker after QtWayland
    // has unmapped a surface. A second xdg role then disconnects the app.
    // Order presents with hide on that driver, keeping the swapchain and
    // Qt's render thread. Other drivers do not consume this Venus option.
    process::setPrivateEnvironmentDefault("VN_PERF", "no_async_present");
}

void selectVulkan()
{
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
