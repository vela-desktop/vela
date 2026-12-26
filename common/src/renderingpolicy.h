// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

class QQuickWindow;

namespace vela::rendering {

// Configure before constructing Qt Quick text. Individual QML Text elements
// can override renderType for an explicitly documented special case.
void configureTextRenderer();

// Separate concern: grayscale SDF coverage for translucent Vela surfaces.
// An explicitly supplied Qt antialiasing environment choice is respected.
void configureGrayscaleAntialiasing();

// Explicit and idempotent: call before QGuiApplication / Qt Quick startup.
void configureApplication();

// Select the process renderer after QGuiApplication and before any windows,
// presenting without FIFO so a hidden surface cannot stop the process.
// This never changes the environment of child processes.
void selectVulkan();

// Call before showing the window. Verify each new scene graph on its render thread.
void requireVulkan(QQuickWindow* window);

} // namespace vela::rendering
