// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQuick.Templates as T

// Let the owning view dispatch the shortcut. Setting shortcut on each
// tab's action would register competing shortcuts in the same window.
T.Action {
    id: command
    required property string commandId
    property string hint
    property string tooltip: text

    // A live command and its overflow entry share a target. A context
    // menu may capture a different one when it opens. The host then
    // supplies its own check, independent of the current selection.
    function menuEntry(accept, available) {
        const owner = command
        return {
            commandId: owner.commandId,
            get icon() { return owner?.icon.name ?? "" },
            get text() { return owner?.text ?? "" },
            get shortcut() { return owner?.hint ?? "" },
            get enabled() { return !!owner && (available ? available() : owner.enabled) },
            action: () => {
                if (owner && (available ? available() : owner.enabled)) {
                    if (accept)
                        accept()
                    else
                        owner.trigger()
                }
            }
        }
    }
}
