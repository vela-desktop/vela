// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// A button can survive several questions. A pointer or Space press
// belongs to the question that received it, even if a second input
// method has already answered that question before the release.
Button {
    required property var request
    signal answered()
    property var held: null
    onPressed: held = { request: request }
    onCanceled: held = null
    onClicked: {
        const matches = !held || held.request === request
        // Enter may have emitted clicked() while a pointer is still down.
        if (!pressed)
            held = null
        if (matches && visible && enabled)
            answered()
    }
}
