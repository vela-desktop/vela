// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls

Item {
    id: root
    width: 200
    height: 100

    Item { id: other; x: 80.125; y: 1.25 }
    Item {
        id: row
        // A transition on an ordinary item must not suspend alignment.
        property bool moving: true
        x: 2.375
        y: 3.75
        PixelAlignedItem {
            id: slot
            x: 7.25
            y: 10.625
            width: 16
            height: 16
        }
    }

    Flickable {
        id: list
        x: 42.375
        y: 1.125
        width: 48
        height: 96
        contentHeight: 1000
        transform: Translate { id: transition }
        Icon {
            id: glyph
            y: 40.625
            size: 18
        }
    }

    TestCase {
        name: "PixelAlignment"
        when: windowShown

        function checkPlacement(item) {
            // The offscreen test has one screen with the window's scale.
            const ratio = root.Screen.devicePixelRatio
            const snap = n => Math.round(n * ratio) / ratio
            const close = (a, b) => Math.abs(a - b) < 0.0001
            const origin = item.mapToItem(null, 0, 0)
            tryVerify(() => close(item.pixelRect.x + origin.x, snap(origin.x))
                && close(item.pixelRect.y + origin.y, snap(origin.y))
                && close(item.pixelRect.width, snap(item.width))
                && close(item.pixelRect.height, snap(item.height)))
        }

        function test_moving_ancestors_and_resizing() {
            checkPlacement(slot)
            row.x += 0.375
            row.y -= 0.25
            checkPlacement(slot)
            row.parent = other
            checkPlacement(slot)
            other.y += 0.375
            checkPlacement(slot)
            slot.width = 18.25
            slot.height = 15.75
            checkPlacement(slot)
            compare(slot.x, 7.25)
            compare(slot.y, 10.625)
        }

        function test_icon_during_motion() {
            checkPlacement(glyph)
            const offset = glyph.pixelRect
            transition.x = 0.375
            waitForRendering(list)
            compare(glyph.pixelRect, offset)
            transition.x = 0
            list.flick(0, -900)
            tryVerify(() => list.moving && list.contentY > 0)
            compare(glyph.pixelRect, offset)
            list.cancelFlick()
            tryVerify(() => !list.moving)
            checkPlacement(glyph)
            list.contentY = 12.375
            checkPlacement(glyph)
            compare(glyph.sourceSize, Qt.size(18, 18))
            compare(glyph.width, 18)
            compare(glyph.height, 18)
        }
    }
}
