// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// A row of Start's "All apps" (docs/start-menu.md §5.3): the letter of its
// group in a narrow column on the left (on the first row of the letter
// only), the icon (32), the name in full a step above the body size, the
// line that tells it from an app of the same name (§5.5), and "New" (§5.6).
// A click launches it; the right button asks for its menu; it can be
// dragged out as its launcher, or onto the pinned apps (§6). When
// `letterClickable`, the letter is a button of its own (letterClicked), on a
// pill under the pointer, filled when it's the letter chosen.
LauncherRow {
    id: row

    required property string appId
    required property string name
    required property string letter
    required property bool firstOfLetter
    required property string secondLine
    required property bool isNew
    property bool letterClickable: false
    // All apps keeps only this row's letter.
    property bool letterChosen: false
    signal letterClicked()

    height: secondLine !== "" ? 56 : 48
    leftPadding: 4
    Accessible.name: isNew ? qsTr("%1, new").arg(name) : name
    Accessible.description: secondLine

    // A pin can be dropped on Start as well as on the desktop.
    Drag.keys: ["text/uri-list", "application/x-vela-start-pin"]
    Drag.mimeData: ({ "text/uri-list": launcherUrl.toString(), "application/x-vela-start-pin": appId })

    contentItem: Item {
        Item {
            id: letterColumn
            width: 28
            height: 28
            anchors.verticalCenter: parent.verticalCenter
            readonly property bool button: row.letterClickable && row.firstOfLetter

            Rectangle {
                objectName: "appRowLetterPill"
                anchors.fill: parent
                radius: width / 2
                visible: row.firstOfLetter && (row.letterChosen || (letterColumn.button && letterMouse.containsMouse))
                color: row.letterChosen ? Theme.accentFill : Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.18)
            }
            BodyText {
                objectName: "appRowLetter"
                anchors.fill: parent
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
                text: row.firstOfLetter ? row.letter : ""
                color: row.letterChosen ? Theme.accentText
                    : letterColumn.button && letterMouse.containsMouse ? Theme.accent : Theme.textSecondary
                font.weight: Font.DemiBold
            }
            // Over the row: a click here is the letter's, not a launch.
            MouseArea {
                id: letterMouse
                objectName: "appRowLetterButton"
                anchors.fill: parent
                enabled: letterColumn.button
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: row.letterClicked()
            }
        }
        Icon {
            id: icon
            anchors { left: letterColumn.right; leftMargin: 8; verticalCenter: parent.verticalCenter }
            name: row.iconName
            size: 32
            smooth: true
            mipmap: true
        }
        Column {
            anchors {
                left: icon.right
                leftMargin: 12
                right: newLabel.visible ? newLabel.left : parent.right
                rightMargin: newLabel.visible ? 8 : 0
                verticalCenter: parent.verticalCenter
            }
            spacing: 2

            Text {
                objectName: "appRowName"
                width: parent.width
                text: row.name
                color: row.expressive && row.selected ? Theme.secondaryContainerText : Theme.text
                font.pixelSize: Theme.fontBody + 1
                elide: Text.ElideRight
            }
            CaptionText {
                objectName: "appRowSecondLine"
                width: parent.width
                visible: text !== ""
                text: row.secondLine
                elide: Text.ElideRight
            }
        }
        // "New", at the end of the row.
        Rectangle {
            id: newLabel
            objectName: "appRowNew"
            visible: row.isNew
            anchors { right: parent.right; verticalCenter: parent.verticalCenter }
            width: newText.implicitWidth + 12
            height: newText.implicitHeight + 4
            radius: height / 2
            color: row.expressive ? Theme.primaryContainer : Theme.accentFill
            CaptionText {
                id: newText
                anchors.centerIn: parent
                text: qsTr("New")
                color: row.expressive ? Theme.primaryContainerText : Theme.accentText
                font.weight: Font.DemiBold
            }
        }
    }
}
