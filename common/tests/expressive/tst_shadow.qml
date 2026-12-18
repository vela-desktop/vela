// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls

// Shadow under the expressive theme: besides the four strips around the
// target, its corners inside the target's box, so M3's large round corners
// leave no lighter square in the shadow.
Item {
    id: root
    width: 600
    height: 500

    Item { id: panel; x: 100; y: 100; width: 200; height: 150 }
    Shadow { id: shadow; target: panel; radius: Theme.shapeExtraLarge }
    Item { id: small; x: 400; y: 100; width: 30; height: 20 }
    Shadow { id: smallShadow; target: small; radius: Theme.shapeExtraLarge }

    PanelMotion {
        id: motion
        x: 12
        y: 12
        width: root.width - 24
        height: root.height - 24
        Item { id: tray; anchors.fill: parent }
        Shadow { id: cached; target: tray; panelMotion: motion }
    }

    TestCase {
        name: "ShadowTravel"
        when: windowShown

        function test_overshoot_data() {
            return [
                { tag: "bottom", dx: 0, dy: 48 },
                { tag: "top", dx: 0, dy: -48 },
                { tag: "right", dx: 24, dy: 0 },
                { tag: "left", dx: -24, dy: 0 }
            ]
        }

        function test_overshoot(data) {
            motion.offset = Qt.point(data.dx, data.dy)
            motion.away = 0
            const strips = findChild(cached, "shadowStrips")
            const cache = strips.parent
            const w = cache.width
            const h = cache.height
            // Only the entry edge needs room. Four units keep it aligned
            // to physical pixels at 125% and 150%.
            const margin = Theme.spatialMotion && Theme.animationEffects ? 4 : 0
            compare(w, root.width + (data.dx ? margin : 0))
            compare(h, root.height + (data.dy ? margin : 0))
            compare(cache.mapToItem(root, 0, 0),
                    Qt.point(data.dx < 0 ? -margin : 0, data.dy < 0 ? -margin : 0))

            // Freeze the entrance at its furthest point past rest.
            motion.away = -motion.overshoot
            const start = cache.mapToItem(root, 0, 0)
            const end = cache.mapToItem(root, w, h)
            verify(start.x <= 0 && start.y <= 0, "missing top or left shadow")
            verify(end.x >= root.width && end.y >= root.height, "missing bottom or right shadow")
            compare(cache.width, w)
            compare(cache.height, h)
            compare(strips.mapToItem(tray, 0, 0), Qt.point(-cached.reach, -cached.reach))
        }
    }

    TestCase {
        name: "ShadowExpressive"
        when: windowShown

        function init() {
            if (!Theme.expressive)
                skip("with the expressive theme (the *-expressive ctest entries)")
        }

        function corners(item) {
            const list = []
            const pieces = findChild(item, "shadowStrips").children
            for (let i = 4; i < pieces.length; ++i) {
                if (pieces[i].width !== undefined && pieces[i].index !== undefined)
                    list.push(pieces[i])
            }
            return list
        }

        function test_the_corners_are_shadowed() {
            const pieces = corners(shadow)
            compare(pieces.length, 4)
            const r = Theme.shapeExtraLarge
            const at = pieces.map(p => [p.x - shadow.reach, p.y - shadow.reach, p.width, p.height])
            compare(at, [[0, 0, r, r], [200 - r, 0, r, r], [0, 150 - r, r, r], [200 - r, 150 - r, r, r]])
        }

        // A target smaller than its corners: no piece crosses its middle.
        function test_small_targets() {
            const pieces = corners(smallShadow)
            compare(pieces.length, 4)
            for (const piece of pieces)
                compare(piece.width, 10)
        }
    }
}
