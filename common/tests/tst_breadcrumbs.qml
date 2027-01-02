// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import QtTest
import Vela.Controls
import Vela.Test

Item {
    id: root
    width: 820
    height: 300
    property var visits: []
    property string initial
    property var earlier
    TextInput { id: editor; y: 80; width: 250; height: 36 }
    Breadcrumbs {
        id: trail
        width: 800
        overflowLabel: "Parents"
        items: []
        onActivated: key => root.visits.push("open " + key)
        onAlternate: key => root.visits.push("other " + key)
        onBranches: key => root.visits.push("list " + key)
        onShowMenu: (entries, opener, command) => {
            root.earlier = entries
            root.initial = command
        }
    }

    Component {
        id: title
        Breadcrumbs {
            width: 760
            heading: true
            fontSize: 20
            overflowLabel: "Up"
            items: [{ key: "system", title: "System" }]
        }
    }

    Component {
        id: owner
        LocationHistory {
            onRevisited: key => root.visits.push(key)
        }
    }
    TestCase {
        name: "Breadcrumbs"
        when: windowShown
        function crumb(index) { return findChild(trail, "crumb" + index) }
        function more() { return findChild(trail, "earlierLocations") }
        function init() {
            editor.forceActiveFocus()
            root.visits = []
            root.earlier = []
            root.initial = ""
            trail.heading = false
            trail.width = 800
            trail.items = [{ key: "a", title: "Work & home" },
                           { key: "b", title: "Work & home", menuTitle: "Subfolders" },
                           { key: "c", title: "<b>Yesterday's photos</b>" }]
            tryVerify(() => crumb(0) && crumb(2).visible && !more().visible)
        }

        function test_font_change_without_resize() {
            const bar = createTemporaryObject(title, root)
            const small = bar.visibleParts[0].allotted
            bar.fontSize = 32
            verify(bar.visibleParts[0].allotted > small)
            const label = findChild(bar, "crumbLabel")
            compare(label.font.pixelSize, 32)
            verify(!label.truncated)
            bar.fontSize = 20
            compare(bar.visibleParts[0].allotted, small)
        }

        function test_history_per_owner() {
            const a = createTemporaryObject(owner, root, {initial: "home"})
            const b = createTemporaryObject(owner, root)
            b.visit("folder")
            a.visit("documents")
            a.visit("notes")
            a.back()
            a.visit("documents")
            verify(a.canGoForward)
            a.forward()
            a.back()
            a.visit("new branch")
            verify(!a.canGoForward)
            a.forward()
            a.back()
            a.back()
            a.back()
            compare(root.visits, ["documents", "notes", "documents", "documents", "home"])
            compare(a.current, "home")
            compare(b.current, "folder")
            verify(!b.canGoBack && !b.canGoForward)
        }

        function test_input() {
            crumb(0).forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Right)
            verify(crumb(1).activeFocus)
            keyClick(Qt.Key_Down)
            keyClick(Qt.Key_Return)
            keyClick(Qt.Key_Tab)
            verify(findChild(trail, "branch1").activeFocus)
            keyClick(Qt.Key_Space)
            keyClick(Qt.Key_Right)
            verify(crumb(2).activeFocus)
            keyClick(Qt.Key_Enter)
            mouseClick(crumb(2), 8, 12, Qt.MiddleButton)
            verify(AccessibleProbe.press(crumb(0)))
            compare(root.visits, ["list b", "open b", "list b", "open c", "other c", "open a"])
        }

        function test_wrapped_selection() {
            crumb(1).forceActiveFocus(Qt.TabFocusReason)
            trail.width = 122
            tryVerify(() => more().activeFocus)
            compare(trail.hiddenCount, 2)
            const label = findChild(crumb(2), "crumbLabel")
            compare(label.textFormat, Text.PlainText)
            verify(label.truncated)
            compare(AccessibleProbe.state(crumb(2)).name, trail.items[2].title)
            keyClick(Qt.Key_Return)
            compare(root.initial, "b")
            compare(root.earlier[0].text, "Work && home")
            trail.width = 800
            tryVerify(() => crumb(1)?.activeFocus)
            root.earlier[1].action()
            trail.items = trail.items.slice(1)
            verify(!root.earlier[0].enabled)
            root.earlier[0].action()
            compare(root.visits, ["open b"])
        }

        function test_keep_current_and_leave_editor_alone() {
            crumb(2).forceActiveFocus(Qt.TabFocusReason)
            trail.width = 96
            tryVerify(() => crumb(2)?.activeFocus)
            editor.forceActiveFocus()
            trail.width = 800
            wait(20)
            verify(editor.activeFocus)
        }

        function test_reuse_between_press_and_release() {
            const target = crumb(1)
            mousePress(target, 6, 8)
            const items = trail.items.slice()
            items[1] = { key: "changed", title: "Work & home", menuTitle: "Other" }
            trail.items = items
            mouseRelease(target, 6, 8)
            compare(root.visits, [])
        }

        function test_heading() {
            // The title font can be considerably wider than the body
            // font in a minimal fontconfig environment. This case tests
            // the link before the heading, not overflow.
            trail.items = [{ key: "a", title: "A" }, { key: "b", title: "B" }, { key: "c", title: "C" }]
            trail.heading = true
            trail.width = 800
            tryVerify(() => crumb(1)?.visible && crumb(2)?.visible)
            verify(waitForRendering(trail))
            compare(crumb(2).focusPolicy, Qt.NoFocus)
            compare(AccessibleProbe.state(crumb(2)).role, Accessible.StaticText)
            mouseClick(crumb(2), 6, 8)
            mouseClick(crumb(1), 6, 8)
            compare(root.visits, ["open b"])
        }
    }
}
