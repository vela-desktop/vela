// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// StandardKey.Back / Forward and mouse side buttons share the window's
// routing state through NavigationShortcuts.qml.

#include "navigationbuttons.h"

#include <QCoreApplication>
#include <QEnterEvent>
#include <QKeyEvent>
#include <QDragLeaveEvent>
#include <QMetaObject>
#include <QMouseEvent>
#include <QSinglePointEvent>

namespace {

vela::navigation::Buttons* g_instance = nullptr;

bool resumesHover(QObject* watched, QEvent* event)
{
    switch (event->type()) {
    case QEvent::Enter: {
        // Wayland can send only wl_pointer.enter when the mouse crosses
        // into a window. An item gaining hover during a touch is different.
        const auto* enter = dynamic_cast<const QEnterEvent*>(event);
        return enter && enter->spontaneous() && qobject_cast<QWindow*>(watched)
            && (enter->deviceType() == QInputDevice::DeviceType::Mouse
                || enter->deviceType() == QInputDevice::DeviceType::TouchPad);
    }
    case QEvent::MouseMove: {
        // Qt Quick also delivers MouseMove as a single-point event during
        // a touch sequence. Only an actual mouse event has a source().
        const auto* mouse = dynamic_cast<const QMouseEvent*>(event);
        return mouse && mouse->source() == Qt::MouseEventNotSynthesized;
    }
    case QEvent::TabletMove: {
        const auto* point = dynamic_cast<const QSinglePointEvent*>(event);
        return point && !point->buttons();
    }
    default: return false;
    }
}

} // namespace

namespace vela::navigation {

void Route::enter(QObject* owner)
{
    if (!owner || overlay() == owner) {
        return;
    }
    if (!m_overlays.removeOne(owner)) {
        connect(owner, &QObject::destroyed, this, &Route::leave);
    }
    m_overlays.append(owner);
    m_recorder.clear();
    // An external drop can target a DropArea through an ordinary
    // MouseArea. Cancel its grab and highlight before the modal opens.
    if (m_drag) {
        m_drag = false;
        if (auto* window = qobject_cast<QWindow*>(parent())) {
            QDragLeaveEvent cancelled;
            QCoreApplication::sendEvent(window, &cancelled);
        }
    }
    invalidate();
    emit changed();
}

void Route::setRecorder(QObject* owner, QObject* field)
{
    if (owner && overlay() == owner) {
        m_recorder = field;
    }
}

bool Route::acceptsDrag(QEvent* event)
{
    if (event->type() == QEvent::DragEnter) {
        m_drag = !overlay();
    }
    const bool accepted = m_drag && !overlay();
    if (event->type() == QEvent::DragLeave || event->type() == QEvent::Drop) {
        m_drag = false;
    }
    return accepted || event->type() == QEvent::DragLeave;
}

void Route::leave(QObject* owner)
{
    if (overlay() == owner) {
        m_recorder.clear();
    }
    if (m_overlays.removeOne(owner)) {
        disconnect(owner, &QObject::destroyed, this, &Route::leave);
        invalidate();
        emit changed();
    }
}

void Route::registerHandler(QObject* owner)
{
    if (owner == m_handler) {
        return;
    }
    if (m_handler) {
        disconnect(m_handler, &QObject::destroyed, this, &Route::unregisterHandler);
    }
    m_handler = owner;
    if (owner) {
        connect(owner, &QObject::destroyed, this, &Route::unregisterHandler);
    }
    invalidate();
    emit changed();
}

void Route::unregisterHandler(QObject* owner)
{
    if (owner == m_handler) {
        registerHandler(nullptr);
    }
}

static Route* existingRoute(QWindow* window)
{
    return window->findChild<Route*>(QString(), Qt::FindDirectChildrenOnly);
}

Route* Buttons::forWindow(QWindow* window)
{
    if (!window) {
        return nullptr;
    }
    auto* route = existingRoute(window);
    return route ? route : new Route(window);
}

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

void Buttons::setHoverAllowed(bool allowed)
{
    if (m_hoverAllowed != allowed) {
        m_hoverAllowed = allowed;
        emit hoverAllowedChanged();
    }
}

void Buttons::setCompositorHover(bool allowed)
{
    m_compositorHover = true;
    setHoverAllowed(allowed);
}

bool Buttons::eventFilter(QObject* watched, QEvent* event)
{
    const QEvent::Type type = event->type();
    // Without the Vela pointer hint, suppress synthetic mouse movement
    // from a finger and wait for a mouse or pen to hover again.
    if (!m_compositorHover) {
        if (type == QEvent::TouchBegin || type == QEvent::TabletPress) {
            setHoverAllowed(false);
        } else if (!m_hoverAllowed && resumesHover(watched, event)) {
            setHoverAllowed(true);
        }
    }
    if (type == QEvent::DragEnter || type == QEvent::DragMove || type == QEvent::DragLeave || type == QEvent::Drop) {
        auto* window = qobject_cast<QWindow*>(watched);
        auto* route = window ? existingRoute(window) : nullptr;
        if (route && !route->acceptsDrag(event)) {
            event->ignore();
            return true;
        }
        return false;
    }
    if (type == QEvent::KeyPress || type == QEvent::ShortcutOverride) {
        const auto* key = static_cast<QKeyEvent*>(event);
        // Qt Quick can advance tab focus in the child before a parent
        // Keys handler runs. An open overlay owns the entire focus chain.
        if (key->key() != Qt::Key_Tab && key->key() != Qt::Key_Backtab) {
            return false;
        }
        auto* window = qobject_cast<QWindow*>(watched);
        auto* route = window ? existingRoute(window) : nullptr;
        if (route && route->overlay()) {
            // Reserve the combination on ShortcutOverride. Only the
            // focused recorder may receive Tab as part of a shortcut.
            if (type == QEvent::KeyPress && route->recording(window->focusObject())) {
                return false;
            }
            event->accept();
            if (type == QEvent::KeyPress
                && !(key->modifiers() & (Qt::AltModifier | Qt::ControlModifier | Qt::MetaModifier))) {
                emit route->tabRequested(key->key() == Qt::Key_Tab && !key->modifiers().testFlag(Qt::ShiftModifier));
            }
            return true;
        }
        return false;
    }
    if (type == QEvent::Hide || type == QEvent::WindowDeactivate) {
        if (auto* window = qobject_cast<QWindow*>(watched)) {
            if (auto* route = existingRoute(window)) {
                route->invalidate();
            }
            if (watched == m_waiting.window) {
                m_waiting = {};
            }
        }
        return false;
    }
    if (type == QEvent::WindowActivate && watched == m_waiting.window) {
        if (m_since.elapsed() < 1000) {
            dispatch(m_waiting);
        }
        m_waiting = {};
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
    const auto* point = dynamic_cast<const QSinglePointEvent*>(event);
    if (!point) {
        return false;
    }
    const Qt::MouseButton button = point->button();
    if (button != Qt::BackButton && button != Qt::ForwardButton) {
        return false;
    }
    auto* route = existingRoute(window);
    if (type == QEvent::MouseButtonPress) {
        m_waiting = {};
    }
    if (route && route->overlay()) {
        return true;
    }
    if (m_registeredOnly && (!route || !route->handler())) {
        return false;
    }
    if (type == QEvent::MouseButtonPress) {
        const Press press { window, route, route ? route->generation() : 0, button };
        if (window->isActive()) {
            dispatch(press);
        } else {
            // The press itself can activate the window. Keep the original
            // scope, including the tab, across that activation.
            m_waiting = press;
            m_since.start();
        }
    }
    return true;
}

void Buttons::dispatch(const Press& press)
{
    QMetaObject::invokeMethod(
        this,
        [this, press] {
            auto* target = press.window.data();
            if (!target || existingRoute(target) != press.route) {
                return;
            }
            if (press.route
                && (press.route->generation() != press.generation || press.route->overlay() || !target->isActive()
                    || !target->isVisible())) {
                return;
            }
            if (m_registeredOnly && (!press.route || !press.route->handler())) {
                return;
            }
            if (press.button == Qt::BackButton) {
                emit backRequested(target);
            } else {
                emit forwardRequested(target);
            }
        },
        Qt::QueuedConnection);
}

} // namespace vela::navigation

#include "moc_navigationbuttons.cpp"
