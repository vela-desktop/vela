// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Shapes
import Vela.Controls

// The first level of Start. Search, All apps, the power menu and launcher
// context menus still belong to StartMenu. This item lives only while open.
Item {
    id: orbit
    objectName: "orbitOverview"
    required property var appModel
    required property var workspaces
    required property var capture
    required property var relay
    required property var pins
    required property string query
    required property var matchingWindows
    required property real panelWidth
    signal launchRequested(string id)
    signal returnToRing()
    signal lockRequested()
    signal powerRequested()
    required property bool home
    required property real away
    signal dismiss()
    signal taskViewRequested()
    signal settingsRequested()
    signal windowRequested(string identifier)
    signal dragging(bool active)
    signal browse()
    signal announce(string message)
    signal appMenuRequested(Item item, real x, real y, string id, bool pinned)

    // The prototype's 960 × 536 usable area scales with both dimensions.
    // The cards still leave a clear lane for the app list on narrow outputs.
    readonly property real unit: Math.max(0.7, Math.min(2.4, Math.min(width / 960, height / 536)))
    readonly property real travel: away * Theme.motion
    readonly property int radius: Math.round(136 * unit)
    readonly property int diameter: Math.round(54 * unit)
    readonly property int centerX: Math.round(width / 2)
    readonly property int centerY: Math.round((height - 28) / 2)
    readonly property bool carrying: orbit.relay.holding
    property string group: ""
    property bool shiftHeld: false
    property int selected: -1
    property int page: 0
    property var windows: []
    readonly property var shown: windows.slice(page * 6, page * 6 + 6)
    readonly property int pages: Math.ceil(windows.length / 6)
    readonly property int firstAction: entries.length + shown.length
    readonly property int firstDesktop: firstAction + 2
    readonly property bool lockSelected: selected === firstAction
    readonly property bool powerSelected: selected === firstAction + 1
    readonly property int afterDesktops: firstDesktop + orbit.workspaces.names.length

    readonly property var categories: [
        { name: qsTr("Media"), glyph: "media" },
        { name: qsTr("Work"), glyph: "work" },
        { name: qsTr("System"), glyph: "system" }
    ]
    readonly property string groupName: group ? categories.find(c => c.glyph === group).name : ""
    function windowNumber(identifier) { return shown.findIndex(w => w.id === identifier) + 1 }

    // The top half follows Start's pin order. With fewer than three pins
    // use navigation actions, so no missing or hidden app becomes a target.
    readonly property var entries: {
        const all = { name: qsTr("All apps"), glyph: "apps" }
        if (group !== "") {
            const apps = groupApps(group, appModel.catalogRevision)
            return apps.length ? apps : [all]
        }
        const top = pins.slice(0, 3)
        if (top.length === 0) top.push({ name: qsTr("Task view"), glyph: "windows" })
        if (top.length === 1) top.push(all)
        if (top.length === 2) top.push({ name: qsTr("Settings"), glyph: "system", settings: true })
        return top.concat(categories)
    }
    // An invokable has no change signal. Refresh an open group when the
    // app catalogue or the hidden list changes.
    function groupApps(name, _revision) { return appModel.orbitApps(name) }
    function chooseSlot(index) {
        const entry = entries[index]
        if (!entry) return
        if (entry.id) {
            launchRequested(entry.id)
        } else if (entry.settings) {
            settingsRequested()
        } else if (entry.glyph === "apps") {
            browse()
        } else if (entry.glyph === "windows") {
            dismiss()
            taskViewRequested()
        } else {
            group = entry.glyph
            selected = -1
            announce(entry.name)
        }
    }
    function chooseCenter() {
        if (group !== "") {
            group = ""
            selected = -1
        } else if (carrying) {
            dismiss()
        } else {
            browse()
        }
    }
    function chooseWindow(index) {
        if (!shown[index]) return
        windowRequested(shown[index].id)
        dismiss()
    }
    function chooseDesktop(index) {
        if (index < 0 || index >= orbit.workspaces.names.length) return
        orbit.workspaces.switchTo(index)
        dismiss()
    }
    function refresh() {
        const next = capture.windowList().filter(w => {
            const workspace = orbit.workspaces.workspaceOf(w.id)
            return workspace === orbit.workspaces.current || workspace === -1
        })
        const sameOrder = next.length === windows.length && next.every((w, i) => w.id === windows[i].id)
        if (sameOrder && next.every((w, i) => w.title === windows[i].title && w.appId === windows[i].appId)) return
        windows = next
        page = Math.max(0, Math.min(page, pages - 1))
        if (!sameOrder && selected >= entries.length) selected = -1
    }

    // One snapshot per visible window. Coalesce workspace and capture
    // changes and keep the other thumbnails on a title or app-id change.
    property var thumbnails: ({})
    function capturePage() {
        orbit.capture.capturePage(shown.map(w => w.id))
    }
    onShownChanged: Qt.callLater(capturePage)
    Component.onCompleted: refresh()
    Component.onDestruction: if (orbit.capture) orbit.capture.capturePage([])
    Connections {
        target: orbit.workspaces
        function onChanged() { Qt.callLater(orbit.refresh) }
    }
    Connections {
        target: orbit.capture
        function onPageThumbnailReady(id) {
            if (!orbit.shown.some(w => w.id === id)) return
            const ready = Object.assign({}, orbit.thumbnails)
            ready[id] = (ready[id] || 0) + 1
            orbit.thumbnails = ready
        }
        function onWindowListChanged() { Qt.callLater(orbit.refresh) }
    }
    function stepPage(step) {
        if (pages <= 1) return
        page = (page + step + pages) % pages
        selected = -1
        announce(qsTr("Page %1 of %2").arg(page + 1).arg(pages))
    }
    onHomeChanged: {
        shiftHeld = false
        selected = -1
    }
    onEntriesChanged: selected = -1
    onCarryingChanged: selected = -1

    function focusNext(forward) {
        // -1 is the center. Keep the insertion point in Start's text input
        // even while arrow keys or Tab visit windows and desktop buttons.
        const count = afterDesktops + (carrying ? 1 : 0) + 1
        selected = (selected + 1 + (forward ? 1 : -1) + count) % count - 1
        if (selected < 0) announce(core.Accessible.name)
        else if (selected < entries.length) announce(entries[selected].name)
        else if (selected < firstAction) announce(shown[selected - entries.length].title)
        else if (lockSelected) announce(qsTr("Lock"))
        else if (powerSelected) announce(qsTr("Power"))
        else if (selected < afterDesktops) {
            const index = selected - firstDesktop
            desktops.positionViewAtIndex(index, ListView.Contain)
            announce(orbit.workspaces.names[index])
        } else announce(browseLabel.text)
    }
    function handleKey(event) {
        if (event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier)) return false
        const key = event.key
        if (key === Qt.Key_Shift) {
            shiftHeld = true
            return true
        }
        if (event.modifiers & Qt.ShiftModifier) {
            const index = [Qt.Key_Q, Qt.Key_W, Qt.Key_E, Qt.Key_A, Qt.Key_S, Qt.Key_D].indexOf(key)
            if (index >= 0) {
                if (!event.isAutoRepeat && entries[index]) {
                    if (!home) returnToRing()
                    chooseSlot(index)
                }
                return true
            }
            // Wayland reports XKB keycodes. Shift+1 can be "!" instead of 1.
            const number = key >= Qt.Key_1 && key <= Qt.Key_6 ? key - Qt.Key_1 : event.nativeScanCode - 10
            if (number >= 0 && number < 6) {
                if (!event.isAutoRepeat) chooseWindow(number)
                return true
            }
        }
        if (!home) return false
        if (key === Qt.Key_Escape || key === Qt.Key_Backspace) {
            if (group !== "") chooseCenter()
            else if (key === Qt.Key_Escape) dismiss()
            return true
        }
        if (key === Qt.Key_PageUp || key === Qt.Key_PageDown) {
            stepPage(key === Qt.Key_PageUp ? -1 : 1)
            return true
        }
        if (key === Qt.Key_Delete && carrying) {
            orbit.relay.clear()
            return true
        }
        if (key === Qt.Key_Return || key === Qt.Key_Enter || key === Qt.Key_Space) {
            if (selected < 0) chooseCenter()
            else if (selected < entries.length) chooseSlot(selected)
            else if (selected < firstAction) chooseWindow(selected - entries.length)
            else if (lockSelected) lockRequested()
            else if (powerSelected) powerRequested()
            else if (selected < afterDesktops) chooseDesktop(selected - firstDesktop)
            else if (carrying) browse()
            return true
        }
        const forward = [Qt.Key_Tab, Qt.Key_Right, Qt.Key_Down].includes(key)
        const backward = [Qt.Key_Backtab, Qt.Key_Left, Qt.Key_Up].includes(key)
        if (!forward && !backward) return false
        focusNext(forward)
        return true
    }

    // Keep the search field focused for typing, without letting a click or
    // wheel reach the hidden Start panel.
    MouseArea {
        anchors.fill: parent
        enabled: orbit.home
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        onClicked: orbit.dismiss()
        onWheel: wheel => {
            if (wheel.angleDelta.y) orbit.stepPage(wheel.angleDelta.y < 0 ? 1 : -1)
            wheel.accepted = true
        }
    }

    readonly property int captionHeight: Math.round(30 * Math.max(1, Math.min(1.4, unit)))
    readonly property int pictureWidth: Math.max(1, Math.floor(Math.min(
        Math.min(width * 0.21, (height - 90 - 3 * captionHeight) / 3 * 1.6),
        (width - panelWidth) / 2 - width * 0.046 - 12)))
    readonly property int cardHeight: Math.round(pictureWidth / 1.6) + captionHeight
    Repeater {
        model: orbit.shown.length
        OrbitWindow {
            id: tile
            required property int index
            readonly property int leftCount: Math.ceil(orbit.shown.length / 2)
            readonly property bool leftColumn: index < leftCount
            readonly property int rows: leftColumn ? leftCount : orbit.shown.length - leftCount
            readonly property int row: leftColumn ? index : index - leftCount
            readonly property int edge: Math.round(orbit.width * ((rows === 3 && row === 1) ? 0.017 : 0.046))
            width: orbit.pictureWidth
            height: orbit.cardHeight
            x: leftColumn ? edge : orbit.width - width - edge
            y: Math.round(orbit.centerY - height / 2 + (row - (rows - 1) / 2) * (height + 5))
            // The toplevel list exposes no desktop geometry. Spread cards
            // from the middle, following PanelMotion on reversal as well.
            transform: [
                Scale {
                    origin.x: tile.width / 2
                    origin.y: tile.height / 2
                    xScale: 1 + orbit.travel * 0.5
                    yScale: xScale
                },
                Translate {
                    x: (orbit.centerX - tile.x - tile.width / 2) * orbit.travel * 0.75
                    y: (orbit.centerY - tile.y - tile.height / 2) * orbit.travel * 0.72
                }
            ]
            captionHeight: orbit.captionHeight
            hit: orbit.matchingWindows.includes(identifier) || (!orbit.query && Menus.orbitAttention.includes(identifier))
            relayAction: {
                if (!carrying || !entry) return ""
                if (identifier && identifier === orbit.relay.origin) return qsTr("Source")
                switch (orbit.appModel.relayTarget(entry.appId, orbit.relay.fileCount > 0)) {
                case "copy": return qsTr("Copy here")
                case "attach": return qsTr("Attach")
                case "insert": return qsTr("Insert")
                case "open": return qsTr("Open")
                default: return qsTr("Switch")
                }
            }
            entry: orbit.shown[index]
            revision: orbit.thumbnails[identifier] || 0
            number: index + 1
            current: orbit.selected === orbit.entries.length + index
            highlighted: orbit.shiftHeld
            carrying: orbit.carrying && orbit.home
            query: orbit.query
            onChosen: orbit.chooseWindow(index)
        }
    }

    Item {
        id: ring
        objectName: "orbitRing"
        visible: orbit.home
        anchors.fill: parent
        scale: 1 - 0.14 * orbit.travel
        readonly property var angles: [-150, -90, -30, 150, 90, 30]
        // Leave the labels below each icon clear, including the two
        // diagonals whose labels sit across the circle.
        readonly property var starts: [-133.6, -73.6, -4, 56, 106.4, 166.4]
        Repeater {
            model: 6
            Shape {
                id: arc
                required property int index
                transform: Rotation {
                    origin.x: orbit.centerX
                    origin.y: orbit.centerY
                    angle: -14 * orbit.travel
                }
                preferredRendererType: Shape.CurveRenderer
                anchors.fill: parent
                ShapePath {
                    strokeWidth: 1.5
                    strokeColor: Qt.rgba(Theme.textSecondary.r, Theme.textSecondary.g, Theme.textSecondary.b, 0.65)
                    fillColor: "transparent"
                    capStyle: ShapePath.RoundCap
                    PathAngleArc {
                        centerX: orbit.centerX
                        centerY: orbit.centerY
                        radiusX: orbit.radius
                        radiusY: orbit.radius
                        startAngle: ring.starts[arc.index]
                        sweepAngle: arc.index < 2 ? 27.2 : 17.6
                        moveToStart: true
                    }
                }
            }
        }

        Repeater {
            model: orbit.entries.length
            OrbitSlot {
                id: slot
                required property int index
                objectName: "orbitSlot-" + index
                readonly property real angle: ring.angles[index] * Math.PI / 180
                x: Math.round(orbit.centerX + orbit.radius * Math.cos(angle) - width / 2)
                y: Math.round(orbit.centerY + orbit.radius * Math.sin(angle) - diameter / 2)
                width: Math.round(orbit.radius * 0.82)
                scale: 1 - 0.3 * orbit.travel
                transform: Translate {
                    x: (orbit.centerX - slot.x - slot.width / 2) * orbit.travel * 0.66
                    y: (orbit.centerY - slot.y - slot.diameter / 2) * orbit.travel * 0.66
                }
                diameter: orbit.diameter
                entry: orbit.entries[index]
                current: orbit.selected === index
                shiftHeld: orbit.shiftHeld
                keyLabel: "QWEASD"[index]
                onChosen: orbit.chooseSlot(index)
                onContextRequested: (x, y) => {
                    if (entry.id) orbit.appMenuRequested(slot, x, y, entry.id, orbit.group === "")
                }
            }
        }

        Fill {
            id: core
            objectName: "orbitCenter"
            readonly property bool back: orbit.group !== ""
            readonly property bool held: !back && orbit.carrying
            x: orbit.centerX - width / 2
            y: orbit.centerY - height / 2
            width: Math.round(orbit.radius * 1.1)
            height: content.height + 16
            radius: 16
            color: coreHover.hovered || drop.containsDrag ? Theme.subtleHover : "transparent"
            border.color: drop.containsDrag ? Theme.accent : "transparent"
            Accessible.role: Accessible.Button
            Accessible.name: back ? qsTr("Back") + ", " + orbit.groupName : held ? qsTr("Keep in the island") : qsTr("All apps")
            Accessible.onPressAction: orbit.chooseCenter()

            Column {
                id: content
                anchors.centerIn: parent
                spacing: 5
                OrbitGlyph {
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: Math.round(26 * orbit.unit)
                    color: core.held || coreHover.hovered ? Theme.accent : Theme.text
                    name: core.back ? "back" : core.held ? (orbit.relay.fileCount ? "file" : "text") : "search"
                }
                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: core.width - 4
                    horizontalAlignment: Text.AlignHCenter
                    text: core.back ? orbit.groupName : core.held ? (orbit.relay.fileCount > 1 ? qsTr("%n file(s)", "", orbit.relay.fileCount)
                        : orbit.relay.fileCount ? orbit.relay.fileName : qsTr("Text")) : coreHover.hovered ? qsTr("All apps") : qsTr("Type to search")
                    textFormat: Text.PlainText
                    elide: Text.ElideMiddle
                    color: Theme.text
                    font.pixelSize: Math.max(Theme.fontBody, Math.round(orbit.diameter * 0.17))
                    font.weight: core.held || core.back ? Font.DemiBold : Font.Normal
                }
                Rectangle {
                    visible: core.held
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: Math.min(core.width, keep.implicitWidth + 34)
                    height: keep.implicitHeight + 8
                    radius: height / 2
                    color: Theme.subtlePressed
                    OrbitGlyph {
                        anchors { left: parent.left; leftMargin: 8; verticalCenter: parent.verticalCenter }
                        width: 14
                        color: Theme.textSecondary
                        name: "pin"
                    }
                    Text {
                        id: keep
                        anchors { left: parent.left; leftMargin: 26; right: parent.right; rightMargin: 8; verticalCenter: parent.verticalCenter }
                        text: qsTr("Keep in the island")
                        elide: Text.ElideRight
                        color: Theme.textSecondary
                        font.pixelSize: Theme.fontCaption
                    }
                }
            }
            HoverHandler {
                id: coreHover
                cursorShape: Qt.PointingHandCursor
            }
            TapHandler {
                gesturePolicy: TapHandler.WithinBounds
                onTapped: orbit.chooseCenter()
            }
            OrbitDrop { id: drop; anchors.fill: parent; relay: orbit.relay }
            OrbitDrag {
                relay: orbit.relay
                anchors.fill: parent
                visible: core.held
                onDragging: active => orbit.dragging(active)
            }
        }
    }

    // Holding a selection repurposes the center. All apps must remain a
    // pointer target even when every slot is occupied.
    Fill {
        objectName: "orbitBrowse"
        visible: orbit.home && orbit.carrying
        anchors { left: parent.left; leftMargin: 14; verticalCenter: desktops.verticalCenter }
        width: Math.min(140, browseLabel.implicitWidth + 32)
        height: 33
        radius: 9
        color: browseMouse.containsMouse ? Theme.subtlePressed : Theme.subtleHover
        border.color: orbit.selected === orbit.afterDesktops ? Theme.accent : "transparent"
        border.width: 2
        Accessible.role: Accessible.Button
        Accessible.name: browseLabel.text
        Accessible.onPressAction: orbit.browse()
        Text {
            id: browseLabel
            anchors.centerIn: parent
            width: parent.width - 22
            elide: Text.ElideRight
            horizontalAlignment: Text.AlignHCenter
            text: qsTr("All apps")
            color: Theme.text
            font.pixelSize: Theme.fontBody
        }
        MouseArea {
            id: browseMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: orbit.browse()
        }
    }

    ListView {
        id: desktops
        objectName: "orbitDesktops"
        anchors { bottom: parent.bottom; bottomMargin: 14; horizontalCenter: parent.horizontalCenter }
        orientation: ListView.Horizontal
        WheelScroll { strip: true }
        width: Math.min(contentWidth, orbit.width - (orbit.pages > 1 ? 384 : orbit.carrying ? 330 : 220))
        height: 33
        spacing: 6
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        currentIndex: orbit.workspaces.current
        model: orbit.workspaces.names
        delegate: Fill {
            id: desktop
            required property int index
            required property string modelData
            objectName: "orbitDesktop-" + index
            readonly property bool chosen: index === orbit.workspaces.current
            width: Math.min(title.implicitWidth + 32, 180)
            height: desktops.height
            radius: 9
            color: chosen ? Theme.text : deskMouse.containsMouse ? Theme.subtlePressed : Theme.subtleHover
            border.color: orbit.selected === orbit.firstDesktop + index ? Theme.accent : "transparent"
            border.width: 2
            Accessible.role: Accessible.PageTab
            Accessible.name: title.text
            Accessible.selected: chosen
            Accessible.onPressAction: orbit.chooseDesktop(index)
            Text {
                id: title
                anchors.centerIn: parent
                width: parent.width - 24
                horizontalAlignment: Text.AlignHCenter
                text: desktop.modelData
                textFormat: Text.PlainText
                elide: Text.ElideRight
                color: desktop.chosen ? Theme.readableOn(Theme.text, "black") : Theme.text
                font.pixelSize: Theme.fontBody
                font.weight: desktop.chosen ? Font.DemiBold : Font.Normal
            }
            MouseArea {
                id: deskMouse
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: orbit.chooseDesktop(desktop.index)
            }
        }
    }

    Row {
        visible: orbit.pages > 1
        anchors { right: parent.right; rightMargin: 112; verticalCenter: desktops.verticalCenter }
        spacing: 4
        Repeater {
            model: 2
            Fill {
                required property int index
                width: 34
                height: 33
                radius: 9
                color: arrow.containsMouse ? Theme.subtlePressed : Theme.subtleHover
                Accessible.role: Accessible.Button
                Accessible.name: index ? qsTr("Next windows") : qsTr("Previous windows")
                Accessible.onPressAction: orbit.stepPage(index ? 1 : -1)
                OrbitGlyph {
                    name: parent.index ? "next" : "back"
                    anchors.centerIn: parent
                    width: 16
                }
                MouseArea {
                    id: arrow
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: orbit.stepPage(parent.index ? 1 : -1)
                }
            }
        }
    }
}
