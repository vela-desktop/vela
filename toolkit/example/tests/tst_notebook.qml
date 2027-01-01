// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import Vela.Journal
import Vela.Test

TestCase {
    id: test
    name: "Notebook"
    when: windowShown
    property var win
    property var book
    property var other
    TestLook { id: look }
    Component { id: model; Notebook { manual: true } }
    Component { id: view; NotebookWindow {} }

    function open() {
        const w = view.createObject(null, { book: book })
        verify(w !== null)
        w.show()
        compare(w.title, Qt.locale().name.startsWith("it") ? "Diario di viaggio" : "Travel journal")
        w.requestActivate()
        tryCompare(w, "active", true)
        return w
    }
    function init() {
        book = model.createObject(test)
        verify(book !== null)
        book.finish(book.refresh(), true)
        win = open()
        compare(win.selectedKey, 1)
        waitForRendering(win.contentItem)
    }
    function cleanup() {
        verify(look.apply(""))
        for (const w of [win, other]) {
            if (w) {
                w.hide()
                w.destroy()
            }
        }
        // The views and their proxies borrow the model.
        wait(0)
        book.destroy()
        other = null
        win = null
    }
    function type(w, text) {
        w.requestActivate()
        tryCompare(w, "active", true)
        w.editor.forceActiveFocus()
        w.editor.selectAll()
        AccessibleProbe.compose(w.editor, "", text)
        compare(w.draft, text)
        verify(w.dirty)
    }

    function test_discard_is_local() {
        other = open()
        other.choose(42)
        const branch = other.history.state
        const title = book.title(1)
        type(win, "Marina")
        win.choose(10)
        verify(win.inputBlocked)
        verify(!other.inputBlocked)
        verify(look.apply("controls-variant=expressive\nbackground=#99776655\naccent=#bb99cc\n"))
        verify(win.confirmation.expressive)
        compare(win.color.a, 1)
        keyClick(Qt.Key_Escape)
        tryVerify(() => !win.inputBlocked)
        compare(win.discarded, 0)
        compare(win.draft, "Marina")
        verify(win.editor.activeFocus)
        win.choose(10)
        const discard = findChild(win.confirmation, "button:discard")
        verify(AccessibleProbe.press(discard))
        AccessibleProbe.press(discard)
        tryVerify(() => !win.inputBlocked)
        compare(win.discarded, 1)
        compare(win.selectedKey, 10)
        compare(book.title(1), title)
        compare(other.selectedKey, 42)
        compare(other.history.state, branch)
        win.history.back()
        compare(win.selectedKey, 1)
        compare(win.draft, title)
        verify(win.history.canGoForward)
    }

    function test_empty_failure_retry_and_delayed_load() {
        book.finish(book.refresh(0), true)
        compare(book.state, Notebook.Empty)
        const older = book.refresh(2)
        compare(book.state, Notebook.Loading)
        const newer = book.refresh(513)
        book.finish(newer, false)
        compare(book.state, Notebook.Error)
        const retry = findChild(win.contentItem, "retry")
        tryVerify(() => retry.activeFocus)
        keyClick(Qt.Key_Return)
        compare(book.state, Notebook.Loading)
        book.finish(book.pendingLoad, true)
        compare(book.count, 513)
        book.finish(older, true)
        compare(book.state, Notebook.Ready)
        compare(book.count, 513)
    }

    function test_scroll_reorder_filter_and_overflow() {
        const list = findChild(win.contentItem, "entries")
        compare(list.count, 10000)
        list.positionViewAtIndex(8011, ListView.Center)
        tryVerify(() => list.itemAtIndex(8011) !== null)
        const entry = list.itemAtIndex(8011)
        compare(entry.noteKey, 8012)
        compare(findChild(entry, "entryTitle").text, book.title(8012))
        mouseClick(entry)
        compare(win.selectedKey, 8012)
        win.query = "Porto"
        tryCompare(list, "count", 1000)
        win.projection.reversed = true
        tryCompare(list, "currentIndex", win.projection.rowForKey(8012))
        compare(win.projection.keyAt(list.currentIndex), 8012)
        win.query = "no matching entries"
        tryCompare(list, "count", 0)
        compare(win.selectedKey, 8012)
        win.query = ""
        tryCompare(list, "count", 10000)
        compare(win.editor.text, book.title(8012))
        verify(!win.strip.focusCommand("save"))
        win.width = 352
        tryVerify(() => win.strip.overflow)
        keyClick(Qt.Key_S, Qt.ControlModifier)
        compare(win.request, 0)
        type(win, "Marina")
        win.submit()
        verify(win.saving)
        verify(!win.strip.locate("reload").enabled)
        const pending = book.pendingLoad
        keyClick(Qt.Key_R, Qt.ControlModifier)
        compare(book.pendingLoad, pending)
        win.strip.openOverflow()
        const entries = win.menu.panels[0].visibleEntries
        const refresh = entries.find(e => e.commandId === "reload")
        verify(!!refresh)
        verify(!refresh.enabled)
        refresh.action()
        compare(book.pendingLoad, pending)
        keyClick(Qt.Key_Escape)
        tryVerify(() => !win.inputBlocked)
        book.finish(win.request, true)
        verify(win.strip.locate("reload").enabled)
    }

    function test_store_while_composing() {
        other = open()
        type(other, "Laguna")
        other.submit()
        win.requestActivate()
        tryCompare(win, "active", true)
        win.editor.forceActiveFocus()
        const previous = win.draft
        AccessibleProbe.compose(win.editor, "wa")
        verify(win.editor.inputMethodComposing)
        book.finish(other.request, true)
        compare(win.draft, previous)
        verify(win.editor.inputMethodComposing)
        AccessibleProbe.compose(win.editor, "")
        tryCompare(win, "draft", "Laguna")
        verify(win.editor.activeFocus)
    }

    function test_other_window_saves_under_overflow_data() {
        return [{ tag: "clean", dirty: false }, { tag: "draft", dirty: true }]
    }
    function test_other_window_saves_under_overflow(row) {
        other = open()
        type(other, "Laguna")
        other.submit()
        win.requestActivate()
        tryCompare(win, "active", true)
        win.width = 352
        tryVerify(() => win.strip.overflow)
        if (row.dirty)
            type(win, "Porto")
        const revision = win.revision
        win.strip.openOverflow()
        verify(win.inputBlocked)
        book.finish(other.request, true)
        verify(win.inputBlocked)
        keyClick(Qt.Key_Escape)
        tryVerify(() => !win.inputBlocked)
        compare(win.draft, row.dirty ? "Porto" : "Laguna")
        compare(win.revision, row.dirty ? revision : book.revision(win.selectedKey))
        compare(win.dirty, row.dirty)
    }

    function test_failed_save_and_stale_draft_data() {
        return [{tag: "restore", manual: false}, {tag: "edit back", manual: true}]
    }

    function test_failed_save_and_stale_draft(row) {
        other = open()
        type(win, "Laguna")
        keyClick(Qt.Key_S, Qt.ControlModifier)
        const ticket = win.request
        verify(ticket > 0)
        win.submit()
        compare(win.request, ticket)
        book.finish(ticket, false)
        verify(win.failed)
        compare(win.editor.text, "Laguna")
        verify(win.editor.activeFocus)
        win.submit()
        const retry = win.request
        verify(retry > ticket)
        book.finish(retry, true)
        book.finish(retry, true)
        compare(book.writes, 1)
        for (const w of [win, other]) {
            compare(w.draft, "Laguna")
            compare(w.revision, 1)
        }
        type(win, "Porto")
        win.submit()
        type(other, "Kyōto")
        other.submit()
        book.finish(win.request, true)
        book.finish(other.request, true)
        compare(book.writes, 2)
        compare(book.title(1), "Porto")
        verify(other.conflict)
        compare(other.draft, "Kyōto")
        compare(other.latest, "Porto")
        verify(!other.canSave)
        if (row.manual) {
            other.editor.selectAll()
            AccessibleProbe.compose(other.editor, "", "Laguna")
            tryCompare(other, "conflict", false, 500)
            compare(other.draft, "Porto")
            compare(other.revision, book.revision(1))
            verify(!other.dirty)
            return
        }
        const restore = findChild(other.contentItem, "restore")
        tryVerify(() => restore.visible && restore.enabled)
        waitForRendering(restore)
        mouseClick(restore)
        verify(other.inputBlocked)
        const discard = findChild(other.confirmation, "button:discard")
        waitForRendering(discard)
        mouseClick(discard)
        tryVerify(() => !other.inputBlocked)
        compare(other.draft, "Porto")
        compare(book.writes, 2)
    }

    function test_hidden_peer_data() {
        return [{tag: "clean", dirty: false}, {tag: "draft", dirty: true}]
    }

    function test_hidden_peer(data) {
        other = open()
        const previous = other.committed
        type(win, "After the restart")
        win.submit()
        if (data.dirty)
            type(other, "Local")
        win.hide()
        other.hide()
        book.finish(win.request, true)
        win.show()
        other.show()
        if (data.dirty) {
            compare(other.draft, "Local")
            compare(other.committed, previous)
            other.draft = previous
        }
        tryCompare(other, "committed", "After the restart", 800)
        compare(other.draft, win.draft)
        compare(other.revision, win.revision)
        verify(!other.dirty)
    }

    function test_display_loss_during_discard() {
        type(win, "Discard this draft")
        win.choose(2)
        verify(win.inputBlocked)
        win.confirmation.close("discard")
        win.hide()
        tryVerify(() => !win.inputBlocked)
        win.show()
        tryCompare(win, "selectedKey", 2, 800)
        compare(win.discarded, 1)
        win.hide()
        win.show()
        wait(10)
        compare(win.discarded, 1)
    }

    function test_rejected_close_before_display_loss() {
        other = open()
        type(win, "Draft")
        let retired = 0
        win.retire.connect(() => ++retired)
        win.close()
        verify(win.inputBlocked)
        win.hide()
        wait(10)
        compare(retired, 0)
        win.show()
        win.requestActivate()
        tryCompare(win, "active", true)
        compare(win.draft, "Draft")
        verify(win.inputBlocked)
        keyClick(Qt.Key_Escape)
        tryVerify(() => !win.inputBlocked)
        win.draft = win.committed
        win.close()
        compare(retired, 1)
    }

    function test_recreate_surface_during_save_data() {
        return test_close_with_pending_write_data()
    }

    function test_recreate_surface_during_save(data) {
        const before = win.committed
        type(win, "Still here")
        win.submit()
        const ticket = win.request
        win.hide()
        compare(win.request, ticket)
        book.finish(ticket, data.success)
        win.show()
        tryVerify(() => win.visible)
        verify(!win.saving)
        compare(win.draft, "Still here")
        compare(win.failed, !data.success)
        compare(win.committed, data.success ? "Still here" : before)
    }

    function test_close_with_pending_write_data() {
        return [{tag: "success", success: true}, {tag: "failure", success: false}]
    }
    function test_close_with_pending_write(data) {
        const before = win.committed
        type(win, "Vela")
        win.submit()
        const ticket = win.request
        win.close()
        verify(!win.visible)
        other = open()
        other.choose(44)
        type(other, "Unrelated")
        book.finish(ticket, data.success)
        compare(book.title(1), data.success ? "Vela" : before)
        compare(book.writes, data.success ? 1 : 0)
        compare(other.draft, "Unrelated")
        verify(other.editor.activeFocus)
        verify(!other.failed)
        verify(!other.conflict)
    }
}
