// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls

// Shadow: its reach for each depth, and `above` and `below` cutting it next
// to the target, where another translucent panel is (docs/visual-coherence.md
// §6.9).
Item {
    id: root
    width: 600
    height: 500

    Item { id: panel; x: 100; y: 100; width: 200; height: 150 }
    Shadow { id: flyout; target: panel }
    Shadow { id: dialog; target: panel; depth: Theme.shadow.dialog }
    Shadow { id: cut; target: panel; above: 6; below: 10 }
    Component {
        id: temporary
        Item {
            id: holder
            width: 200
            height: 150
            Shadow { target: holder }
        }
    }

    PanelMotion {
        id: motion
        x: 12
        y: 30
        width: 200
        height: 300
        Item { id: lower; y: 150; width: 200; height: 150 }
        Shadow { id: cached; target: lower; panelMotion: motion }
    }

    TestCase {
        name: "Shadow"
        when: windowShown

        // The four strips, in their order: above, below, left, right.
        function strips(shadow) {
            const pieces = findChild(shadow, "shadowStrips")
            return [0, 1, 2, 3].map(i => pieces.children[i])
        }

        property Item watchedMaterial
        function test_default_material_dies_with_its_shadow() {
            // Exercise the real loader even on the software test backend.
            // Keep the shadow detached so the shader never needs to run.
            const shadow = createTemporaryObject(temporary, null)
            verify(shadow)
            const loader = strips(shadow)[0].children[0]
            for (let i = 0; i < 3; ++i) {
                loader.active = true
                compare(loader.status, Loader.Ready)
                // Before Qt 6.9 the fallback owns its MultiEffect directly.
                const item = loader.item
                watchedMaterial = "material" in item ? item.material : item.children[1]
                verify(watchedMaterial)
                loader.active = false
                tryCompare(this, "watchedMaterial", null, 1000)
            }
        }

        function test_shadow_layer_aligns_to_window_and_strips_follow_target() {
            const pieces = findChild(cached, "shadowStrips")
            const layerItem = pieces.parent
            for (const y of [150, 100]) {
                lower.y = y
                compare(layerItem.mapToItem(root, 0, 0), Qt.point(0, 0))
                compare(layerItem.width, root.width)
                compare(layerItem.height, root.height)
                compare(pieces.mapToItem(lower, 0, 0), Qt.point(-cached.reach, -cached.reach))
            }
            lower.y = 150
        }

        function test_reach_of_each_depth() {
            compare(flyout.reach, 32 + 6 + 8)
            compare(dialog.reach, 48 + 16 + 8)
            compare(flyout.x, 100 - flyout.reach)
            compare(flyout.width, 200 + 2 * flyout.reach)
        }

        function test_whole_by_default() {
            const [top, bottom, left, right] = strips(flyout)
            compare(top.y, 0)
            compare(top.height, flyout.reach)
            compare(bottom.y, flyout.reach + 150)
            compare(bottom.height, flyout.reach)
            compare(left.height, 150)
            compare(right.x, flyout.reach + 200)
        }

        function test_cut_above_and_below() {
            const [top, bottom, left, right] = strips(cut)
            // Next to the target, as far as asked.
            compare(top.y + top.height, cut.reach)
            compare(top.height, 6)
            compare(bottom.y, cut.reach + 150)
            compare(bottom.height, 10)
            // The sides stay whole.
            compare(left.width, cut.reach)
            compare(right.width, cut.reach)
        }
    }
}
