// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// The owner supplies the displayed state (including pending requests).
// A synchronous refusal can leave it unchanged, with no notify signal.
Switch {
    id: control
    required property bool value
    signal requested(bool next)
    checked: value
    onToggled: {
        requested(checked)
        if (checked !== value)
            checked = Qt.binding(() => control.value)
    }
}
