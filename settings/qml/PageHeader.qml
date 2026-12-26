// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound
import QtQuick
import Vela.Controls

// The page title with the path, like Windows 11: "System  ›  Display", where
// the earlier pieces are links. In a narrow window the path shrinks to fit, and
// past a readable size the page's own name is cut.
Row {
    id: header
    property var crumbs: [] // [{name, title}]
    signal navigate(string name)
    spacing: 12

    property real maximumWidth: Infinity
    FontMetrics {
        id: metrics
        font.pixelSize: Theme.fontTitle
        font.weight: Theme.weightEmphasis
    }
    readonly property int fontSize: {
        const gaps = (header.crumbs.length - 1) * 24
        const natural = header.crumbs.reduce((sum, crumb) => sum + metrics.advanceWidth(crumb.title), 0)
            + (header.crumbs.length - 1) * metrics.advanceWidth("›")
        return natural + gaps <= header.maximumWidth ? Theme.fontTitle
            : Math.max(20, Math.floor(Theme.fontTitle * (header.maximumWidth - gaps) / natural))
    }

    Repeater {
        model: header.crumbs
        delegate: Row {
            id: piece
            required property var modelData
            required property int index
            readonly property bool current: index === header.crumbs.length - 1
            spacing: 12
            Text {
                id: crumb
                text: piece.modelData.title
                width: piece.current ? Math.max(0, Math.min(implicitWidth, header.maximumWidth - piece.x)) : implicitWidth
                elide: Text.ElideRight
                color: piece.current ? Theme.text : crumbMouse.containsMouse ? Theme.textSecondary : Theme.textTertiary
                font.pixelSize: header.fontSize
                // Expressive: M3's emphasized headline (Bold).
                font.weight: Theme.weightEmphasis
                MouseArea {
                    id: crumbMouse
                    anchors.fill: parent
                    enabled: !piece.current
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: header.navigate(piece.modelData.name)
                }
            }
            Text {
                visible: !piece.current
                anchors.verticalCenter: crumb.verticalCenter
                text: "›"
                color: Theme.textTertiary
                font.pixelSize: header.fontSize - 4
            }
        }
    }
}
