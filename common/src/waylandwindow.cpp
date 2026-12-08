// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "waylandwindow.h"

#include <QObject>
#include <QWindow>
// Qt private API (KDE uses it too): the only way in Qt 6 to get a window's
// wl_surface and follow its creation/destruction. Kept isolated in this file
// so no other production translation unit includes qplatformwindow_p.h.
#include <QtGui/qpa/qplatformwindow_p.h>

#include <utility>

namespace vela::wayland {

wl_surface* surface(QWindow* window)
{
    if (!window) {
        return nullptr;
    }
    auto* native = window->nativeInterface<QNativeInterface::Private::QWaylandWindow>();
    return native ? native->surface() : nullptr;
}

bool followSurface(
    QWindow* window, QObject* context, std::function<void()> onCreated, std::function<void()> onDestroyed)
{
    if (!window || !context) {
        return false;
    }
    auto* native = window->nativeInterface<QNativeInterface::Private::QWaylandWindow>();
    if (!native) {
        return false;
    }
    if (onCreated) {
        QObject::connect(
            native, &QNativeInterface::Private::QWaylandWindow::surfaceCreated, context, std::move(onCreated));
    }
    if (onDestroyed) {
        QObject::connect(
            native, &QNativeInterface::Private::QWaylandWindow::surfaceDestroyed, context, std::move(onDestroyed));
    }
    return true;
}

} // namespace vela::wayland
