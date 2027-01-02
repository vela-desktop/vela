// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound
import QtQuick
import Vela.Controls

Flickable {
    id: page
    required property int noteKey
    required property int revision
    required property string committed
    required property string draft
    required property bool saving
    required property bool failed
    required property bool conflict
    required property string currentTitle
    required property bool canSave
    signal edited(string title)
    signal save()
    signal restore()
    property alias editor: field

    clip: true
    boundsBehavior: Flickable.StopAtBounds
    contentHeight: body.y + body.height + Theme.pageInset
    WheelScroll {}

    function reveal() {
        const bottom = form.mapToItem(contentItem, 0, form.height).y
        contentY = Math.max(0, Math.min(field.mapToItem(contentItem, 0, 0).y - 16, bottom - height))
    }
    function edit() {
        field.forceActiveFocus(Qt.ShortcutFocusReason)
        reveal()
    }
    onHeightChanged: if (field.activeFocus) Qt.callLater(reveal)
    onNoteKeyChanged: contentY = 0

    Column {
        id: body
        width: Math.min(780, Math.max(0, page.width - 2 * Theme.pageInset))
        x: (page.width - width) / 2
        y: 12
        spacing: 20

        RoundClip {
            width: parent.width
            height: width * 250 / 900
            radius: Theme.radiusOverlay
            Image {
                anchors.fill: parent
                source: "postcard.svg"
                sourceSize: Qt.size(width, height)
                Accessible.ignored: true
            }
        }
        Column {
            width: parent.width
            spacing: 6
            RoleText {
                width: parent.width
                text: qsTr("Entry %1   ·   Revision %2").arg(page.noteKey).arg(page.revision)
                role: RoleText.Detail
            }
            RoleText {
                width: parent.width
                text: page.committed
                role: RoleText.Title
                elide: Text.ElideRight
            }
        }
        Column {
            id: form
            width: parent.width
            spacing: Theme.gap
            RoleText { id: label; role: RoleText.Label; text: qsTr("Title") }
            TextBox {
                id: field
                objectName: "titleEditor"
                width: parent.width
                text: page.draft
                Accessible.name: label.text
                Accessible.description: feedback.text
                maximumLength: 180
                readOnly: page.saving
                onTextEdited: page.edited(text)
                onActiveFocusChanged: if (activeFocus) page.reveal()
                onAccepted: if (!inputMethodComposing && page.canSave) page.save()
            }
            RoleText {
                id: feedback
                objectName: "feedback"
                width: parent.width
                role: RoleText.Detail
                visible: text !== ""
                color: page.failed ? Theme.critical : Theme.textSecondary
                text: page.conflict ? qsTr("Another window saved “%1”. Copy your draft before taking that version.").arg(page.currentTitle)
                    : page.failed ? qsTr("Couldn’t save. Your draft is still here.")
                    : page.saving ? qsTr("Saving…")
                    : !page.draft.trim() ? qsTr("Enter a title.") : ""
                onHeightChanged: if (field.activeFocus) Qt.callLater(page.reveal)
            }
            Flow {
                width: parent.width
                spacing: Theme.gap
                Button {
                    objectName: "saveButton"
                    visible: !page.conflict
                    accent: true
                    text: page.failed ? qsTr("Retry") : qsTr("Save")
                    enabled: page.canSave
                    onClicked: page.save()
                }
                Button {
                    objectName: "copyDraft"
                    visible: page.conflict
                    text: qsTr("Copy draft")
                    onClicked: {
                        page.edit()
                        field.selectAll()
                        field.copy()
                    }
                }
                Button {
                    objectName: "restore"
                    visible: page.conflict || page.draft !== page.committed
                    enabled: !page.saving
                    text: page.conflict ? qsTr("Use saved title") : qsTr("Discard changes")
                    onClicked: page.restore()
                }
            }
        }
    }
}
