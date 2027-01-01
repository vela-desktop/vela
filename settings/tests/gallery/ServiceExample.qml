// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound
import QtQuick
import Vela.Controls
import Vela.Gallery

// Packaged beside the production SwitchRow by the gallery only.
Example {
    id: page
    guide: qsTr("Toggle twice, refuse the previous request, then remove the service while a reply is pending.")
    focusHint: qsTr("Press Space on the switch. Tab to a reply and press Enter.")
    start: service.connected ? row.control : toggle
    property alias client: service
    FakeService { id: service }

    SwitchRow {
        id: row
        title: qsTr("Sync notebooks")
        controlName: "sync"
        checked: service.value
        usable: service.connected
        description: !service.connected ? qsTr("Service unavailable")
            : service.refused ? qsTr("Request refused")
            : service.pending ? qsTr("Waiting for reply %1").arg(service.requests)
            : qsTr("Up to date")
        onRequested: value => {
            service.ask(value)
            page.record(qsTr("Request %1").arg(service.requests))
        }
    }

    Flow {
        width: page.available
        spacing: 10
        Button {
            id: toggle
            objectName: "connection"
            text: service.connected ? qsTr("Remove service") : qsTr("Restore service")
            onClicked: {
                service.toggleService()
                page.record(row.description)
            }
        }
        Button {
            objectName: "older"
            enabled: service.requests >= 2
            text: qsTr("Refuse previous")
            onClicked: {
                service.reply(service.requests - 1, false)
                page.record(qsTr("Old reply"))
            }
        }
        Button {
            objectName: "accept"
            enabled: service.pending
            text: qsTr("Accept")
            onClicked: {
                service.reply(service.requests, true)
                page.record(row.description)
            }
        }
        Button {
            objectName: "refuse"
            enabled: service.pending
            text: qsTr("Refuse")
            onClicked: {
                service.reply(service.requests, false)
                page.record(row.description)
            }
        }
    }
}
