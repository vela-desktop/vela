// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound
import QtQuick
import Vela.Controls

Example {
    id: page
    guide: qsTr("Try a click, a long press and a drag. Dragging previews each change and commits once on release.")
    focusHint: qsTr("Tab through the button, field, switch, slider and list. Use Space to toggle and arrow keys to adjust.")
    start: add
    property int previews: 0
    property int commits: 0
    property int selected: 0

    Flow {
        width: page.available
        spacing: 10
        Button {
            id: add
            objectName: "add"
            text: qsTr("Add")
            accent: true
            onClicked: page.record(text)
        }
        Button { text: qsTr("Unavailable"); enabled: false }
    }
    TextBox {
        id: entry
        objectName: "name"
        width: page.available
        placeholderText: qsTr("Sample name")
        Accessible.name: placeholderText
        onAccepted: if (!inputMethodComposing) page.record(qsTr("Name accepted"))
    }
    Row {
        spacing: 18
        RoleText { id: caption; text: qsTr("Show lines"); anchors.verticalCenter: parent.verticalCenter }
        Switch {
            objectName: "lines"
            Accessible.name: caption.text
            onToggled: page.record(checked ? qsTr("Lines visible") : qsTr("Lines hidden"))
        }
        Switch { enabled: false; checked: true; showLabel: false; Accessible.name: qsTr("Disabled switch") }
    }

    Column {
        width: page.available
        spacing: 6
        RoleText { id: zoom; width: parent.width; text: qsTr("Zoom · %1%").arg(Math.round(slider.value)); role: RoleText.Label }
        Slider {
            id: slider
            objectName: "zoom"
            width: parent.width
            Accessible.name: zoom.text
            from: 50
            to: 200
            value: 100
            stepSize: 1
            mark: 100
            onMoved: ++page.previews
            onReleased: value => {
                ++page.commits
                page.record(qsTr("Zoom · %1%").arg(Math.round(value)))
            }
        }
        RoleText {
            width: parent.width
            text: qsTr("Changes %1 · Commits %2").arg(page.previews).arg(page.commits)
            role: RoleText.Detail
        }
    }
    Column {
        width: page.available
        spacing: 5
        Repeater {
            model: [qsTr("Small thumbnails"), qsTr("Large thumbnails"), qsTr("Automatic")]
            ListItem {
                id: row
                required property int index
                required property string modelData
                width: parent.width
                height: 46
                checked: page.selected === index
                Accessible.name: modelData
                Accessible.role: Accessible.ListItem
                Accessible.selectable: true
                Accessible.selected: checked
                Accessible.onPressAction: clicked()
                onClicked: { page.selected = index; page.record(modelData) }
                RoleText {
                    anchors { left: parent.left; right: parent.right; margins: 16; verticalCenter: parent.verticalCenter }
                    text: row.modelData
                    elide: Text.ElideRight
                    color: row.expressive && row.checked ? Theme.secondaryContainerText : Theme.text
                }
            }
        }
    }
}
