// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-FileCopyrightText: 2026 Lowell137
// SPDX-License-Identifier: GPL-3.0-or-later

pragma Singleton
pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls

// The shell surfaces' styles (taskbar-style=, startmenu-style=,
// notifications-style= of vela.conf; themes/taskbar/, startmenu/,
// notifications/; docs/configuration.md, "Theme files"): sizes, shapes and
// layouts of the taskbar, the Start menu, quick settings and the notification
// center, like Windhawk's three stylers. Colors and radii shared with the
// apps are Theme's.
//
// Every token reads its key with Theme.themed() and falls back to what Vela
// draws without a style, so with no style chosen nothing changes. Numbers are
// clamped to what still lays out; flags are 0 or 1 in the files.
QtObject {
    id: styles

    function flag(key, fallback) {
        return Theme.themed(key, fallback ? 1 : 0) !== 0
    }
    function size(key, fallback, low, high) {
        return Math.max(low, Math.min(high, Math.round(Theme.themed(key, fallback))))
    }

    // --- the taskbar (themes/taskbar/) ---
    readonly property TaskbarStyle taskbar: TaskbarStyle {}
    component TaskbarStyle: QtObject {
        // The layout: taskbar-variant, -margin, -radius, -fit and -edge, read
        // by themefile.h's taskbarLayout(), the one rule that Start's placement
        // and Settings (the alignment, the preview) read too.
        readonly property var layout: Style.taskbarLayout(Style.theme, Theme.light)
        // Named built-in layouts; existing per-property styles remain compatible.
        readonly property string variant: layout.variant
        readonly property bool orbit: variant === "orbit"
        readonly property bool compact: orbit && typeof Config !== "undefined" && !!Config.orbitCompact
        // A look of its own (a style, or the theme's keys for it): the
        // compositor makes the bar glass from 4% alpha.
        readonly property bool chosen: Style.chosenStyles.indexOf("taskbar") >= 0
        // The edge it sits on (taskbar/position, docs/taskbar.md §11):
        // "bottom", "top", "left" or "right". Every panel it opens comes from
        // that edge.
        // (Config is the shell's; tests that load this file alone have none.)
        readonly property string position: typeof Config !== "undefined" && Config.taskbarPosition ? Config.taskbarPosition : "bottom"
        readonly property bool vertical: position === "left" || position === "right"
        // How far it reaches into the screen: its height, or as wide on a
        // vertical bar (never under 56: the clock's two lines must fit).
        readonly property int thickness: vertical ? Math.max(height, 56) : height
        // Its edge as a layer-shell anchor (top 1, bottom 2, left 4, right 8).
        readonly property int edgeAnchor: position === "top" ? 1 : position === "left" ? 4 : position === "right" ? 8 : 2
        // Where a panel comes from, `distance` units towards the bar.
        function towards(distance) {
            return position === "top" ? Qt.point(0, -distance) : position === "left" ? Qt.point(-distance, 0)
                : position === "right" ? Qt.point(distance, 0) : Qt.point(0, distance)
        }
        // The output's area outside the bar, which panels keep to.
        function usable(screenWidth, screenHeight) {
            return Qt.rect(position === "left" ? thickness : 0, position === "top" ? thickness : 0,
                screenWidth - (vertical ? thickness : 0), screenHeight - (vertical ? 0 : thickness))
        }
        // A panel window's top-left on the output, anchored at `edges` (the
        // layer-shell bits above; neither left nor right: centered) inside the
        // usable area, `left` and `top` its margins there.
        function origin(edges, width, height, screenWidth, screenHeight, left, top) {
            const area = usable(screenWidth, screenHeight)
            const x = (edges & 4) ? area.x + (left || 0) : (edges & 8) ? area.x + area.width - width
                : area.x + (area.width - width) / 2
            const y = (edges & 1) ? area.y + (top || 0) : (edges & 2) ? area.y + area.height - height
                : area.y + (area.height - height) / 2
            return Qt.point(x, y)
        }
        // A panel's margin inside its window on `side` ("left", "top",
        // "right", "bottom"), anchored at `edges`: `gap` on the bar's side,
        // 12 at the screen's edges it is anchored to, `room` (its shadow's)
        // where it faces the screen.
        function pad(side, edges, gap, room) {
            const bit = side === "top" ? 1 : side === "bottom" ? 2 : side === "left" ? 4 : 8
            return side === position ? gap : (edges & bit) ? 12 : room
        }
        // The corner the tray's panels open in (quick settings, the
        // notification center, the clipboard, notifications): the clock's.
        readonly property int trayCorner: position === "top" ? 1 | 8 : position === "left" ? 2 | 4 : 2 | 8
        // The bar's height; the panels it opens sit above it. A floating pill
        // sits `margin` inside it above and below, so the bar is at least as
        // tall as the pill's buttons with 4 units above and below, plus the
        // margins: Vela Floating's 48 with margins of 10 left a 28-unit pill
        // for 40-unit buttons and a two-line clock, which it cut.
        // Keep 32-unit targets in compact Orbit, with two units inside each
        // end of the pill and four outside. The layer reserves 44 in total.
        readonly property int height: compact ? buttonHeight + 4 + 2 * margin
            : Math.max(styles.size("taskbar-height", 48, 32, 96), floating ? buttonHeight + 8 + 2 * margin : 0)
        // Floating: the bar is a pill this far from the window's edges, with
        // these corners; a margin or a radius makes it float.
        readonly property int margin: compact ? 4 : layout.margin
        readonly property int radius: compact ? pillHeight / 2 : layout.radius
        readonly property bool floating: layout.floating
        // A floating bar that spans the screen keeps this gap at its sides.
        readonly property int sideMargin: styles.size("taskbar-side-margin", margin, 0, 400)
        // fit: apps and tray side by side in one centered pill (WindowGlass),
        // floating only; split-gap: the tray a pill of its own, that far;
        // split-radius: the corners where they part. edge, fitted only: two
        // pills, the tray at the screen's right edge, the apps centered (1)
        // or at the left (2); flush: the apps' pill sits on the bottom edge.
        readonly property bool fit: layout.fit
        readonly property int splitGap: styles.size("taskbar-split-gap", variant === "floating-split" ? 8 : 0, 0, 48)
        readonly property int splitRadius: styles.size("taskbar-split-radius", 5, 0, 48)
        readonly property int edge: layout.edge
        readonly property bool flush: styles.flag("taskbar-flush", false)
        // Expressive: none, as the expressive panels (M3's floating toolbar
        // has no outline).
        readonly property color stroke: Theme.themed("taskbar-stroke", Theme.expressive ? "transparent" : Theme.stroke)
        // The buttons.
        readonly property int buttonWidth: styles.size("taskbar-button-width", 44, 24, 96)
        readonly property int buttonHeight: orbit ? 32 : styles.size("taskbar-button-height", 40, 24, 96)
        // In a floating pill the buttons and the highlights follow its ends
        // (Theme.nested): `gap` inside it above and below, `own` on a bar
        // that does not float, or where the pill's radius is no larger.
        readonly property real pillHeight: height - 2 * margin
        function corner(gap, own) {
            return floating ? Theme.nested(Math.min(radius, pillHeight / 2), gap, own) : own
        }
        readonly property int ownButtonRadius: styles.size("taskbar-button-radius", Theme.radius, 0, 48)
        readonly property real buttonRadius: corner((pillHeight - buttonHeight) / 2, ownButtonRadius)
        readonly property int iconSize: styles.size("taskbar-icon-size", 26, 12, 64)
        readonly property int spacing: styles.size("taskbar-spacing", 4, 0, 24)
    }

    // --- the Start menu (themes/startmenu/) ---
    readonly property StartStyle startMenu: StartStyle {}
    component StartStyle: QtObject {
        // A look of its own (a style, or the theme's keys for it): its blur is
        // rounded like the panel, glass from 4%.
        readonly property bool chosen: Style.chosenStyles.indexOf("startmenu") >= 0
        // expressive: Vela Expressive's (M3 Expressive's look, StartMenu.qml
        // and AppTile.qml): a taller search pill, the pinned apps in a tonal
        // container, the selected tile in secondary container.
        readonly property string variant: Theme.themed("startmenu-variant", "default")
        readonly property bool orbit: variant === "orbit"
        readonly property bool expressive: variant === "expressive"
        // The menu's size with its margins, as in the files (StartMenu.qml
        // takes the panel out of it): 660 x 732 is Vela's 640 x 700 panel.
        readonly property int width: styles.size("startmenu-width", 660, 360, 1600)
        readonly property int height: styles.size("startmenu-height", 732, 320, 2000)
        // Expressive: M3's extra large corners (28), Vela's choice for a panel.
        readonly property int radius: styles.size("startmenu-radius", expressive ? Theme.shapeExtraLarge : Theme.radiusOverlay, 0, 48)
        readonly property color surface: Theme.themed("startmenu-surface", Theme.surface)
        readonly property int cellHeight: styles.size("startmenu-cell-height", 96, 64, 160)
    }

    // --- quick settings and the notification center (themes/notifications/) ---
    readonly property QtObject quickSettings: QtObject {
        readonly property bool chosen: Style.chosenStyles.indexOf("notifications") >= 0
        readonly property string variant: Theme.themed("quicksettings-variant", "default")
        // expressive: Vela Expressive's (M3 Expressive's look): wide tiles two
        // to a row that change shape (QsTile.qml), the panel in M3's extra
        // large corners (28, Vela's choice for a panel), a tile's square
        // corners M3's medium toggle button's (CornerLarge, 16: the panel's
        // 28 less its 12 of padding); borderless, a flat footer and a thick
        // slider unless the keys say otherwise.
        readonly property bool expressive: variant === "expressive"
        readonly property int radius: styles.size("quicksettings-radius", variant === "classic" ? 0 : expressive ? Theme.shapeExtraLarge : Theme.radiusOverlay, 0, 48)
        // What the panel holds, that far from its edges; a tile's corners
        // follow the panel's from there (Theme.nested): its own radius
        // (quicksettings-tile-radius) where the panel's is no larger than
        // the padding.
        readonly property int pad: expressive ? 12 : 16
        readonly property int tileRadius: Theme.nested(radius, pad, styles.size("quicksettings-tile-radius", expressive ? 16 : Theme.radius, 0, 24))
        readonly property color surface: Theme.themed("quicksettings-surface", Theme.surface)
        // WindowGlass's: borders only along the panel's top edge and the tiles'
        // bottom edge; a split tile's arrow right beside its icon; no footer
        // band (a line above the sliders, the mixer's icon by the arrow); a
        // thick slider with a wide knob.
        readonly property bool borderless: styles.flag("quicksettings-borderless", variant === "glass" || expressive)
        readonly property bool inlineArrow: styles.flag("quicksettings-inline-arrow", variant === "glass")
        readonly property bool flatFooter: styles.flag("quicksettings-flat-footer", variant === "glass" || expressive)
        readonly property bool thickSlider: styles.flag("quicksettings-thick-slider", variant === "glass" || expressive)
    }
    readonly property QtObject notifications: QtObject {
        readonly property bool chosen: Style.chosenStyles.indexOf("notifications") >= 0
        // expressive: Vela Expressive's (M3 Expressive's look,
        // NotificationCenter.qml): an app's notifications one container, the
        // header in the emphasis weight, a tonal "Clear all", today a full
        // primary circle; the panels in M3's extra large corners (28) and the
        // cards in Vela's large ones (Theme.shapeLarge), Vela's choices.
        readonly property string variant: Theme.themed("notifications-variant", "default")
        readonly property bool expressive: variant === "expressive"
        readonly property int radius: styles.size("notifications-radius", expressive ? Theme.shapeExtraLarge : Theme.radiusOverlay, 0, 48)
        // The cards in the center's list, 8 inside its panel, follow the
        // panel's corners from there (Theme.nested): notifications-card-radius
        // where the panel's is no larger than 8.
        readonly property int listInset: 8
        readonly property int ownCardRadius: styles.size("notifications-card-radius", expressive ? Theme.shapeLarge : Theme.radius, 0, 24)
        readonly property int cardRadius: Theme.nested(radius, listInset, ownCardRadius)
        readonly property color surface: Theme.themed("notifications-surface", Theme.surface)
        // Today in the calendar: a circle (16), or a rounded square.
        readonly property int todayRadius: styles.size("notifications-today-radius", 16, 0, 24)
        // focus=0: no focus session under the calendar.
        readonly property bool focus: styles.flag("notifications-focus", true)
    }

}
