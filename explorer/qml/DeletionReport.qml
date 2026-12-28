// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls

// The progress card holds the operation summary. Only expand the list of
// per-item outcomes when the user asks for it, even for a large deletion.
Dialog {
    id: report
    objectName: "deletionReport"
    property var entries: []
    signal showFolder(string path)

    function outcome(row) {
        switch (row.status) {
        case "deleted": return qsTr("Deleted")
        case "changed": return qsTr("Changed or could not be verified")
        case "partial": return qsTr("Partly deleted")
        case "cancelled": return qsTr("Cancelled")
        case "record": return qsTr("Deleted. Recycle Bin record kept in %1").arg(row.recovery)
        case "kept": return qsTr("Remaining items kept in %1").arg(row.recovery)
        default: return qsTr("Could not delete")
        }
    }

    title: qsTr("Deletion results")
    dialogWidth: 620
    buttons: entries.some(row => row.recovery)
        ? [{ text: qsTr("Review"), value: "review" }, { text: qsTr("Close"), accent: true, value: "close" }]
        : [{ text: qsTr("Close"), accent: true, value: "close" }]
    onChosen: value => {
        if (value === "review") {
            const folders = new Set(entries.filter(row => row.recovery).map(row => row.recovery))
            folders.forEach(folder => report.showFolder(folder))
        }
    }

    ListView {
        id: results
        objectName: "deletionItems"
        width: parent.width
        height: Math.min(320, contentHeight)
        model: report.entries
        clip: true
        activeFocusOnTab: true
        boundsBehavior: Flickable.StopAtBounds
        keyNavigationEnabled: true
        WheelScroll {}
        delegate: Column {
            id: row
            required property var modelData
            width: results.width
            spacing: 4
            topPadding: 8
            bottomPadding: 8
            Accessible.role: Accessible.ListItem
            Accessible.name: path.text + ", " + outcome.text
            Text {
                id: path
                width: parent.width
                textFormat: Text.PlainText
                text: row.modelData.path
                font.pixelSize: Theme.fontBody
                color: Theme.text
                wrapMode: Text.WrapAnywhere
            }
            Text {
                id: outcome
                width: parent.width
                textFormat: Text.PlainText
                text: report.outcome(row.modelData)
                font.pixelSize: Theme.fontCaption
                color: row.modelData.status === "deleted" ? Theme.textSecondary : Theme.critical
                wrapMode: Text.Wrap
            }
        }
        FocusRing { visible: results.activeFocus; parent: results.parent; anchors.fill: results }
    }
}
