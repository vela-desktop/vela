// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

class QQuickWindow;

namespace vela::controls {

// Keep an application's root window across a compositor restart
// (docs/vulkan-device-loss.md). Call once per root window, before show().
// Its Vulkan swapchain is released before Qt replaces the Wayland
// connection, and the window is shown again on the new one. The engine,
// QML items and models stay alive. Does nothing on other platforms.
void recoverAfterReconnect(QQuickWindow* window);

} // namespace vela::controls
