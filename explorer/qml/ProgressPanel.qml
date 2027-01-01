// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// The overlay is always sized explicitly. A long-running copy must stay
// visible even if an implicit size or Repeater layout would otherwise collapse.
Item {
    id: root
    signal showDeletionResults(int job)
    objectName: "transferProgressPanel"
    width: Math.min(380, Math.max(220, parent ? parent.width - 32 : 380))
    // The backend maintains active jobs first with granular row updates.
    readonly property int jobCount: jobList.count
    readonly property int cardHeight: 116
    readonly property int gap: 8
    height: Math.min(Math.max(0, parent ? parent.height - 96 : 500),
                     jobCount * cardHeight + Math.max(0, jobCount - 1) * gap)
    visible: jobCount > 0

    ListView {
        id: jobList
        objectName: "transferJobsList"
        anchors.fill: parent
        spacing: root.gap
        clip: true
        WheelScroll {}
        model: Ops.jobModel
        interactive: contentHeight > height
        // Even if the user was scrolled down through old errors, new jobs
        // take focus at the top rather than remaining outside the viewport.
        onCountChanged: if (count > 0) Qt.callLater(() => positionViewAtBeginning())

        // Expressive: each transfer an M3 card (medium corners, no outline)
        // with M3's linear progress indicator (4, primary on secondary
        // container).
        delegate: Rectangle {
            id: card
            readonly property bool expressive: Theme.expressive
            required property var modelData
            objectName: "transferJob:" + modelData.id
            readonly property bool indeterminate: !modelData.finished && modelData.total <= 0
            readonly property real fraction: modelData.total > 0
                ? Math.max(0, Math.min(1, modelData.done / modelData.total)) : 0
            width: ListView.view.width
            height: root.cardHeight
            radius: expressive ? Theme.shapeMedium : Theme.radiusOverlay
            color: Theme.dialog
            border.width: expressive ? 0 : 1
            border.color: Theme.dialogStroke
            Accessible.role: Accessible.Pane
            Accessible.name: card.modelData.title

            Text {
                x: 16
                y: 12
                width: parent.width - 64 - (results.visible ? results.width + 4 : 0)
                textFormat: Text.PlainText
                height: 36
                text: card.modelData.error !== "" ? card.modelData.error
                    : card.modelData.finished ? card.modelData.doneTitle
                    : card.modelData.title
                color: card.modelData.error !== "" ? Theme.critical : Theme.text
                font.pixelSize: Theme.fontBody
                maximumLineCount: 2
                wrapMode: Text.Wrap
                elide: Text.ElideRight
            }
            ToolButton {
                id: results
                objectName: "deletionResults:" + card.modelData.id
                anchors { right: parent.right; top: parent.top; rightMargin: 44; topMargin: 8 }
                visible: card.modelData.hasResults === true
                width: 32
                height: 32
                icon.name: "view-list-details"
                tooltip: qsTr("Deletion results")
                onClicked: root.showDeletionResults(card.modelData.id)
            }
            ToolButton {
                objectName: "transferCancelButton:" + card.modelData.id
                anchors { right: parent.right; top: parent.top; rightMargin: 8; topMargin: 8 }
                width: 32
                height: 32
                icon.name: "window-close"
                tooltip: card.modelData.finished ? qsTr("Dismiss") : qsTr("Cancel transfer")
                onClicked: card.modelData.finished
                    ? Ops.dismissJob(card.modelData.id) : Ops.cancelJob(card.modelData.id)
            }
            Text {
                x: 16
                y: 53
                width: parent.width - 32
                textFormat: Text.PlainText
                text: card.modelData.finished
                    ? (card.modelData.error !== "" ? qsTr("Transfer incomplete") : qsTr("Completed"))
                    : card.indeterminate ? (card.modelData.current || qsTr("Preparing transfer…"))
                    : qsTr("%1% complete").arg(Math.round(card.fraction * 100))
                        + (card.modelData.current !== "" ? " · " + card.modelData.current : "")
                color: Theme.textSecondary
                font.pixelSize: Theme.fontCaption
                elide: Text.ElideMiddle
            }
            Rectangle {
                objectName: "transferTrack"
                x: 16
                y: card.expressive ? 91 : 90
                width: parent.width - 32
                height: card.expressive ? 4 : 6
                radius: height / 2
                color: card.expressive ? Theme.secondaryContainer : Theme.control
                clip: true
                Rectangle {
                    width: parent.width * (card.indeterminate ? 0.32 : card.fraction)
                    property real phase: 0
                    x: card.indeterminate && Theme.animationEffects ? phase * (parent.width + width) - width : 0
                    NumberAnimation on phase {
                        running: card.indeterminate && card.visible && Theme.animationEffects
                        from: 0
                        to: 1
                        duration: Theme.longDuration * 4
                        loops: Animation.Infinite
                    }
                    height: parent.height
                    radius: height / 2
                    color: card.modelData.error !== "" ? Theme.critical : Theme.accentFill
                    Behavior on width { NumberAnimation { duration: Theme.normal } }
                }
            }
        }
    }
}
