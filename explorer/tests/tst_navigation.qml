// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import "../qml"
import "../../common/tests/colors.js" as Colors
import "../qml/viewkeys.js" as ViewKeys

// Files' navigation in the default look: the navigation pane (NavPane.qml)
// on the tests' places (FakePlaces.qml), the address bar (AddressBar.qml)
// on a fake tab, and the layer that holds them (FilesLayer.qml). Their
// colors against the live Theme, and what clicks and keys ask for.
Item {
    id: root
    width: 900
    height: 600

    // The tab the address bar drives: where it is and what it was asked.
    QtObject {
        id: tab
        property string location: "/home/ada/Documents/Notes"
        property bool isFolder: true
        property string mountingVolume: ""
        property var newTabMounts: []
        property bool canGoBack: true
        property bool canGoForward: false
        property bool canGoUp: true
        property bool showHidden: false
        property string title: "Notes"
        property var asked: []
        property QtObject menus: QtObject {
            property var opened: []
            property bool keyboard: false
            function open(entries, x, y, options) {
                opened = opened.concat([entries])
                keyboard = !!options?.keyboard
            }
        }
        function ask(what) { asked = asked.concat([what]) }
        function navigate(location) { ask("navigate " + location) }
        function openInNewTab(location) { ask("tab " + location) }
        function back() { ask("back") }
        function forward() { ask("forward") }
        function up() { ask("up") }
        function refresh() { ask("refresh") }
        function focusView() { ask("focusView") }
        function search(text) { ask("search " + text) }
        function showError(text) { ask("error " + text) }
    }

    AddressBar {
        id: bar
        width: parent.width
        tab: tab
    }
    FilesLayer {
        id: layer
        y: 60
        width: parent.width
        height: parent.height - 60
        NavPane {
            id: pane
            width: 240
            height: parent.height
            current: "/home/ada/Documents"
        }
    }
    SignalSpy { id: navigated; target: pane; signalName: "navigate" }
    SignalSpy { id: newTab; target: pane; signalName: "openInNewTab" }
    SignalSpy { id: volume; target: pane; signalName: "openVolume" }
    SignalSpy { id: volumeNewTab; target: pane; signalName: "openVolumeInNewTab" }
    SignalSpy { id: menu; target: pane; signalName: "contextMenu" }
    SignalSpy { id: operation; target: Ops; signalName: "asked" }
    Component { id: homePage; HomePage {} }
    Component { id: pcPage; ThisPcPage {} }

    TestCase {
        name: "FilesNavigation"
        when: windowShown

        function init() {
            mouseMove(root, 890, 590)
            tab.location = "/home/ada/Documents/Notes"
            tab.isFolder = true
            tab.asked = []
            tab.menus.opened = []
            pane.current = "/home/ada/Documents"
            bar.editing = false
            for (const spy of [navigated, newTab, volume, volumeNewTab, menu, operation])
                spy.clear()
        }

        function place(location) {
            return findChild(pane, "place:" + location)
        }

        // --- the navigation pane ---

        function test_places_in_order() {
            for (const location of ["home:", "/home/ada/Documents", "/home/ada/Pictures", "thispc:", "/", "/home/ada", "trash:"])
                verify(place(location), location)
            compare(findChild(place("/home/ada"), "label").text, "Ada")
            verify(place("/").y < place("/home/ada").y, "the drives, then the home folder, under This PC")
        }

        function test_the_place_in_use() {
            const docs = place("/home/ada/Documents")
            compare(docs.height, 32)
            compare(docs.radius, Theme.expressive ? 16 : Theme.radius)
            tryVerify(() => Colors.same(docs.color, Theme.selection), 5000)
            compare(findChild(docs, "selectionBar").visible, !Theme.expressive)
            verify(Colors.same(findChild(docs, "selectionBar").color, Theme.accentFill))
            compare(findChild(docs, "label").font.weight, Theme.expressive ? Theme.weightLabel : Font.Normal)
            verify(Colors.same(findChild(docs, "label").color, Theme.expressive ? Theme.secondaryContainerText : Theme.text))
            verify(!findChild(place("home:"), "selectionBar").visible)
        }

        function test_hover_and_clicks() {
            const home = place("home:")
            tryVerify(() => Colors.same(home.color, Theme.restLayer), 5000)
            mouseMove(home, 60, 16)
            tryVerify(() => Colors.same(home.color, Theme.hoverLayer), 5000)
            mouseClick(home, 60, 16)
            compare(navigated.count, 1)
            compare(navigated.signalArguments[0][0], "home:")
            mouseClick(place("/home/ada/Pictures"), 60, 16, Qt.MiddleButton)
            compare(newTab.signalArguments[0][0], "/home/ada/Pictures")
        }

        function test_touch_context_on_release() {
            const docs = place("/home/ada/Documents")
            const finger = touchEvent(docs)
            finger.press(0, docs, 60, 16).commit()
            wait(Qt.styleHints.mousePressAndHoldInterval + 150)
            compare(menu.count, 0)
            verify(!docs.hovered)
            finger.release(0, docs, 60, 16).commit()
            compare(menu.count, 1)
            compare(navigated.count, 0)
            compare(menu.signalArguments[0][0].map(e => e.text).indexOf("&Open"), 0)
            wait(40)
            verify(!docs.hovered)
            finger.press(0, docs, 60, 16).commit()
            finger.release(0, docs, 60, 16).commit()
            compare(menu.count, 1)
            compare(navigated.count, 1)
            tryVerify(() => !docs.touch.touching)
            mouseMove(docs, 70, 18)
            tryVerify(() => docs.hovered)
            mouseMove(root, 890, 590)
            tryVerify(() => !docs.hovered)
        }

        function test_keyboard_during_touch() {
            const docs = place("/home/ada/Documents")
            const finger = touchEvent(docs)
            finger.press(0, docs, 60, 16).commit()
            try {
                finger.move(0, docs, 108, 16).commit()
                tryVerify(() => docs.touch.touching && docs.touch.moved)
                docs.forceActiveFocus(Qt.TabFocusReason)
                keyClick(Qt.Key_Return)
                compare(navigated.count, 1)
                docs.Accessible.pressAction()
                compare(navigated.count, 2)
                keyClick(Qt.Key_Space)
                compare(navigated.count, 3)
            } finally {
                finger.release(0, docs, 108, 16).commit()
            }
            compare(navigated.count, 3)
            compare(menu.count, 0)
        }

        function test_flick_cancels_context() {
            const docs = place("/home/ada/Documents")
            const finger = touchEvent(docs)
            finger.press(0, docs, 60, 16).commit()
            wait(Qt.styleHints.mousePressAndHoldInterval + 150)
            finger.move(0, docs, 64, 66).commit()
            finger.release(0, docs, 64, 88).commit()
            compare(menu.count, 0)
            compare(navigated.count, 0)
            verify(!docs.pressed)
        }

        function test_the_chooser_only_opens_a_drive_on_activation() {
            pane.chooser = true
            try {
                const usb = place("")
                verify(usb)
                const finger = touchEvent(usb)
                finger.press(0, usb, 60, 16).commit()
                wait(600)
                finger.release(0, usb, 60, 16).commit()
                wait(32)
                mouseClick(usb, 60, 16, Qt.MiddleButton)
                mouseClick(usb, 60, 16, Qt.RightButton)
                compare(volume.count, 0)
                compare(volumeNewTab.count, 0)
                compare(menu.count, 0)
                finger.press(0, usb, 60, 16).commit()
                finger.release(0, usb, 60, 16).commit()
                compare(volume.count, 1)
                mouseClick(usb, 60, 16)
                compare(volume.count, 2)
                compare(volume.signalArguments[0][0], "usb-1")
                compare(navigated.count, 0)
            } finally {
                pane.chooser = false
            }
        }

        function test_an_unmounted_drive_is_mounted() {
            let usb = null
            for (let i = 0; i < pane.contentItem.children[0].children.length; ++i) {
                const child = pane.contentItem.children[0].children[i]
                if (child.volume === "usb-1")
                    usb = child
            }
            verify(usb)
            compare(usb.opacity, 0.7)
            mouseClick(usb, 60, 16)
            compare(volume.count, 1)
            compare(volume.signalArguments[0][0], "usb-1")
            compare(navigated.count, 0)
            // Middle-clicking an unmounted drive requests mounting into a new tab, never an empty tab.
            mouseClick(usb, 60, 16, Qt.MiddleButton)
            compare(volumeNewTab.count, 1)
            compare(volumeNewTab.signalArguments[0][0], "usb-1")
            compare(newTab.count, 0)
        }

        function test_keyboard_menu_keeps_its_volume() {
            const before = Places.drives
            const item = place("")
            verify(item)
            item.forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_F10, Qt.ShiftModifier)
            compare(menu.count, 1)
            const open = menu.signalArguments[0][0][0]
            verify(menu.signalArguments[0][3])
            Places.drives = [before[1], before[0]]
            tryVerify(() => place("")?.activeFocus)
            verify(open.enabled)
            open.action()
            compare(volume.count, 1)
            compare(volume.signalArguments[0][0], "usb-1")
            Places.drives = [before[0]]
            compare(open.enabled, false)
            Places.drives = before
        }
        function test_hold_a_place() {
            const docs = place("/home/ada/Documents")
            const f = touchEvent(docs)
            f.press(0, docs, 60, 16).commit()
            wait(600)
            compare(menu.count, 0)
            f.release(0, docs, 60, 16).commit()
            compare(menu.count, 1)
            compare(navigated.count, 0)
            wait(30)
            f.press(0, docs, 60, 16).commit()
            f.release(0, docs, 60, 16).commit()
            compare(navigated.count, 1)
        }

        function openArea(item, key) {
            if (item.itemKey === key)
                return item
            for (const child of item.children) {
                const match = openArea(child, key)
                if (match)
                    return match
            }
            return null
        }
        function test_touch_open_data() {
            return [{tag: "pinned", page: homePage, key: "/home/ada/Documents"},
                    {tag: "recent", page: homePage, key: "/home/ada/Notes", file: true},
                    {tag: "folder", page: pcPage, key: "/home/ada/Pictures", noMenu: true},
                    {tag: "drive", page: pcPage, key: "/"}]
        }
        function test_middle_button_data() { return test_touch_open_data() }
        function test_middle_button(row) {
            const page = createTemporaryObject(row.page, root, {tab: tab, width: 900, height: 600})
            const item = openArea(page.contentItem, row.key)
            verify(item)
            waitForRendering(page)
            let middle = 0
            item.middleClicked.connect(() => ++middle)
            mouseClick(item, 44, item.height / 2, Qt.MiddleButton)
            const pinned = row.tag === "pinned"
            compare(middle, pinned ? 1 : 0)
            compare(tab.asked, pinned ? ["tab " + row.key] : [])
            compare(operation.count, 0)
        }
        function test_touch_open(row) {
            const page = createTemporaryObject(row.page, root, {tab: tab, width: 900, height: 600})
            verify(page)
            const item = openArea(page.contentItem, row.key)
            verify(item)
            waitForRendering(page)
            const f = touchEvent(item)
            const y = item.height / 2
            f.press(0, item, 44, y).commit()
            wait(600)
            compare(tab.menus.opened, [])
            f.release(0, item, 44, y).commit()
            compare(tab.menus.opened.length, row.noMenu ? 0 : 1)
            compare(tab.asked, [])
            compare(operation.count, 0)
            for (let i = 0; i < 2; ++i) {
                wait(40)
                f.press(0, item, 44, y).commit()
                compare(tab.asked, [])
                compare(operation.count, 0)
                f.release(0, item, 44, y).commit()
            }
            compare(tab.asked, row.file ? [] : ["navigate " + row.key])
            compare(operation.count, row.file ? 1 : 0)
            if (row.file) {
                compare(operation.signalArguments[0][0], "open")
                compare(operation.signalArguments[0][1], [row.key])
            }
        }

        function test_context_menu_pins() {
            mouseClick(place("/home/ada/Documents"), 60, 16, Qt.RightButton)
            compare(menu.count, 1)
            const texts = menu.signalArguments[0][0].map(e => e.text)
            verify(texts.indexOf("&Unpin from Quick access") >= 0, texts)
            mouseClick(place("/home/ada"), 60, 16, Qt.RightButton)
            verify(menu.signalArguments[1][0].map(e => e.text).indexOf("Pin to &Quick access") >= 0)
            mouseClick(place("trash:"), 60, 16, Qt.RightButton)
            verify(menu.signalArguments[2][0].map(e => e.text).indexOf("&Empty Recycle Bin") >= 0)
        }

        // --- the address bar ---

        function test_the_path_in_pieces() {
            compare(bar.crumbs.map(c => c.label), ["Ada", "Documents", "Notes"])
            compare(bar.crumbs.map(c => c.location), ["/home/ada", "/home/ada/Documents", "/home/ada/Documents/Notes"])
            tab.location = "/usr/share"
            compare(bar.crumbs.map(c => c.label), ["This PC", "Local Disk", "usr", "share"])
            compare(bar.crumbs[3].location, "/usr/share")
            tab.location = "trash:"
            compare(bar.crumbs.map(c => c.label), ["Recycle Bin"])
            tab.location = "home:"
            compare(bar.crumbs.map(c => c.label), ["Home"])
        }

        function test_open_subfolders_from_the_path() {
            const docs = findChild(bar, "crumb1")
            const arrow = findChild(bar, "branch1")
            docs.forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Down)
            compare(tab.menus.opened.length, 1)
            verify(tab.menus.keyboard)
            verify(docs.activeFocus)
            tab.menus.opened[0][0].action()
            compare(tab.asked, ["navigate /home/ada/Documents/a"])
            mouseClick(arrow)
            compare(tab.menus.opened.length, 2)
            verify(!tab.menus.keyboard)
            arrow.forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Space)
            compare(tab.menus.opened.length, 3)
            verify(tab.menus.keyboard)
        }

        function test_a_piece_goes_there() {
            const docs = findChild(bar, "crumb1")
            tryVerify(() => Colors.same(docs.color, Theme.restLayer), 5000)
            mouseMove(docs, 10, 10)
            tryVerify(() => Colors.same(docs.color, Theme.hoverLayer), 5000)
            mouseClick(docs, 10, 10)
            compare(tab.asked, ["navigate /home/ada/Documents"])
            mouseClick(docs, 10, 10, Qt.MiddleButton)
            compare(tab.asked[1], "tab /home/ada/Documents")
        }

        function test_the_field_look_and_editing() {
            const field = findChild(bar, "addressField")
            compare(field.radius, Theme.expressive ? 16 : Theme.radius)
            compare(field.border.width, Theme.expressive ? 0 : 1)
            verify(Colors.same(field.border.color, Theme.controlStroke))
            tryVerify(() => Colors.same(field.color, Theme.control), 5000)
            bar.focusAddress()
            verify(bar.editing)
            const editor = findChild(bar, "addressEditor")
            compare(editor.text, "/home/ada/Documents/Notes")
            compare(field.border.width, Theme.expressive ? 2 : 1)
            verify(Colors.same(field.border.color, Theme.expressive ? Theme.primary : Theme.accent))
            tryVerify(() => Colors.same(field.color, Theme.field), 5000)
            editor.text = "/srv"
            keyClick(Qt.Key_Return)
            compare(tab.asked, ["navigate /srv", "focusView"])
            verify(!bar.editing)
            bar.focusAddress()
            editor.text = "nowhere"
            keyClick(Qt.Key_Return)
            verify(tab.asked[2].startsWith("error Can't find \"nowhere\""))
            verify(bar.editing, "it stays to be corrected")
            keyClick(Qt.Key_Escape)
            verify(!bar.editing)
            compare(tab.asked[3], "focusView")
        }

        function test_visiting_an_address_in_the_same_folder() {
            const input = findChild(bar, "searchInput")
            bar.focusSearch()
            keyClick(Qt.Key_X)
            keyClick(Qt.Key_Return)
            compare(tab.asked, ["search x"])
            bar.resetSearch()
            compare(input.text, "")
            keyClick(Qt.Key_Y)
            bar.resetSearch()
            wait(420)
            compare(input.text, "")
            compare(tab.asked, ["search x"])
        }

        function test_the_search_box() {
            const box = findChild(bar, "searchBox")
            const input = findChild(bar, "searchInput")
            compare(box.radius, Theme.expressive ? 16 : Theme.radius)
            compare(box.border.width, Theme.expressive ? 0 : 1)
            mouseClick(box, 20, 16)
            verify(input.activeFocus)
            compare(box.border.width, Theme.expressive ? 2 : 1)
            verify(Colors.same(box.border.color, Theme.expressive ? Theme.primary : Theme.accent))
            keyClick(Qt.Key_A)
            keyClick(Qt.Key_Return)
            compare(tab.asked, ["search a"])
            tab.isFolder = false
            compare(box.opacity, 0.5)
            verify(!input.enabled)
        }

        // --- Ctrl+Shift+digit: the view, on any layout ---

        function test_view_shortcuts_follow_the_physical_key() {
            // Digits as such (no Shift effect, e.g. the keypad).
            compare(ViewKeys.viewModeFor(Qt.Key_2, 0), "large")
            compare(ViewKeys.viewModeFor(Qt.Key_6, 0), "details")
            // Shifted symbols of US, Italian, German, French layouts: the
            // XKB keycode of the key 1 is 10.
            compare(ViewKeys.viewModeFor(Qt.Key_At, 11), "large")
            compare(ViewKeys.viewModeFor(Qt.Key_QuoteDbl, 11), "large")
            compare(ViewKeys.viewModeFor(Qt.Key_section, 12), "medium")
            compare(ViewKeys.viewModeFor(Qt.Key_sterling, 12), "medium")
            compare(ViewKeys.viewModeFor(Qt.Key_Dollar, 13), "small")
            compare(ViewKeys.viewModeFor(Qt.Key_Ampersand, 15), "details")
            // Other keys and other digits do nothing.
            compare(ViewKeys.viewModeFor(Qt.Key_N, 57), "")
            compare(ViewKeys.viewModeFor(Qt.Key_Exclam, 10), "")
            compare(ViewKeys.viewModeFor(Qt.Key_ParenRight, 19), "")
        }

        // --- the layer ---

        function test_the_files_layer() {
            verify(Colors.same(layer.color, Theme.layer))
            compare(layer.topLeftRadius, Theme.expressive ? Theme.shapeLarge : Theme.radiusOverlay)
            compare(layer.topRightRadius, Theme.expressive ? Theme.shapeLarge : Theme.radiusOverlay)
            compare(layer.bottomLeftRadius, 0)
            compare(layer.border.width, Theme.expressive ? 0 : 1)
            verify(Colors.same(layer.border.color, Theme.layerStroke))
        }
    }
}
