// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// Each window leaves room for its own shadow (docs/visual-coherence.md
// §6.9). Dialogs shrink into place. OSDs slide in or just fade.
PanelMotion {
    id: motion
    required property OverlaySurface surface
    readonly property real room: shadow.reach

    x: room
    y: room
    scaleFrom: surface.osd ? 1 : 1.05
    duration: surface.osd ? Theme.slow : Theme.normal

    Shadow {
        id: shadow
        target: motion.surface
        depth: motion.surface.osd ? Theme.shadow.flyout : Theme.shadow.dialog
        radius: motion.surface.radius
    }
}
