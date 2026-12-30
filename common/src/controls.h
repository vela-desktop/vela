// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Vela.Controls' C++ singletons: the look (Style: light or dark, accent, Mica,
// icons), the compositor's blur (Effects), side-button navigation (Navigation)
// and the date formats (Dates). The app creates them with install(), before
// loading QML.

#include "appearance.h"

class BackgroundEffects;
class QQmlEngine;

namespace vela::controls {

// Mode::Shell for system UI (the shell, the polkit dialog), Mode::Apps for
// apps. Also registers the icons (image://icon/...). Returns Style: call its
// watch() to follow Settings live (after the first frame, if startup counts).
// Rendering is configured explicitly by each Vela UI app, not by linking
// the controls library.
Appearance* install(QQmlEngine& engine, Appearance::Mode mode);

// The same application-owned object as QML's Effects, null before install().
BackgroundEffects* effects();

} // namespace vela::controls
