// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// One keyboard and accessibility stop. The host owns the binding,
// including a service's pending or refused request.
Card {
    id: row
    nameControls: false
    required property bool checked
    property alias usable: toggle.usable
    readonly property alias control: toggle
    property alias controlName: toggle.objectName
    property string accessibleName: title
    signal requested(bool value)
    trailing: PreferenceSwitch {
        id: toggle
        value: row.checked
        Accessible.name: row.accessibleName
        onRequested: next => row.requested(next)
    }
}
