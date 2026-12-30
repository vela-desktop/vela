// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQuick.Shapes
import Vela.Controls

// The ring's own line icons. Launchers keep their installed icon.
Item {
    id: glyph

    required property string name
    property color color: Theme.text
    width: 24
    height: width

    Shape {
        anchors.centerIn: parent
        width: 24
        height: 24
        scale: glyph.width / 24
        preferredRendererType: Shape.CurveRenderer
        ShapePath {
            strokeWidth: 1.8
            strokeColor: glyph.color
            fillColor: "transparent"
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin
            PathSvg {
                path: {
                    switch (glyph.name) {
                    case "media": return "M9 18V5L21 3V16 M9 18a3 3 0 1 1-6 0a3 3 0 1 1 6 0 M21 16a3 3 0 1 1-6 0a3 3 0 1 1 6 0"
                    case "work": return "M4 7H20Q22 7 22 9V18Q22 20 20 20H4Q2 20 2 18V9Q2 7 4 7Z M9 7V5Q9 3 11 3H13Q15 3 15 5V7 M2 13H22 M12 12V14"
                    case "system": return "M3 7H13 M19 7H21 M3 17H5 M11 17H21 M19 7a3 3 0 1 1-6 0a3 3 0 1 1 6 0 M11 17a3 3 0 1 1-6 0a3 3 0 1 1 6 0"
                    case "back": return "M20 12H4 M11 5L4 12L11 19"
                    case "next": return "M4 12H20 M13 5L20 12L13 19"
                    case "search": return "M17 10a7 7 0 1 1-14 0a7 7 0 1 1 14 0 M15 15L21 21"
                    case "lock": return "M5 10H19Q21 10 21 12V20Q21 22 19 22H5Q3 22 3 20V12Q3 10 5 10Z M7 10V7a5 5 0 1 1 10 0V10 M12 14V17"
                    case "file": return "M5 2H14L20 8V22H5Z M14 2V8H20 M9 13H16 M9 17H14"
                    case "text": return "M4 5V3H20V5 M12 3V21 M8 21H16"
                    case "pin": return "M6 3H18 M7 3V8L4 13V15H20V13L17 8V3 M12 15V22"
                    case "windows": return "M3 8H16V20H3Z M8 5V3H21V15H19"
                    case "apps": return "M3 3H10V10H3Z M14 3H21V10H14Z M3 14H10V21H3Z M14 14H21V21H14Z"
                    default: return ""
                    }
                }
            }
        }
    }
}
