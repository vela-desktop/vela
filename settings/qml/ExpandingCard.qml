// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// The header and the open body share a single outline. The caller only
// builds its entries while expanded, keeping the header available to Tab.
Column {
    id: card
    default property alias content: frame.data
    property alias icon: header.icon
    property alias title: header.title
    property alias description: header.description
    required property string namePrefix
    required property real bodyHeight
    property bool expanded: false
    width: parent ? parent.width : 0

    function takeFocus() {
        header.takeFocus()
    }

    Card {
        id: header
        objectName: card.namePrefix + "Header"
        clickable: true
        last: !card.expanded
        trailing: Chevron {
            anchors.verticalCenter: parent.verticalCenter
            down: true
            rotation: card.expanded ? 180 : 0
            color: Theme.textSecondary
        }
        onClicked: card.expanded = !card.expanded
    }
    Fill {
        id: frame
        objectName: card.namePrefix + "Body"
        visible: card.expanded
        width: parent.width
        height: visible ? card.bodyHeight : 0
        color: Theme.card
        radius: 0
        bottomLeftRadius: Theme.radiusCard
        bottomRightRadius: Theme.radiusCard
        border.width: 1
        border.color: Theme.cardStroke
    }
}
