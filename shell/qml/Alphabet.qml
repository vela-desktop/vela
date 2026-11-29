// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// The alphabet beside Start's "All apps" (docs/start-menu.md §5.3): every
// letter that has apps, sized to fit. Under the pointer the letters near it
// swell and push out towards the list in a wave, and the list follows the
// letter (rowRequested); a click, or a drag along it, keeps the place, else
// the list goes back when the pointer leaves (released). With reduced motion
// only the letter under the pointer is marked. A dot marks a letter with a
// new app (§5.6).
//
// Cost: at most the alphabet's letters move, by scale and translation, never
// by layout.
Item {
    id: alphabet

    // [{letter, row, isNew}], AppModel.letters.
    property var letters: []
    // The letter under the pointer, -1 when it's away.
    readonly property int hoveredIndex: pointer >= 0 ? Math.max(0, Math.min(letters.length - 1, Math.floor(pointer))) : -1
    // Where the pointer is, in letters from the top; -1 when it's away.
    property real pointer: -1
    // A click or a drag along it chose the place.
    property bool kept: false
    signal rowRequested(int row)
    signal released()

    implicitWidth: 24
    readonly property real step: letters.length > 0 ? Math.min(22, height / letters.length) : 0
    // How far the wave reaches, in letters, and how much it swells.
    readonly property real reach: 3

    Accessible.role: Accessible.List
    Accessible.name: qsTr("Alphabet")

    Column {
        id: column
        objectName: "alphabetLetters"
        width: parent.width
        y: Math.max(0, (alphabet.height - alphabet.step * alphabet.letters.length) / 2)

        Repeater {
            model: alphabet.letters

            delegate: Item {
                id: entry
                required property var modelData
                required property int index
                // 1 under the pointer, 0 beyond the wave.
                readonly property real near: alphabet.pointer < 0 ? 0
                    : Math.max(0, 1 - Math.abs(index + 0.5 - alphabet.pointer) / alphabet.reach)
                readonly property real swell: near * Theme.motion
                width: column.width
                height: alphabet.step
                z: near

                Accessible.role: Accessible.ListItem
                Accessible.name: modelData.letter

                Text {
                    objectName: "alphabetLetter"
                    anchors.centerIn: parent
                    text: entry.modelData.letter
                    color: entry.index === alphabet.hoveredIndex ? Theme.accent : Theme.textSecondary
                    font.pixelSize: Math.max(8, Math.min(Theme.fontCaption, alphabet.step * 0.8))
                    font.weight: entry.index === alphabet.hoveredIndex ? Font.Bold : Font.DemiBold
                    scale: 1 + 1.2 * entry.swell
                    transform: Translate { x: (alphabet.LayoutMirroring.enabled ? 1 : -1) * 26 * entry.swell }
                }
                Rectangle {
                    objectName: "alphabetNew"
                    visible: entry.modelData.isNew === true
                    anchors { right: parent.right; verticalCenter: parent.verticalCenter }
                    width: 4
                    height: 4
                    radius: 2
                    color: Theme.accent
                }
            }
        }
    }

    MouseArea {
        id: mouse
        anchors.fill: parent
        hoverEnabled: true
        preventStealing: true

        function follow(y, keep) {
            if (alphabet.step <= 0) {
                return
            }
            const before = alphabet.hoveredIndex
            alphabet.pointer = Math.max(0, Math.min(alphabet.letters.length - 0.001, (y - column.y) / alphabet.step))
            if (keep) {
                alphabet.kept = true
            }
            if (alphabet.hoveredIndex !== before || keep) {
                alphabet.rowRequested(alphabet.letters[alphabet.hoveredIndex].row)
            }
        }

        onPositionChanged: mouse => follow(mouse.y, pressed)
        onPressed: mouse => follow(mouse.y, true)
        onExited: {
            alphabet.pointer = -1
            if (!alphabet.kept) {
                alphabet.released()
            }
            alphabet.kept = false
        }
    }
}
