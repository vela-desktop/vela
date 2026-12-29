// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The mouse's side buttons in Vela's apps: Back and Forward on any window
// become queued backRequested/forwardRequested signals, whatever has the
// focus. NavigationShortcuts (Vela.Controls) pairs them with the keyboard's
// StandardKey.Back and StandardKey.Forward shortcuts.
//
// What follows from that:
// - only a window with a NavigationShortcuts reacts: the buttons are no
//   longer Qt::Key_Back and Qt::Key_Forward key presses, so a Keys handler
//   or a Shortcut of its own never sees them;
// - every app that calls vela::controls::install() (the shell, Settings,
//   Files, the polkit dialog) swallows them on all its windows, whether or
//   not one reacts; the lock screen, which doesn't, lets them through;
// - a modal Popup doesn't block them, as it blocks a Shortcut: none of the
//   windows that react opens one today.

#include "navigationbuttons.h"

#include <QCoreApplication>
#include <QMetaObject>
#include <QMouseEvent>

namespace {

vela::navigation::Buttons* g_instance = nullptr;

} // namespace

namespace vela::navigation {

Buttons::Buttons(QObject* parent)
    : QObject(parent)
{
    if (auto* app = QCoreApplication::instance()) {
        app->installEventFilter(this);
    }
}

Buttons::~Buttons()
{
    if (g_instance == this) {
        g_instance = nullptr;
    }
}

Buttons* Buttons::instance()
{
    if (!g_instance) {
        g_instance = new Buttons(QCoreApplication::instance());
    }
    return g_instance;
}

bool Buttons::eventFilter(QObject* watched, QEvent* event)
{
    const QEvent::Type type = event->type();
    // Pressed on a window that wasn't active: the press activates it (any
    // button does), and the navigation command waits for activation.
    if (type == QEvent::WindowActivate && watched == m_waiting) {
        if (m_since.elapsed() < 1000) {
            dispatch(m_waiting, m_waitingButton);
        }
        m_waiting.clear();
        m_waitingButton = Qt::NoButton;
        return false;
    }
    if (type != QEvent::MouseButtonPress && type != QEvent::MouseButtonRelease && type != QEvent::MouseButtonDblClick) {
        return false;
    }
    // At the window, before its items: they never see the side button.
    auto* window = qobject_cast<QWindow*>(watched);
    if (!window) {
        return false;
    }
    const Qt::MouseButton button = static_cast<QMouseEvent*>(event)->button();
    if (button != Qt::BackButton && button != Qt::ForwardButton) {
        return false;
    }
    if (type == QEvent::MouseButtonPress) {
        if (window->isActive()) {
            m_waiting.clear();
            m_waitingButton = Qt::NoButton;
            dispatch(window, button);
        } else {
            m_waiting = window;
            m_waitingButton = button;
            m_since.start();
        }
    }
    return true;
}

void Buttons::dispatch(QWindow* window, Qt::MouseButton button)
{
    // Queued: never re-enter inside the mouse event being delivered now. The
    // context (this) drops the call if the dispatcher goes away first.
    QMetaObject::invokeMethod(
        this,
        [this, target = QPointer<QWindow>(window), button] {
            if (!target) {
                return;
            }
            if (button == Qt::BackButton) {
                emit backRequested(target);
            } else {
                emit forwardRequested(target);
            }
        },
        Qt::QueuedConnection);
}

} // namespace vela::navigation

#include "moc_navigationbuttons.cpp"
