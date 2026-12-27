// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound
import QtQuick
import Vela.Controls
import Vela.Gallery

Example {
    id: page
    guide: qsTr("Scroll in both directions. Each cell shows a branch, a child and a column. Sorting keeps the selected item.")
    focusHint: qsTr("Use arrows to move, Return to expand or collapse, and Tab to reach the next view.")
    start: sort
    property alias tree: treeView
    property alias table: tableView
    property alias model: sourceModel
    property int selected: 10
    property int selectedColumn: 0
    readonly property int group: selected - selected % 10

    TestSheet { id: sourceModel }

    function showCell(view, row: int) {
        view.forceLayout()
        view.positionViewAtCell(Qt.point(selectedColumn, row), TableView.Contain)
    }
    function choose(view, key: int, column: int) {
        selected = key
        selectedColumn = column
        view.forceActiveFocus(Qt.TabFocusReason)
        page.record(qsTr("Selected %1 · %2").arg(key).arg(column + 1))
    }
    function treeRow(key: int): int {
        const index = sourceModel.index(sourceModel.rowForKey(key), 0)
        return treeView.rowAtIndex(index)
    }
    function restore() {
        tableView.forceLayout()
        treeView.forceLayout()
        const parent = treeRow(group)
        if (parent < 0)
            return
        if (selected !== group && !treeView.isExpanded(parent))
            treeView.expand(parent)
        showCell(tableView, sourceModel.rowForKey(selected))
        showCell(treeView, parent + selected % 10)
    }
    function toggle() {
        const row = treeRow(group)
        if (row < 0)
            return
        selected = group
        treeView.toggleExpanded(row)
        treeView.forceActiveFocus(Qt.TabFocusReason)
        showCell(treeView, row)
    }
    function step(view, event) {
        let row = view === treeView ? treeRow(group) + selected % 10 : sourceModel.rowForKey(selected)
        let column = selectedColumn
        switch (event.key) {
        case Qt.Key_Right: ++column; break
        case Qt.Key_Left: --column; break
        case Qt.Key_Down: ++row; break
        case Qt.Key_Up: --row; break
        case Qt.Key_Return:
        case Qt.Key_Enter:
            if (view === treeView && !event.isAutoRepeat)
                toggle()
            event.accepted = view === treeView
            return
        default:
            event.accepted = false
            return
        }
        event.accepted = true
        row = Math.max(0, Math.min(view.rows - 1, row))
        column = Math.max(0, Math.min(view.columns - 1, column))
        const index = view.index(row, column)
        const key = sourceModel.data(index, Qt.UserRole)
        if (key) {
            choose(view, key, column)
            showCell(view, row)
        }
    }

    Flow {
        width: page.available
        spacing: 10
        Button {
            id: sort
            objectName: "sort"
            text: qsTr("Reverse order")
            onClicked: {
                page.model.reverse()
                Qt.callLater(page.restore)
                page.record(text)
            }
        }
        Button {
            text: qsTr("Toggle branch")
            onClicked: page.toggle()
        }
    }
    component Cell: Rectangle {
        id: cell
        required property int itemKey
        required property string display
        required property int column
        required property int row
        required property TableView grid
        property bool opened: false
        readonly property bool branch: grid === treeView && column === 0 && itemKey % 10 === 0
        readonly property bool current: (grid === treeView ? page.selected : page.group) === itemKey
            && page.selectedColumn === column
        implicitWidth: Math.max(130, Theme.fontBody * 9)
        implicitHeight: Math.max(36, Theme.fontBody + 16)
        color: current ? Theme.selectionHover : row % 2 ? Theme.card : Theme.subtleRest
        Accessible.role: Accessible.Cell
        Accessible.name: display
        Accessible.selected: current
        Accessible.onPressAction: activate()
        function activate() {
            page.choose(grid, itemKey, column)
            if (branch)
                page.toggle()
            else
                page.showCell(grid, row)
        }
        Chevron {
            visible: cell.branch
            down: cell.opened
            anchors { left: parent.left; leftMargin: 8; verticalCenter: parent.verticalCenter }
        }
        RoleText {
            anchors {
                left: parent.left; leftMargin: cell.branch ? 24 : cell.itemKey % 10 ? 32 : 10
                right: parent.right; rightMargin: 8; verticalCenter: parent.verticalCenter
            }
            text: cell.display
            elide: Text.ElideRight
        }
        Rectangle {
            visible: cell.current && cell.grid.activeFocus
            anchors.fill: parent
            color: "transparent"
            border.width: 2
            border.color: Theme.text
        }
        TapHandler { onTapped: cell.activate() }
    }

    RoleText { text: qsTr("Table"); role: RoleText.Label }
    TableView {
        id: tableView
        width: page.available
        height: 190
        clip: true
        activeFocusOnTab: true
        keyNavigationEnabled: false
        model: sourceModel
        delegate: Cell { grid: tableView }
        boundsBehavior: Flickable.StopAtBounds
        Keys.onPressed: event => page.step(tableView, event)
        onActiveFocusChanged: if (activeFocus) page.showCell(tableView, sourceModel.rowForKey(page.group))
        WheelScroll {}
    }
    RoleText { text: qsTr("Tree"); role: RoleText.Label }
    TreeView {
        id: treeView
        width: page.available
        height: 190
        clip: true
        activeFocusOnTab: true
        keyNavigationEnabled: false
        model: sourceModel
        delegate: Cell {
            required property bool expanded
            opened: expanded
            grid: treeView
        }
        boundsBehavior: Flickable.StopAtBounds
        Keys.onPressed: event => page.step(treeView, event)
        onActiveFocusChanged: if (activeFocus) Qt.callLater(page.restore)
        WheelScroll {}
    }
}
