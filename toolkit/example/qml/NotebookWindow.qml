// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound
import QtQuick
import Vela.Controls
import Vela.Journal

AppWindow {
    id: win
    required property Notebook book
    title: qsTr("Travel journal")
    width: 1020
    height: 666
    minimumWidth: 344
    minimumHeight: 340
    allowGlass: true

    readonly property bool compact: width < 720
    readonly property bool indexPage: trailHistory.current === "index"
    readonly property int selectedKey: indexPage ? 0 : Number(trailHistory.current)
    readonly property bool dirty: selectedKey && draft !== committed
    readonly property bool saving: request !== 0
    readonly property bool canSave: dirty && draft.trim() && !saving && !conflict && !detail.editor.inputMethodComposing
    readonly property bool hasDetail: !indexPage && (selectedKey <= book.count || dirty || saving)
    property string committed
    property int revision
    property string draft
    property int request: 0
    property bool failed: false
    property bool conflict: false
    property bool failNextSave: false
    property string latest
    property int discarded: 0
    property var pending: null
    property bool accepted: false
    property bool dismissed: false
    signal retire()
    property alias history: trailHistory
    property alias projection: notes
    property alias query: rail.query
    property alias editor: detail.editor
    property alias strip: strip
    property alias menu: stack
    property alias confirmation: discard

    function read() {
        committed = book.title(selectedKey)
        draft = committed
        revision = book.revision(selectedKey)
        failed = false
        conflict = false
        latest = ""
    }
    function submit() {
        if (!canSave || inputBlocked || !visible)
            return
        failed = false
        request = book.save(selectedKey, revision, draft, failNextSave)
        failNextSave = false
    }
    function afterEdit(callback) {
        if (inputBlocked || saving || !visible)
            return
        if (!dirty) {
            callback()
            return
        }
        pending = callback
        dismissed = false
        accepted = false
        discard.open()
    }
    function resumeChoice() {
        if (!dismissed || !visible || !pending)
            return
        const next = pending
        pending = null
        dismissed = false
        if (accepted) {
            ++discarded
            read()
            next()
        } else {
            detail.edit()
        }
    }
    function arrive() {
        read()
        if (indexPage)
            rail.focusList()
        else
            detail.edit()
    }
    function choose(key: int) {
        if (key < 0 || key > book.count)
            return
        if (selectedKey === key) {
            if (key)
                detail.edit()
            return
        }
        afterEdit(() => {
            if (key > book.count)
                return
            trailHistory.visit(key ? String(key) : "index")
            arrive()
        })
    }
    function findEntry() {
        if (compact && !indexPage) {
            afterEdit(() => {
                trailHistory.visit("index")
                read()
                rail.find()
            })
        } else {
            rail.find()
        }
    }

    onClosing: event => {
        if (inputBlocked) {
            event.accepted = false
        } else if (dirty && !saving) {
            event.accepted = false
            afterEdit(() => win.close())
        } else {
            // The book keeps its accepted write. A temporary hide for
            // display recovery leaves this view subscribed to the result.
            request = 0
            pending = null
            retire()
        }
    }
    function readPending() {
        if (!inputBlocked && visible && latest && !saving && !dirty && !editor.inputMethodComposing)
            read()
    }
    onInputBlockedChanged: readPending()
    onVisibleChanged: {
        if (visible && dismissed) Qt.callLater(win.resumeChoice)
        if (visible && latest) Qt.callLater(win.readPending)
    }
    onDirtyChanged: if (!dirty && latest) Qt.callLater(win.readPending)
    Connections {
        target: win.editor
        function onInputMethodComposingChanged() {
            if (!win.editor.inputMethodComposing)
                Qt.callLater(win.readPending)
        }
    }
    Connections {
        target: win.book
        function onStateChanged() {
            if (win.book.state === Notebook.Ready && win.indexPage && !win.compact && !trailHistory.canGoForward) {
                trailHistory.visit("1")
                win.read()
            }
        }
        function onStored(key) {
            if (key !== win.selectedKey)
                return
            if (win.visible && !win.saving && !win.dirty && !win.inputBlocked && !win.editor.inputMethodComposing)
                win.read()
            else
                win.latest = win.book.title(key)
        }
        function onFinished(ticket, result) {
            if (ticket !== win.request)
                return
            win.request = 0
            if (result === Notebook.Saved) {
                win.read()
            } else {
                win.failed = result === Notebook.Failed
                win.conflict = result === Notebook.Conflict
                win.latest = win.book.title(win.selectedKey)
                if (win.active && !win.inputBlocked)
                    detail.edit()
            }
        }
    }
    Component.onCompleted: {
        if (book.state === Notebook.Ready && !compact) {
            trailHistory.visit("1")
            read()
        }
    }

    NoteList { id: notes; sourceModel: win.book; query: rail.query }
    LocationHistory {
        id: trailHistory
        initial: "index"
        onRevisited: win.arrive()
    }
    NavigationShortcuts {
        enabled: !win.saving
        backEnabled: trailHistory.canGoBack
        forwardEnabled: trailHistory.canGoForward
        onBack: win.afterEdit(() => trailHistory.back())
        onForward: win.afterEdit(() => trailHistory.forward())
    }
    Command {
        id: save
        commandId: "save"
        icon.name: "document-save"
        text: qsTr("Save")
        hint: "Ctrl+S"
        enabled: win.canSave
        onTriggered: win.submit()
    }
    Command {
        id: undo
        commandId: "discard"
        icon.name: "edit-undo"
        text: qsTr("Discard changes")
        enabled: win.dirty && !win.saving
        onTriggered: win.afterEdit(() => detail.edit())
    }
    Command {
        id: sort
        commandId: "sort"
        icon.name: notes.reversed ? "view-sort-ascending" : "view-sort-descending"
        text: notes.reversed ? qsTr("Oldest first") : qsTr("Newest first")
        enabled: win.book.state === Notebook.Ready && rail.visible
        onTriggered: notes.reversed = !notes.reversed
    }
    Command {
        id: reload
        commandId: "reload"
        text: qsTr("Refresh")
        icon.name: "view-refresh"
        hint: "Ctrl+R"
        enabled: !win.saving
        onTriggered: win.book.refresh()
    }
    Command {
        id: extra
        commandId: "window"
        text: qsTr("New window")
        icon.name: "window-new"
        hint: "Ctrl+N"
        onTriggered: win.book.newWindow()
    }
    Shortcut { sequences: [StandardKey.Save]; autoRepeat: false; enabled: !win.inputBlocked && save.enabled; onActivated: save.trigger() }
    Shortcut { sequences: [StandardKey.New]; autoRepeat: false; enabled: !win.inputBlocked; onActivated: extra.trigger() }
    Shortcut { sequence: "Ctrl+R"; autoRepeat: false; enabled: !win.inputBlocked && reload.enabled; onActivated: reload.trigger() }
    Shortcut { sequences: [StandardKey.Find]; autoRepeat: false; enabled: !win.inputBlocked; onActivated: win.findEntry() }

    function popup(entries, opener, initial, keyboard = opener.visualFocus) {
        const p = opener.mapToItem(stack, 0, opener.height)
        stack.open(entries, p.x, p.y + 2, { keyboard, initialCommand: initial ?? "" })
    }

    PageLayout {
        id: layout
        anchors.fill: parent
        navigationWidth: win.compact ? (win.hasDetail ? 0 : width) : 292
        readonly property bool showPage: !win.compact || win.hasDetail
        navigation: JournalList {
            id: rail
            anchors.fill: parent
            book: win.book
            projection: notes
            selectedKey: win.selectedKey
            busy: win.saving
            onOpenEntry: key => win.choose(key)
            onActions: opener => win.popup([
                { text: qsTr("Load 10,000 entries"), enabled: !win.saving, action: () => win.book.refresh() },
                { text: qsTr("Load an empty journal"), action: () => win.book.refresh(0) },
                { text: qsTr("Simulate a failed refresh"), action: () => win.book.refresh(10000, true) },
                { text: qsTr("Fail the next save"), checked: win.failNextSave,
                    action: () => { win.failNextSave = !win.failNextSave } },
                sort.menuEntry(), extra.menuEntry()
            ], opener)
        }
        header: Item {
            visible: layout.showPage
            width: parent.width
            height: Math.max(66, trail.implicitHeight + 28)
            Row {
                id: arrows
                anchors { left: parent.left; leftMargin: 14; verticalCenter: parent.verticalCenter }
                ToolButton {
                    objectName: "back"
                    icon.name: "go-previous"
                    tooltip: qsTr("Back")
                    enabled: trailHistory.canGoBack && !win.saving
                    onClicked: win.afterEdit(() => trailHistory.back())
                }
                ToolButton {
                    icon.name: "go-next"
                    tooltip: qsTr("Forward")
                    enabled: trailHistory.canGoForward && !win.saving
                    onClicked: win.afterEdit(() => trailHistory.forward())
                }
            }
            Breadcrumbs {
                id: trail
                anchors { left: arrows.right; leftMargin: Theme.gap; right: parent.right; rightMargin: Theme.inset; verticalCenter: parent.verticalCenter }
                heading: true
                overflowLabel: qsTr("Parent pages")
                items: [{ key: "index", title: qsTr("Journal") }]
                    .concat(win.hasDetail ? [{ key: String(win.selectedKey), title: qsTr("Entry %1").arg(win.selectedKey) }] : [])
                onActivated: key => win.choose(key === "index" ? 0 : Number(key))
                onShowMenu: (entries, opener, initial, keyboard) => win.popup(entries, opener, initial, keyboard)
            }
        }
        commands: Item {
            visible: layout.showPage
            width: parent.width
            height: strip.implicitHeight + 16
            CommandStrip {
                id: strip
                anchors { left: parent.left; right: parent.right; margins: 12; verticalCenter: parent.verticalCenter }
                commands: [save, undo, sort, reload, extra]
                menus: stack
                moreLabel: qsTr("More actions")
            }
            Rectangle { anchors.bottom: parent.bottom; width: parent.width; height: 1; color: Theme.divider }
        }
        body: Rectangle {
            visible: layout.showPage
            anchors.fill: parent
            color: Theme.layer
            EntryPage {
                id: detail
                anchors.fill: parent
                visible: win.hasDetail
                noteKey: win.selectedKey
                revision: win.revision
                committed: win.committed
                draft: win.draft
                saving: win.saving
                failed: win.failed
                conflict: win.conflict
                canSave: win.canSave
                currentTitle: win.latest
                onEdited: text => { win.draft = text; win.failed = false }
                onSave: win.submit()
                onRestore: win.afterEdit(() => detail.edit())
            }
            PageMessage {
                width: Math.max(0, parent.width - 40)
                anchors.centerIn: parent
                mode: win.hasDetail ? PageMessage.Content : PageMessage.Empty
                message: win.book.count ? qsTr("Select an entry to edit its title.") : qsTr("Refresh to load the sample entries.")
            }
        }
        overlay: [
            Dialog {
                id: discard
                objectName: "discard"
                title: qsTr("Discard your changes?")
                text: qsTr("The saved title will stay in the journal.")
                buttons: [
                    { text: qsTr("Discard"), value: "discard" },
                    { text: qsTr("Keep editing"), accent: true, value: "cancel" }
                ]
                fallbackFocus: detail.editor
                onChosen: choice => win.accepted = choice === "discard"
                onDismissed: {
                    win.dismissed = true
                    win.resumeChoice()
                }
            },
            MenuStack { id: stack; anchors.fill: parent; fallbackFocus: detail.visible ? detail.editor : rail }
        ]
    }
}
