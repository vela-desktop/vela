// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQuick.Effects
import QtQuick.Shapes
import "menufilter.js" as MenuFilter

// One level of a menu (the menu or one of its submenus), like Windows 11
// menus: rounded corners, 32-high rows with the icon on the left and the
// shortcut on the right, highlight detached from the edges.
//
// Expressive (M3's vertical menu, at Vela's 32 rows): no outline; the
// current row a state layer of on surface (8%, 10% pressed) in extra small
// corners; a checked entry in tertiary container with its text, in medium
// corners (M3's selected item); the icon row's and the pin's buttons state
// layers too.
Item {
    id: panel
    readonly property bool expressive: Theme.expressive
    // A state layer of on surface, `amount` of it (0 at rest).
    function stateLayer(amount) {
        return Qt.rgba(Theme.surfaceText.r, Theme.surfaceText.g, Theme.surfaceText.b, amount)
    }

    // The menu's entries (Menus.qml); it shows those the user didn't hide
    // in Settings (menufilter.js), and every index it gives out (hovered,
    // submenuRequested...) counts in visibleEntries. Opened from the
    // keyboard, an icon row's buttons are rows the arrows reach.
    property var initialEntries
    property var entries: initialEntries ? initialEntries() : []
    property var hiddenEntries: []
    property bool contextLevel: false
    property var parentCommand
    property int expandedIndex: -1
    property bool hoverSuppressed: false
    property point lastPointer: Qt.point(-1, -1)
    property bool pinFocused: false
    signal keyboardInput()
    Accessible.role: Accessible.PopupMenu
    readonly property var visibleEntries: {
        const shown = MenuFilter.visible(entries, hiddenEntries)
        // Switching from a pointer to keys underlines mnemonics. Only
        // an icon strip actually needs to become a new list of rows.
        return shown.some(entry => !!entry.iconRow) && keyboardMode ? MenuFilter.iconRowsAsRows(shown) : shown
    }
    // The entries changed while open (Settings hid or showed one): the
    // keyboard selection follows the same unambiguous command or clears.
    // The host checks any submenus whose parent row might have moved.
    signal layoutChanged()
    property var shownBefore: []
    onVisibleEntriesChanged: {
        const was = shownBefore[currentIndex]
        const command = was && MenuFilter.identity(was)
        const unique = was && MenuFilter.uniqueIndex(shownBefore, command) === currentIndex
        const next = unique ? MenuFilter.uniqueIndex(visibleEntries, command) : -1
        // The delegate under a stationary pointer may be an entirely
        // different command. Wait for fresh input before hovering again.
        if (shownBefore.length)
            hoverSuppressed = true
        shownBefore = visibleEntries
        currentIndex = next >= 0 && selectable(visibleEntries[next]) ? next : -1
        pinFocused = false
        layoutChanged()
    }
    property int level: 0
    // Where it starts: point (anchorX, anchorY); if there's no room on the
    // right it goes to altX (submenus then open to the left of the parent).
    property real anchorX: 0
    property real anchorY: 0
    property real altX: NaN
    property bool above: false // the menu rises from anchorY (such as from the taskbar)
    property bool centered: false // anchorX is the center
    property bool before: false // the menu ends at anchorX (beside a taskbar on the right)
    property real minWidth: 0
    property bool keyboardMode: false
    property int currentIndex: -1
    property int parentIndex: -1 // the parent's entry that opened it
    // The shell's menus are surfaces the compositor blurs; an app's are drawn
    // inside its window (Files: Theme.flyout).
    property color fill: Theme.flyout
    readonly property color ink: Theme.legibleOn(fill, Theme.text)
    readonly property color detail: Theme.legibleOn(fill, Theme.textSecondary)

    // The container (the whole output) to keep it within the edges.
    readonly property real areaWidth: parent ? parent.width : 0
    readonly property real areaHeight: parent ? parent.height : 0

    signal activated(int index, int iconIndex)
    signal hovered(int index, real rowY)
    signal submenuRequested(int index, real rowY, bool fromKeyboard)
    signal contextRequested(int index, real x, real y)
    signal backRequested() // left arrow or Esc
    signal closeAllRequested()
    signal pinToggled() // the entries must be rebuilt (a file was pinned or unpinned)

    // --- sizes ---
    readonly property int padding: Theme.gapSmall
    readonly property int rowHeight: 32
    readonly property int separatorHeight: 9
    readonly property int headerHeight: 30
    readonly property int iconRowHeight: 44
    readonly property bool hasIcons: visibleEntries.some(e => !e.separator && !e.header && !e.iconRow && (e.icon || e.checked !== undefined))
    readonly property real textLeft: hasIcons ? 44 : 16

    FontMetrics {
        id: metrics
        font.pixelSize: Theme.fontBody
    }

    function plainText(text) {
        return (text || "").replace(/&(.)/g, "$1")
    }
    // The text with the keyboard letter underlined ("&&" is a real "&").
    function styledText(text) {
        const escape = t => t.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;")
        let out = ""
        let underlined = false
        for (let i = 0; i < (text || "").length; ++i) {
            const c = text[i]
            if (c === "&" && i + 1 < text.length) {
                const next = text[++i]
                out += next === "&" || underlined ? escape(next) : "<u>" + escape(next) + "</u>"
                underlined = underlined || next !== "&"
            } else {
                out += escape(c)
            }
        }
        return out
    }
    function label(entry) {
        return entry.liveText ? entry.liveText() : entry.text
    }
    function accessKey(entry) {
        const m = /(?:^|[^&])(?:&&)*&([^&])/.exec(label(entry) || "")
        return (m ? m[1] : plainText(label(entry)).charAt(0)).toLowerCase()
    }
    function rowHeightOf(entry) {
        return entry.separator ? separatorHeight : entry.header ? headerHeight : entry.iconRow ? iconRowHeight : rowHeight
    }
    function selectable(entry) {
        return entry && !entry.separator && !entry.header && !entry.iconRow && entry.enabled !== false
    }

    readonly property real contentWidth: {
        void metrics.font // advanceWidth() alone does not track font changes.
        let widest = 0
        let shortcut = 0
        let extra = 0
        let buttons = 0
        for (const e of visibleEntries) {
            if (e.iconRow) {
                buttons = Math.max(buttons, 8 + e.iconRow.length * 36 + (e.iconRow.length - 1) * 4 + 8)
            }
            if (e.separator || e.iconRow) {
                continue
            }
            widest = Math.max(widest, metrics.advanceWidth(plainText(e.header || label(e))))
            if (e.shortcut) {
                shortcut = Math.max(shortcut, metrics.advanceWidth(e.shortcut) + 32)
            }
            if (e.children || e.pin) {
                extra = 28
            }
        }
        return Math.max(buttons, textLeft + widest + shortcut + extra + 20)
    }
    readonly property real contentHeight: {
        let h = 2 * padding
        for (const e of visibleEntries) {
            h += rowHeightOf(e)
        }
        return h
    }

    width: Math.max(minWidth, Math.min(480, Math.ceil(contentWidth)))
    // No taller than the output (8 from its edges): the rows scroll.
    height: Math.min(contentHeight, Math.max(2 * padding + rowHeight, areaHeight - 16))
    x: {
        const margin = 8
        let left = centered ? anchorX - width / 2 : before ? anchorX - width : anchorX
        if (!centered && !before && left + width > areaWidth - margin) {
            left = isNaN(altX) ? anchorX - width : altX - width
        }
        return Math.round(Math.max(margin, Math.min(areaWidth - width - margin, left)))
    }
    y: {
        const margin = 8
        let top = above ? anchorY - height : anchorY
        if (!above && top + height > areaHeight - margin) {
            top = level > 0 ? areaHeight - height - margin : anchorY - height
        }
        return Math.round(Math.max(margin, Math.min(areaHeight - height - margin, top)))
    }

    // The blur region, in the container's coordinates: the travel while it
    // slides in (PanelMotion.area), the panel at rest.
    readonly property rect area: Qt.rect(x + motion.area.x, y + motion.area.y, motion.area.width, motion.area.height)

    // --- keyboard ---
    // The pointer chose the current row: it stays where it is, or the rows
    // that pass under a still pointer would stop the wheel.
    property bool pointing: false
    // The current row scrolled into view, when the rows scroll.
    onCurrentIndexChanged: {
        pinFocused = false
        if (currentIndex < 0 || currentIndex >= visibleEntries.length || !scroller.interactive || pointing) {
            return
        }
        const top = rowY(currentIndex)
        const bottom = top + rowHeightOf(visibleEntries[currentIndex])
        if (top - padding < scroller.contentY) {
            scroller.contentY = Math.max(0, top - padding)
        } else if (bottom + padding > scroller.contentY + scroller.height) {
            scroller.contentY = Math.min(scroller.contentHeight - scroller.height, bottom + padding - scroller.height)
        }
    }
    function move(step) {
        const count = visibleEntries.length
        const start = currentIndex >= 0 ? currentIndex : (step > 0 ? -1 : count)
        for (let i = 1; i <= count; ++i) {
            const next = ((start + step * i) % count + count) % count
            if (selectable(visibleEntries[next])) {
                currentIndex = next
                return
            }
        }
    }
    function rowY(index) {
        let y = padding
        for (let i = 0; i < index; ++i) {
            y += rowHeightOf(visibleEntries[i])
        }
        return y
    }
    function visibleRowY(index) {
        return rowY(Math.min(index, visibleEntries.length)) - scroller.contentY
    }
    function trigger(index, fromKeyboard) {
        const entry = visibleEntries[index]
        if (!selectable(entry)) {
            return
        }
        if (entry.children) {
            submenuRequested(index, visibleRowY(index), fromKeyboard)
        } else {
            activated(index, -1)
        }
    }

    function togglePin(index) {
        const entry = visibleEntries[index]
        if (!enabled || !selectable(entry) || !entry.pin)
            return
        entry.pin.toggle()
        pinToggled()
    }
    function keyboard() {
        keyboardInput()
        hoverSuppressed = true
        keyboardMode = true
    }
    function tab(forward) {
        keyboard()
        if (visibleEntries[currentIndex]?.pin)
            pinFocused = !pinFocused
        else
            move(forward ? 1 : -1)
    }

    focus: true
    Keys.onPressed: event => {
        if (event.key === Qt.Key_Shift || event.key === Qt.Key_Control || event.key === Qt.Key_Alt)
            return
        keyboard()
        if (event.isAutoRepeat && ![Qt.Key_Up, Qt.Key_Down].includes(event.key)) {
            event.accepted = true
            return
        }
        switch (event.key) {
        case Qt.Key_Down: move(1); break
        case Qt.Key_Up: move(-1); break
        case Qt.Key_Home: currentIndex = -1; move(1); break
        case Qt.Key_End: currentIndex = 0; move(-1); break
        case Qt.Key_Right:
            if (currentIndex >= 0 && visibleEntries[currentIndex] && visibleEntries[currentIndex].children) {
                trigger(currentIndex, true)
            }
            break
        case Qt.Key_Left: backRequested(); break
        case Qt.Key_Escape: backRequested(); break
        case Qt.Key_Return:
        case Qt.Key_Enter:
        case Qt.Key_Space:
            if (pinFocused)
                togglePin(currentIndex)
            else if (currentIndex >= 0)
                trigger(currentIndex, true)
            break
        case Qt.Key_Menu:
            closeAllRequested()
            break
        default: {
            // An entry's letter: if only one entry has it, it's run, otherwise
            // focus moves to the next one using it.
            const letter = event.text.toLowerCase()
            if (letter.length !== 1) {
                return
            }
            const matches = []
            visibleEntries.forEach((e, i) => { if (selectable(e) && accessKey(e) === letter) matches.push(i) })
            if (matches.length === 0) {
                return
            }
            if (matches.length === 1) {
                currentIndex = matches[0]
                trigger(matches[0], true)
            } else {
                currentIndex = matches.find(i => i > currentIndex) ?? matches[0]
            }
        }
        }
        event.accepted = true
    }

    // --- look ---
    // It comes in fading and sliding slightly from the side it starts from,
    // and goes at once (docs/visual-coherence.md K5): ContextMenu destroys it.
    PanelMotion {
        id: motion
        objectName: "menuEntrance"
        initialOpacity: Theme.firstFade(Screen.refreshRate)
        anchors.fill: parent
        offset: Qt.point(0, panel.above ? 8 : -8)
        duration: Theme.normal
        instantExit: true
        Component.onCompleted: open()

        Shadow {
            target: look
        }

        Rectangle {
            id: look
            anchors.fill: parent
            radius: Theme.radiusOverlay
            color: panel.fill
            border.width: panel.expressive ? 0 : Theme.hairline
            border.color: Theme.stroke
        }

        // Clicks on the panel don't close the menu.
        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.AllButtons
        }

        Flickable {
            id: scroller
            objectName: "menuRows"
            anchors.fill: parent
            contentWidth: width
            contentHeight: panel.contentHeight
            interactive: contentHeight > height
            boundsBehavior: Flickable.StopAtBounds
            WheelScroll {}
            clip: interactive

        Column {
            x: 0
            y: panel.padding
            width: panel.width

            Repeater {
                // Keep the command in JS. A QVariantList model would
                // eagerly read and freeze live labels and enabled states.
                model: panel.visibleEntries.map((_, i) => i)

                delegate: Item {
                    id: row
                    required property int index
                    readonly property var entry: panel.visibleEntries[index] || ({})
                    readonly property bool isCurrent: panel.currentIndex === index
                    readonly property bool usable: entry.enabled !== false
                    enabled: usable
                    objectName: "menuRow:" + index
                    Accessible.role: entry.separator ? Accessible.Separator : entry.header !== undefined
                        ? Accessible.StaticText : entry.iconRow ? Accessible.Grouping : Accessible.MenuItem
                    Accessible.name: panel.plainText(entry.header || panel.label(entry))
                    Accessible.focusable: panel.selectable(entry)
                    Accessible.focused: panel.activeFocus && isCurrent && !panel.pinFocused
                    Accessible.selected: isCurrent
                    Accessible.checkable: entry.checked !== undefined
                    Accessible.checked: entry.checked === true
                    // Older Qt Quick versions have the menu role but
                    // do not expose both expansion states to QML.
                    Component.onCompleted: {
                        const state = row.Accessible
                        if ("expandable" in state)
                            state.expandable = Qt.binding(() => !!row.entry.children)
                        if ("expanded" in state)
                            state.expanded = Qt.binding(() => panel.expandedIndex === row.index)
                    }
                    Accessible.onPressAction: if (visible && enabled && panel.visibleEntries[index] === entry) panel.trigger(index, true)
                    // Expressive: a checked entry sits in a tonal container.
                    readonly property bool selected: panel.expressive && entry.checked === true
                    readonly property color content: selected ? Theme.tertiaryContainerText : panel.ink
                    width: panel.width
                    height: panel.rowHeightOf(entry)

                    // Separator
                    Rectangle {
                        visible: row.entry.separator === true
                        anchors.verticalCenter: parent.verticalCenter
                        x: 0
                        width: parent.width
                        height: 1
                        color: Theme.stroke
                    }

                    // Keep the uncommon parts out of a regular row. In particular
                    // the pin alone has a focus ring, two paths and its own input.
                    // The icon row of file menus: Cut, Copy, Rename...
                    Loader {
                        x: 8
                        anchors.verticalCenter: parent.verticalCenter
                        active: !!row.entry.iconRow
                        sourceComponent: Row {
                            spacing: Theme.gapSmall
                            Repeater {
                                model: (row.entry.iconRow || []).length
                                delegate: Item {
                                    id: iconButton
                                    required property int index
                                    readonly property var modelData: row.entry.iconRow?.[index] || ({})
                                    readonly property bool usable: modelData.enabled !== false
                                    width: 36
                                    height: 36
                                    enabled: usable
                                    Accessible.role: Accessible.MenuItem
                                    Accessible.name: panel.plainText(panel.label(modelData))
                                    Accessible.onPressAction: if (visible && enabled && row.entry.iconRow.includes(modelData)) panel.activated(row.index, index)
                                    Fill {
                                        anchors.fill: parent
                                        radius: panel.expressive ? width / 2 : Theme.radius
                                        color: panel.expressive
                                            ? panel.stateLayer(!iconButton.usable ? 0 : iconMouse.pressed ? Theme.statePressed : iconMouse.containsMouse ? Theme.stateHover : 0)
                                            : !iconButton.usable ? Theme.subtleRest
                                            : iconMouse.pressed ? Theme.subtlePressed : iconMouse.containsMouse ? Theme.subtleHover : Theme.subtleRest
                                    }
                                    Icon {
                                        anchors.centerIn: parent
                                        opacity: iconButton.usable ? 1 : 0.4
                                        name: iconButton.modelData.icon || ""
                                    }
                                    MouseArea {
                                        id: iconMouse
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        enabled: iconButton.usable
                                        onClicked: panel.activated(row.index, iconButton.index)
                                    }
                                }
                            }
                        }
                    }

                    // Group title
                    Text {
                        visible: row.entry.header !== undefined
                        x: 16
                        anchors.verticalCenter: parent.verticalCenter
                        textFormat: Text.PlainText
                        text: row.entry.header || ""
                        color: panel.detail
                        font.pixelSize: Theme.fontCaption
                        font.weight: Font.DemiBold
                    }

                    Item {
                        visible: !row.entry.separator && row.entry.header === undefined && !row.entry.iconRow
                        anchors.fill: parent

                        Fill {
                            objectName: "rowFill"
                            readonly property real amount: !row.isCurrent || !row.usable ? 0
                                : rowMouse.pressed ? Theme.statePressed : Theme.stateHover
                            x: 4
                            width: parent.width - 8
                            height: parent.height
                            // 4 inside the menu: the menu's corners less
                            // that (Theme.nested), every row alike.
                            radius: Theme.nested(Theme.radiusOverlay, 4,
                                !panel.expressive ? Theme.radius : row.selected ? Theme.shapeMedium : Theme.shapeExtraSmall)
                            color: panel.expressive
                                ? (row.selected ? Theme.mix(Theme.tertiaryContainer, Theme.tertiaryContainerText, amount) : panel.stateLayer(amount))
                                : !row.isCurrent || !row.usable ? Theme.subtleRest
                                : rowMouse.pressed ? Theme.subtlePressed : Theme.subtleHover
                        }

                        // Icon, or the check mark or dot of choice entries.
                        Item {
                            x: 16
                            width: 16
                            height: 16
                            anchors.verticalCenter: parent.verticalCenter
                            visible: panel.hasIcons
                            opacity: row.usable ? 1 : 0.4
                            Icon {
                                anchors.fill: parent
                                visible: row.entry.checked === undefined && !!row.entry.icon
                                source: row.entry.icon
                                    ? (row.entry.icon.indexOf(":") > 0 ? Theme.versionedIcon(row.entry.icon) : Theme.icons + encodeURIComponent(row.entry.icon))
                                    : ""
                            }
                            Loader {
                                anchors.fill: parent
                                active: row.entry.checked === true && !row.entry.radio
                                sourceComponent: Shape {
                                    anchors.fill: parent
                                    preferredRendererType: Shape.CurveRenderer
                                    ShapePath {
                                        strokeColor: row.content
                                        strokeWidth: 1.5
                                        fillColor: "transparent"
                                        capStyle: ShapePath.RoundCap
                                        joinStyle: ShapePath.RoundJoin
                                        startX: 3; startY: 8.5
                                        PathLine { x: 6.5; y: 12 }
                                        PathLine { x: 13; y: 4.5 }
                                    }
                                }
                            }
                            Rectangle {
                                visible: row.entry.checked === true && row.entry.radio === true
                                anchors.centerIn: parent
                                width: 6
                                height: 6
                                radius: 3
                                color: row.content
                            }
                        }

                        Text {
                            x: panel.textLeft
                            width: parent.width - x - 16 - (row.entry.children || row.entry.pin ? 28 : 0) - shortcutText.implicitWidth
                            anchors.verticalCenter: parent.verticalCenter
                            // The keyboard letter shows only when the menu was
                            // opened from the keyboard.
                            textFormat: panel.keyboardMode ? Text.StyledText : Text.PlainText
                            text: {
                                const label = panel.label(row.entry)
                                return panel.keyboardMode ? panel.styledText(label) : panel.plainText(label)
                            }
                            color: row.usable ? row.content : panel.detail
                            font.pixelSize: Theme.fontBody
                            font.weight: row.selected ? Theme.weightLabel : Font.Normal
                            elide: Text.ElideRight
                        }
                        Text {
                            id: shortcutText
                            anchors { right: parent.right; rightMargin: row.entry.children ? 36 : 16; verticalCenter: parent.verticalCenter }
                            textFormat: Text.PlainText
                            text: row.entry.shortcut || ""
                            color: panel.detail
                            font.pixelSize: Theme.fontCaption
                        }
                        // Submenu arrow.
                        Loader {
                            anchors { right: parent.right; rightMargin: 16; verticalCenter: parent.verticalCenter }
                            width: 8
                            height: 10
                            active: !!row.entry.children
                            sourceComponent: Shape {
                                preferredRendererType: Shape.CurveRenderer
                                ShapePath {
                                    strokeColor: panel.detail
                                    strokeWidth: 1.2
                                    fillColor: "transparent"
                                    capStyle: ShapePath.RoundCap
                                    joinStyle: ShapePath.RoundJoin
                                    startX: 2; startY: 1
                                    PathLine { x: 6; y: 5 }
                                    PathLine { x: 2; y: 9 }
                                }
                            }
                        }
                    }

                    MouseArea {
                        id: rowMouse
                        TouchPress { id: rowTouch; inFlickable: true }
                        anchors.fill: parent
                        enabled: !row.entry.separator && row.entry.header === undefined && !row.entry.iconRow
                        hoverEnabled: true
                        acceptedButtons: Qt.LeftButton | Qt.RightButton
                        onEntered: if (!panel.hoverSuppressed) selectRow()
                        onPositionChanged: mouse => {
                            // A new delegate under the still pointer can
                            // also receive a synthetic position change.
                            const pos = mapToItem(panel.parent, mouse.x, mouse.y)
                            const moved = Math.abs(pos.x - panel.lastPointer.x) >= 1
                                || Math.abs(pos.y - panel.lastPointer.y) >= 1
                            panel.lastPointer = pos
                            if (panel.hoverSuppressed && moved && containsMouse) {
                                panel.hoverSuppressed = false
                                selectRow()
                            }
                        }
                        function selectRow() {
                            panel.lastPointer = mapToItem(panel.parent, mouseX, mouseY)
                            panel.pointing = true
                            panel.currentIndex = row.usable ? row.index : -1
                            panel.pointing = false
                            panel.hovered(row.index, row.y + panel.padding - scroller.contentY)
                        }
                        onExited: {
                            if (!panel.hoverSuppressed && panel.currentIndex === row.index && !row.entry.children) {
                                panel.currentIndex = -1
                            }
                        }
                        onClicked: mouse => {
                            if (rowTouch.touching && rowTouch.moved) return
                            // A hold reaches the pin and removal commands
                            // of a jump list file without hovering over it.
                            if (row.entry.context && (mouse.button === Qt.RightButton || rowTouch.held())) {
                                const p = mapToItem(panel.parent, mouse.x, mouse.y)
                                panel.contextRequested(row.index, p.x, p.y)
                                return
                            }
                            panel.trigger(row.index, false)
                        }
                    }

                    // Tab switches between a jump list item and its pin.
                    Loader {
                        anchors { right: parent.right; rightMargin: 8; verticalCenter: parent.verticalCenter }
                        width: 28
                        height: 28
                        active: !!row.entry.pin
                        sourceComponent: Item {
                            objectName: "menuPin:" + row.index
                            visible: row.isCurrent || rowMouse.containsMouse || pinMouse.containsMouse
                            enabled: row.usable
                            Accessible.role: Accessible.Button
                            Accessible.name: panel.plainText(row.entry.pin?.label) + " " + panel.plainText(panel.label(row.entry))
                            Accessible.focused: panel.activeFocus && row.isCurrent && panel.pinFocused
                            Accessible.checkable: true
                            Accessible.checked: row.entry.pin?.pinned === true
                            Accessible.onPressAction: if (visible && enabled && panel.visibleEntries[row.index] === row.entry) panel.togglePin(row.index)
                            FocusRing { visible: row.isCurrent && panel.pinFocused }
                            Fill {
                                anchors.fill: parent
                                radius: panel.expressive ? width / 2 : Theme.radius
                                color: panel.expressive ? panel.stateLayer(pinMouse.containsMouse ? Theme.stateHover : 0)
                                                        : pinMouse.containsMouse ? Theme.subtleHover : Theme.subtleRest
                            }
                            Shape {
                                anchors.centerIn: parent
                                width: 14
                                height: 14
                                rotation: row.entry.pin && row.entry.pin.pinned ? 0 : 45
                                preferredRendererType: Shape.CurveRenderer
                                ShapePath {
                                    strokeColor: panel.ink
                                    strokeWidth: 1.2
                                    fillColor: row.entry.pin && row.entry.pin.pinned ? panel.ink : "transparent"
                                    joinStyle: ShapePath.RoundJoin
                                    capStyle: ShapePath.RoundCap
                                    startX: 4.5; startY: 1
                                    PathLine { x: 9.5; y: 1 }
                                    PathLine { x: 9; y: 6 }
                                    PathLine { x: 11.5; y: 8.5 }
                                    PathLine { x: 2.5; y: 8.5 }
                                    PathLine { x: 5; y: 6 }
                                    PathLine { x: 4.5; y: 1 }
                                }
                                ShapePath {
                                    strokeColor: panel.ink
                                    strokeWidth: 1.2
                                    capStyle: ShapePath.RoundCap
                                    startX: 7; startY: 8.5
                                    PathLine { x: 7; y: 13 }
                                }
                            }
                            MouseArea {
                                id: pinMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                onClicked: panel.togglePin(row.index)
                            }
                        }
                    }
                }
            }
        }
        }
    }
}
