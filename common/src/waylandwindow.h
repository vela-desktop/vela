// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// The single internal bridge to Qt's private QWaylandWindow native interface
// (qplatformwindow_p.h), which has no public Qt 6 equivalent for reading a
// QWindow's wl_surface or watching its creation and destruction.

#include <functional>

class QObject;
class QWindow;
struct wl_surface;

namespace vela::wayland {

// Returns the underlying wl_surface for `window`, or nullptr when the window
// has no Wayland surface yet (or is not running on Wayland).
wl_surface* surface(QWindow* window);

// Connects `onCreated` and `onDestroyed` to `window`'s Wayland surface
// lifecycle signals, scoped to `context`. Returns true if the window exposes
// the Wayland native interface and the connections were installed.
bool followSurface(
    QWindow* window, QObject* context, std::function<void()> onCreated, std::function<void()> onDestroyed);

} // namespace vela::wayland
