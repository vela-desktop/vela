// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// System > Display: the monitors' arrangement (draggable), and for the chosen
// one scale, resolution, orientation and refresh rate. Every change asks "Keep
// these display settings?" and without an answer goes back after 15 seconds,
// like Windows.
Page {
    id: page
    property string selectedName: ""
    property bool arrangementWouldIsolateDisplay: false
    readonly property int selected: Math.max(0, outputs.findIndex(o => o.name === selectedName))
    function selectOutput(index) {
        if (outputs[index]) selectedName = outputs[index].name
    }
    readonly property var outputs: Displays.outputs
    readonly property var output: outputs.length > selected ? outputs[selected] : null
    readonly property var enabledOutputs: outputs.filter(o => o.enabled)

    Component.onCompleted: {
        Displays.refresh()
        if (Displays.confirming) confirm.open()
        if (probed !== "") Brightness.probe(probed)
    }
    Component.onDestruction: Displays.revert()

    // Confirmation starts only after the compositor has applied the change.
    // Its timer and previous configuration survive this page and client.
    function change(changes) {
        arrangementWouldIsolateDisplay = false
        if (output && Displays.available && !Displays.pending)
            Displays.apply(output.name, changes)
    }
    Connections {
        target: Displays
        function onConfirmationRequested() { confirm.open() }
        function onConfirmationFinished() { confirm.close() }
        function onOutputsChanged() {
            page.arrangementWouldIsolateDisplay = false
            if (!page.outputs.some(o => o.name === page.selectedName)) page.selectOutput(0)
        }
    }

    // --- the chosen output's modes ---
    readonly property var resolutions: {
        if (!output) return []
        const seen = {}
        const list = []
        for (const m of output.modes) {
            const key = m.width + "x" + m.height
            if (!seen[key]) {
                seen[key] = true
                list.push({ width: m.width, height: m.height, preferred: m.preferred })
            } else if (m.preferred) {
                list.find(r => r.width === m.width && r.height === m.height).preferred = true
            }
        }
        list.sort((a, b) => b.width * b.height - a.width * a.height || b.width - a.width)
        return list
    }
    readonly property var refreshRates: {
        if (!output || !output.current) return []
        return output.modes.filter(m => m.width === output.current.width && m.height === output.current.height)
            .map(m => m.refresh).sort((a, b) => b - a)
            .filter((r, i, all) => i === 0 || Math.abs(all[i - 1] - r) > 0.01)
    }
    readonly property var scales: [1, 1.25, 1.5, 1.75, 2, 2.25, 2.5, 3]
    // The recommended scale: the one bringing points to about 96 per logical
    // inch, estimated from the native resolution's height.
    function recommendedScale(o) {
        const preferred = o.modes.find(m => m.preferred) || o.current
        if (!preferred) return 1
        return preferred.height >= 2160 ? 1.5 : preferred.height >= 1600 ? 1.25 : 1
    }
    readonly property var transforms: [
        { value: "normal", text: qsTr("Landscape") },
        { value: "90", text: qsTr("Portrait") },
        { value: "180", text: qsTr("Landscape (flipped)") },
        { value: "270", text: qsTr("Portrait (flipped)") }
    ]

    // --- the arrangement ---
    Rectangle {
        id: arrangement
        visible: page.outputs.length > 1
        enabled: Displays.available && !Displays.pending
        width: parent.width
        height: 220
        radius: Theme.radiusCard
        color: Theme.card
        border.width: 1
        border.color: Theme.cardStroke

        // All the space of the outputs that are on, scaled into the box.
        readonly property var bounds: {
            let x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9
            for (const o of page.enabledOutputs) {
                x0 = Math.min(x0, o.x); y0 = Math.min(y0, o.y)
                x1 = Math.max(x1, o.x + (o.logicalWidth || 0))
                y1 = Math.max(y1, o.y + (o.logicalHeight || 0))
            }
            return { x: x0, y: y0, width: Math.max(1, x1 - x0), height: Math.max(1, y1 - y0) }
        }
        readonly property real zoom: Math.min((width - 80) / bounds.width, (height - 60) / bounds.height)

        Repeater {
            model: page.outputs
            delegate: Fill {
                id: monitor
                required property var modelData
                required property int index
                readonly property int logicalWidth: modelData.logicalWidth || 0
                readonly property int logicalHeight: modelData.logicalHeight || 0
                readonly property real homeX: (arrangement.width - arrangement.bounds.width * arrangement.zoom) / 2 + (modelData.x - arrangement.bounds.x) * arrangement.zoom
                readonly property real homeY: (arrangement.height - arrangement.bounds.height * arrangement.zoom) / 2 + (modelData.y - arrangement.bounds.y) * arrangement.zoom
                visible: modelData.enabled
                x: homeX
                y: homeY
                width: logicalWidth * arrangement.zoom - 2
                height: logicalHeight * arrangement.zoom - 2
                radius: 4
                color: index === page.selected ? Qt.rgba(Theme.accentFill.r, Theme.accentFill.g, Theme.accentFill.b, 0.35) : Theme.light ? Qt.rgba(0, 0, 0, 0.06) : Qt.rgba(1, 1, 1, 0.12)
                border.width: index === page.selected ? 2 : 1
                border.color: index === page.selected ? Theme.accentFill : Theme.light ? Qt.rgba(0, 0, 0, 0.25) : Qt.rgba(1, 1, 1, 0.25)

                Text {
                    anchors.centerIn: parent
                    text: monitor.index + 1
                    color: Theme.text
                    font.pixelSize: 28
                    font.weight: Font.DemiBold
                }
                MouseArea {
                    anchors.fill: parent
                    drag.target: page.enabledOutputs.length > 1 ? monitor : null
                    drag.threshold: 4
                    onPressed: {
                        page.arrangementWouldIsolateDisplay = false
                        page.selectOutput(monitor.index)
                    }
                    onReleased: {
                        if (!drag.active && monitor.x === monitor.homeX && monitor.y === monitor.homeY) {
                            return
                        }
                        page.placeNextTo(monitor.index, monitor.x, monitor.y)
                        monitor.x = Qt.binding(() => monitor.homeX)
                        monitor.y = Qt.binding(() => monitor.homeY)
                    }
                }
            }
        }
    }

    // The dragged output sticks to the nearest side of another, with edges
    // aligned when close: like Windows, no gaps or overlaps.
    function placeNextTo(index, px, py) {
        const moving = outputs[index]
        const zoom = arrangement.zoom
        const toLogicalX = v => (v - (arrangement.width - arrangement.bounds.width * zoom) / 2) / zoom + arrangement.bounds.x
        const toLogicalY = v => (v - (arrangement.height - arrangement.bounds.height * zoom) / 2) / zoom + arrangement.bounds.y
        const w = moving.logicalWidth
        const h = moving.logicalHeight
        if (!(w > 0 && h > 0)) return
        const cx = toLogicalX(px) + w / 2
        const cy = toLogicalY(py) + h / 2
        const neighbors = outputs.filter((o, i) => i !== index && o.enabled && o.logicalWidth > 0 && o.logicalHeight > 0)
            .map(o => ({ x: o.x, y: o.y, w: o.logicalWidth, h: o.logicalHeight }))
        let nearestDisconnected = Infinity
        function connected(x, y) {
            if (neighbors.some(o => x < o.x + o.w && o.x < x + w && y < o.y + o.h && o.y < y + h))
                return false
            const reached = [{ x: x, y: y, w: w, h: h }]
            const remaining = neighbors.slice()
            for (let i = 0; i < reached.length && remaining.length; ++i) {
                const a = reached[i]
                for (let j = remaining.length - 1; j >= 0; --j) {
                    const b = remaining[j]
                    const vertical = (a.x + a.w === b.x || b.x + b.w === a.x) &&
                                     a.y < b.y + b.h && b.y < a.y + a.h
                    const horizontal = (a.y + a.h === b.y || b.y + b.h === a.y) &&
                                       a.x < b.x + b.w && b.x < a.x + a.w
                    if (vertical || horizontal)
                        reached.push(remaining.splice(j, 1)[0])
                }
            }
            if (remaining.length === 0)
                return true
            nearestDisconnected = Math.min(nearestDisconnected, Math.hypot(x + w / 2 - cx, y + h / 2 - cy))
            return false
        }
        let best = null
        function considerEdge(fixed, target, start, size, length, vertical) {
            const min = start - length + 1
            const max = start + size - 1
            const projected = Math.round(Math.max(min, Math.min(max, target)))
            const aligned = Math.abs(projected - start) < size * 0.1 ? start : projected
            const usable = pos => vertical ? connected(fixed, pos) : connected(pos, fixed)
            let closest = aligned
            if (!usable(aligned)) {
                let distance = Infinity
                const positions = [projected, min, max]
                for (const neighbor of neighbors) {
                    const near = vertical ? neighbor.y : neighbor.x
                    const far = near + (vertical ? neighbor.h : neighbor.w)
                    // A candidate can become usable where it stops overlapping
                    // a neighbor or starts sharing a positive-length edge.
                    positions.push(near - length, near - length + 1, far - 1, far)
                }
                for (const pos of positions) {
                    const offset = Math.abs(pos - target)
                    if (pos >= min && pos <= max && offset < distance && usable(pos)) {
                        closest = pos
                        distance = offset
                    }
                }
                if (!Number.isFinite(distance)) return
            }
            const x = vertical ? fixed : closest
            const y = vertical ? closest : fixed
            const distance = Math.hypot(x + w / 2 - cx, y + h / 2 - cy)
            if (!best || distance < best.distance) best = { x, y, distance }
        }
        for (const o of neighbors) {
            considerEdge(o.x - w, cy - h / 2, o.y, o.h, h, true)
            considerEdge(o.x + o.w, cy - h / 2, o.y, o.h, h, true)
            considerEdge(o.y - h, cx - w / 2, o.x, o.w, w, false)
            considerEdge(o.y + o.h, cx - w / 2, o.x, o.w, w, false)
        }
        if (best && (best.x !== moving.x || best.y !== moving.y)) {
            selectOutput(index)
            change({ x: best.x, y: best.y })
        } else {
            arrangementWouldIsolateDisplay = Number.isFinite(nearestDisconnected) &&
                                             (!best || nearestDisconnected < best.distance)
        }
    }

    Row {
        visible: page.outputs.length > 1
        enabled: Displays.available && !Displays.pending
        width: parent.width
        height: 44
        spacing: 8
        layoutDirection: Qt.RightToLeft
        Choice {
            anchors.verticalCenter: parent.verticalCenter
            model: page.outputs.map((o, i) => ({ text: (i + 1) + ". " + (o.description || o.name) }))
            currentIndex: page.selected
            onChosen: index => page.selectOutput(index)
        }
    }

    Card {
        visible: !Displays.available
        icon: "dialog-warning"
        title: qsTr("Display settings are unavailable")
        description: qsTr("This session does not support safe display changes.")
    }

    Card {
        visible: page.arrangementWouldIsolateDisplay || Displays.error !== ""
        icon: "dialog-warning"
        title: qsTr("Could not change display settings")
        description: page.arrangementWouldIsolateDisplay
            ? qsTr("This move would leave a display unreachable. Keep all displays connected along their edges.")
            : Displays.error
    }

    Binding {
        target: Brightness
        property: "live"
        value: page.visible
    }

    // Showing a display probes it again (docs/brightness.md §8): turning
    // DDC/CI on in the monitor's menu and coming back to Settings is enough.
    readonly property string probed: page.visible && Brightness.connected && page.output
        && Qt.application.state === Qt.ApplicationActive ? page.output.name : ""
    onProbedChanged: if (probed !== "") Brightness.probe(probed)

    CardGroup {
        title: qsTr("Brightness & color")
        // The selected display's, read live while the page is visible.
        BrightnessCard {
            brightness: page.output ? Brightness.outputs.find(o => o.name === page.output.name) : undefined
            onMoved: value => Brightness.setValue(page.output.name, value)
        }
        Card {
            icon: "redshift-status-on"
            title: qsTranslate("SettingsCatalog", "Night light")
            description: qsTr("Use warmer colors to help you sleep")
            clickable: true
            chevron: true
            onClicked: root.navigate("night-light")
            trailing: Switch {
                checked: Prefs.nightLight
                onToggled: Prefs.nightLight = checked
            }
        }
    }

    CardGroup {
        visible: page.outputs.length > 1 && page.output !== null && page.output.enabled
        enabled: Displays.available && !Displays.pending
        Card {
            icon: "video-display"
            title: qsTr("Make this my main display")
            description: qsTr("Show notifications and the main taskbar on this display")
            trailing: Button {
                // An implicit fallback can already be main without being saved.
                text: page.output && page.output.name === Displays.preferredPrimaryOutput
                    ? qsTr("Main display") : qsTr("Make main")
                usable: page.output && page.output.name !== Displays.preferredPrimaryOutput
                onClicked: Displays.setPrimaryOutput(page.output.name)
            }
        }
    }

    CardGroup {
        visible: page.output !== null
        enabled: Displays.available && !Displays.pending
        title: qsTr("Scale & layout")
        Card {
            icon: "zoom-in"
            title: qsTr("Scale")
            description: qsTr("Change the size of text, apps and other items")
            trailing: Choice {
                model: page.scales.map(s => ({ text: Math.round(s * 100) + "%" + (page.output && Math.abs(s - page.recommendedScale(page.output)) < 0.01 ? qsTr(" (recommended)", "scale") : "") }))
                    .concat(page.output && page.scales.every(s => Math.abs(s - page.output.scale) > 0.001) ? [{ text: Math.round(page.output.scale * 100) + qsTr("% (custom)") }] : [])
                currentIndex: {
                    if (!page.output) return -1
                    const i = page.scales.findIndex(s => Math.abs(s - page.output.scale) < 0.001)
                    return i >= 0 ? i : page.scales.length
                }
                onChosen: index => { if (index < page.scales.length) page.change({ scale: page.scales[index] }) }
            }
        }
        Card {
            icon: "view-fullscreen"
            title: qsTr("Display resolution")
            description: qsTr("Adjust the resolution to fit your connected display")
            trailing: Choice {
                model: page.resolutions.map(r => ({ text: r.width + qsTr(" × ") + r.height + (r.preferred ? qsTr(" (recommended)", "resolution") : "") }))
                currentIndex: page.output && page.output.current
                    ? page.resolutions.findIndex(r => r.width === page.output.current.width && r.height === page.output.current.height) : -1
                onChosen: index => {
                    const r = page.resolutions[index]
                    // The highest refresh rate for that resolution.
                    const modes = page.output.modes.filter(m => m.width === r.width && m.height === r.height)
                    modes.sort((a, b) => b.refresh - a.refresh)
                    page.change({ width: r.width, height: r.height, refresh: modes[0].refresh })
                }
            }
        }
        Card {
            icon: "object-rotate-right"
            title: qsTr("Display orientation")
            trailing: Choice {
                model: page.transforms
                currentIndex: page.output ? Math.max(0, page.transforms.findIndex(t => t.value === page.output.transform)) : -1
                onChosen: index => page.change({ transform: page.transforms[index].value })
            }
        }
    }

    CardGroup {
        visible: page.output !== null && (page.refreshRates.some(r => r > 0) || page.outputs.length > 1)
        title: qsTr("Advanced")
        Card {
            visible: page.refreshRates.some(r => r > 0)
            enabled: Displays.available && !Displays.pending
            icon: "chronometer"
            title: qsTranslate("SettingsCatalog", "Refresh rate")
            description: qsTr("A higher refresh rate makes motion smoother, but uses more power")
            trailing: Choice {
                model: page.refreshRates.map(r => ({ text: (Math.round(r * 100) / 100).toLocaleString(Qt.locale(), "f", r % 1 < 0.005 || r % 1 > 0.995 ? 0 : 2) + " Hz" }))
                currentIndex: page.output && page.output.current
                    ? page.refreshRates.findIndex(r => Math.abs(r - page.output.current.refresh) < 0.01) : -1
                onChosen: index => page.change({ width: page.output.current.width, height: page.output.current.height, refresh: page.refreshRates[index] })
            }
        }
        Card {
            visible: page.outputs.length > 1
            enabled: Displays.available && !Displays.pending
            icon: "video-display"
            title: page.output && page.output.enabled ? qsTr("Disconnect this display") : qsTr("Use this display")
            description: page.output ? (page.output.description || page.output.name) + " (" + page.output.name + ")" : ""
            trailing: Button {
                text: page.output && page.output.enabled ? qsTr("Disconnect") : qsTr("Turn on")
                usable: Displays.available && !Displays.pending && !(page.output && page.output.enabled && page.enabledOutputs.length <= 1)
                onClicked: page.change({ enabled: !page.output.enabled })
            }
        }
    }

    CardGroup {
        title: qsTr("Gaming")
        Card {
            icon: "chronometer"
            title: qsTr("Variable refresh rate")
            description: qsTr("The monitor follows the game's frames (VRR, FreeSync, G-Sync): no stutter or tearing. With some monitors the desktop can flicker, which is why it's usually for full screen only")
            trailing: Choice {
                readonly property var modes: ["no", "games", "always"]
                model: [qsTr("Off"), qsTr("Full-screen games"), qsTr("Always")]
                currentIndex: Math.max(0, modes.indexOf(Prefs.vrr))
                onChosen: index => Prefs.vrr = modes[index]
            }
        }
        Card {
            icon: "video-display"
            title: qsTr("Direct scanout")
            description: Prefs.scanoutOverridden
                ? qsTr("Direct scanout is forced off by VELA_SCANOUT=0. Remove the override and restart Vela to enable it")
                : qsTr("A full-screen game goes to the screen without being redrawn. If a game shows a black screen or garbled pictures, turn it off")
            trailing: Choice {
                enabled: !Prefs.scanoutOverridden
                readonly property var modes: ["auto", "no"]
                model: [qsTr("Automatic"), qsTr("Off", "direct scanout")]
                currentIndex: Math.max(0, modes.indexOf(Prefs.directScanout))
                onChosen: index => Prefs.directScanout = modes[index]
            }
        }
        Card {
            icon: "input-gaming"
            title: qsTr("Show every frame right away in full-screen games")
            description: Prefs.scanoutOverridden
                ? qsTr("Unavailable: VELA_SCANOUT=0 forces compositing and disables asynchronous tearing")
                : Prefs.directScanout === "no"
                    ? qsTr("Unavailable while direct scanout is off. Full-screen games are composited and cannot use asynchronous tearing")
                    : qsTr("Games that ask for it reach the screen without waiting for the monitor: less latency, with some tearing in the picture")
            trailing: Switch {
                enabled: !Prefs.scanoutOverridden && Prefs.directScanout !== "no"
                checked: Prefs.tearing
                onToggled: Prefs.tearing = checked
            }
        }
    }

    CardGroup {
        title: qsTr("Related settings")
        Card {
            icon: "preferences-desktop-wallpaper"
            title: qsTranslate("SettingsCatalog", "Background")
            clickable: true
            chevron: true
            onClicked: root.navigate("background")
        }
    }

    Dialog {
        id: confirm
        parent: root.contentItem
        title: qsTr("Keep these display settings?")
        buttons: [{ text: qsTr("Keep changes"), accent: true, value: "keep" }, { text: qsTr("Revert"), value: "cancel" }]
        onChosen: value => value === "keep" ? Displays.confirm() : Displays.revert()
        BodyText {
            width: parent.width
            text: qsTr("Reverting to the previous display settings in ") + Displays.secondsRemaining + qsTr(" seconds.")
            wrapMode: Text.Wrap
        }
    }
}
