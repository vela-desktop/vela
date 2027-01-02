// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

MouseArea {
    id: tab
    required property string modelData
    required property int index
    required property int current
    width: label.implicitWidth + 24

    BodyText {
        id: label
        anchors.centerIn: parent
        text: tab.modelData
        color: tab.current === tab.index ? Theme.text : Theme.textSecondary
        font.weight: tab.current === tab.index ? Font.DemiBold : Font.Normal
    }
    Rectangle {
        anchors { horizontalCenter: parent.horizontalCenter; bottom: parent.bottom }
        width: 20
        height: 3
        radius: 1.5
        color: Theme.accent
        visible: tab.current === tab.index
    }
}
