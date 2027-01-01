// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as C
import Vela.Controls

Dialog {
    id: dialog
    required property var backend
    property string action
    property var target: null
    property string sourceId
    readonly property bool importing: action === "import"
    readonly property bool adding: action === "add"
    readonly property bool removing: action === "remove"
    readonly property var sources: importing && backend.state === "ready" ? backend.sources : []
    readonly property bool gnome: importing && sources.some(source => source.id === sourceId && source.kind === "gnome")
    readonly property bool missing: importing && sources.length === 0
    readonly property bool tooLong: label.length > 256 || account.length > 256 || secretField.length > 4096
    readonly property bool valid: !backend.busy && !backend.pending
        && !tooLong && (removing ? !!target : (secretField.length > 0 || gnome)
        && (adding ? label.text.trim() !== "" : importing ? sourceId !== "" : !!target?.editable))

    function begin(operation, entry = null) {
        if (visible || backend.busy || (entry && backend.pending) || backend.state !== "ready")
            return
        target = entry
        action = operation
        open()
        if (adding)
            label.forceActiveFocus()
        else if (importing && !missing)
            archives.forceActiveFocus(Qt.TabFocusReason)
        else if (!removing && !missing)
            secretField.forceActiveFocus()
    }

    // Assigning empty text also discards undo history. Do this before the
    // fade ends, including when another process locks the collection.
    function clearFields() {
        secretField.text = ""
        label.text = ""
        account.text = ""
        sourceId = ""
        target = null
    }
    function dismiss() {
        close()
        clearFields()
    }
    onSourcesChanged: {
        if (visible && importing && sourceId && !sources.some(source => source.id === sourceId))
            dismiss()
    }
    onVisibleChanged: if (!visible) action = ""

    onChosen: value => {
        try {
            if (value !== "apply" || !valid || backend.state !== "ready")
                return
            if (adding)
                backend.add(label.text.trim(), account.text.trim(), secretField.text)
            else if (importing)
                backend.importFrom(sourceId, secretField.text)
            else if (removing)
                backend.remove(target.id)
            else if (action === "update")
                backend.update(target.id, secretField.text)
        } finally {
            clearFields()
        }
    }

    title: adding ? qsTr("Add a credential")
        : importing ? qsTr("Import credentials")
        : removing ? qsTr("Delete this credential?") : qsTr("Change password")
    text: missing ? qsTr("No archives found. Check the keyrings and kwalletd folders in $XDG_DATA_HOME (usually ~/.local/share), then refresh.")
        : importing ? qsTr("Choose a KWallet or GNOME Keyring archive to copy into Vela Secrets. Originals stay in place. Existing credentials are skipped.")
        : removing ? qsTr("This permanently deletes the saved copy. Apps may lose access to accounts or encrypted data.")
        : adding ? qsTr("The name and account are visible to apps. Enter secrets only in the password field.")
        : qsTr("This replaces the saved password. It does not change the password on the service.")
    // Enter must never delete a credential from the initial focus.
    buttons: missing ? [{ text: qsTr("Close"), value: "cancel", accent: true }] : [
        { text: adding ? qsTr("Add") : importing ? qsTr("Import") : removing ? qsTr("Delete") : qsTr("Save"),
          value: "apply", accent: !removing, enabled: valid },
        { text: qsTr("Cancel"), value: "cancel", accent: removing }
    ]

    Column {
        width: parent.width
        spacing: 12

        CredentialSummary {
            width: parent.width
            visible: !!dialog.target
            entry: dialog.target
        }
        ListView {
            id: archives
            objectName: "archives"
            width: parent.width
            height: Math.min(contentHeight, 144) + topMargin + bottomMargin
            leftMargin: 4
            topMargin: 4
            bottomMargin: 4
            spacing: 8
            visible: dialog.importing && !dialog.missing
            model: dialog.sources
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            activeFocusOnTab: true
            keyNavigationEnabled: true
            WheelScroll {}
            C.ScrollBar.vertical: C.ScrollBar {}
            delegate: ListItem {
                id: archive
                required property var modelData
                required property int index
                width: archives.width - 12
                height: Math.max(48, archiveName.height + 16)
                focusPolicy: Qt.NoFocus
                Accessible.name: archiveName.text
                Accessible.checkable: true
                Accessible.checked: checked
                checked: dialog.sourceId === modelData.id
                onClicked: {
                    if (dialog.sourceId !== modelData.id)
                        secretField.text = ""
                    archives.currentIndex = index
                    dialog.sourceId = modelData.id
                    secretField.forceActiveFocus()
                }
                Rectangle {
                    anchors { left: parent.left; leftMargin: 14; verticalCenter: parent.verticalCenter }
                    width: 18
                    height: width
                    radius: width / 2
                    color: "transparent"
                    border.color: Theme.controlStrokeStrong
                    Fill {
                        anchors { fill: parent; margins: 4 }
                        radius: width / 2
                        color: archive.checked ? Theme.accentFill : "transparent"
                    }
                }
                Text {
                    id: archiveName
                    anchors { left: parent.left; right: parent.right; leftMargin: 44; rightMargin: 16; verticalCenter: parent.verticalCenter }
                    text: (archive.modelData.kind === "kwallet" ? "KWallet" : "GNOME Keyring") + " · " + archive.modelData.name
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    font.pixelSize: Theme.fontBody
                    font.weight: archive.checked ? Theme.weightEmphasis : Theme.weightLabel
                    color: Theme.text
                }
            }
        }
        Column {
            width: parent.width
            visible: dialog.adding
            spacing: 6
            Text {
                id: nameLabel
                text: qsTr("Name")
                color: Theme.text
                font.pixelSize: Theme.fontBody
            }
            TextBox {
                id: label
                objectName: "name"
                width: parent.width
                Accessible.name: nameLabel.text
                onAccepted: account.forceActiveFocus()
            }
        }
        Column {
            width: parent.width
            visible: dialog.adding
            spacing: 6
            Text {
                id: accountLabel
                text: qsTr("Account (optional)")
                color: Theme.text
                font.pixelSize: Theme.fontBody
            }
            TextBox {
                id: account
                objectName: "account"
                width: parent.width
                Accessible.name: accountLabel.text
                onAccepted: secretField.forceActiveFocus()
            }
        }
        Column {
            width: parent.width
            visible: !dialog.removing && !dialog.missing
            spacing: 6
            Text {
                id: passwordLabel
                text: dialog.gnome ? qsTr("Archive password (leave blank for an unprotected keyring)")
                    : dialog.importing ? qsTr("Archive password") : dialog.adding ? qsTr("Password") : qsTr("New password")
                width: parent.width
                wrapMode: Text.Wrap
                color: Theme.text
                font.pixelSize: Theme.fontBody
            }
            TextBox {
                id: secretField
                objectName: "password"
                width: parent.width
                password: true
                passwordMaskDelay: 0
                enabled: !dialog.importing || dialog.sourceId !== ""
                Accessible.name: passwordLabel.text
                onAccepted: dialog.accept()
            }
        }
        Text {
            visible: dialog.tooLong
            width: parent.width
            text: secretField.length > 4096 ? qsTr("The password can contain up to 4096 characters.")
                : qsTr("The name and account can each contain up to 256 characters.")
            wrapMode: Text.Wrap
            color: Theme.critical
            font.pixelSize: Theme.fontBody
        }
    }
}
