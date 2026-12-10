// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

.pragma library

// Ctrl+Shift+2/3/4/6 pick the view. Shift turns the digit key into a symbol
// that depends on the layout ("@", "\"", "£", "&", "§"...), and on AZERTY the
// digits need Shift themselves: the physical key decides. `scanCode` is the
// XKB keycode (Wayland and X11): 10 to 18 are the keys 1 to 9, 19 is 0.
function viewModeFor(key, scanCode) {
    let digit = -1
    if (key >= Qt.Key_0 && key <= Qt.Key_9)
        digit = key - Qt.Key_0
    else if (scanCode >= 10 && scanCode <= 19)
        digit = (scanCode - 9) % 10
    return digit === 2 ? "large" : digit === 3 ? "medium" : digit === 4 ? "small" : digit === 6 ? "details" : ""
}
