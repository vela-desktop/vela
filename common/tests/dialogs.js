// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

.pragma library
.import Vela.Controls 1.0 as Controls

function panel(item) {
    return item.children.find(child => child instanceof Controls.PanelMotion)
}

// Between tests only, use the normal close request and closed handler,
// without starting another fade. An exit already in progress runs to the
// end: callers still wait for the dialog to hide.
function reset(item, close) {
    const motion = panel(item)
    const instant = motion.instantExit
    try {
        motion.instantExit = true
        close()
    } finally {
        motion.instantExit = instant
    }
}
