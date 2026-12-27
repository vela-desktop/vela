// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "wheelscroller.h"

#include <QGuiApplication>
#include <QLibraryInfo>
#include <QMetaEnum>
#include <QQmlInfo>
#include <QStyleHints>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <utility>

namespace {

// A line of the wheel, as Qt Quick's: three, a notch, are 72 pixels. Settings
// > Mouse is in the event already: the compositor multiplies it.
constexpr qreal lineHeight = 24;
constexpr qreal notch = 120;
// The shortest movement a Flickable's timeline takes: over by the next frame.
constexpr int shortest = 10;
// Less than this is no movement.
constexpr qreal still = 0.5;

struct Bounds {
    qreal first;
    qreal last;
};

Bounds bounds(const QQuickItem& view, Qt::Orientation axis)
{
    const bool vertical = axis == Qt::Vertical;
    const auto number = [&view](const char* name) { return view.property(name).toReal(); };
    const qreal origin = number(vertical ? "originY" : "originX");
    const qreal first = origin - number(vertical ? "topMargin" : "leftMargin");
    return { first,
        std::max(first,
            origin + number(vertical ? "contentHeight" : "contentWidth")
                + number(vertical ? "bottomMargin" : "rightMargin") - (vertical ? view.height() : view.width())) };
}

} // namespace

WheelScroller::WheelScroller(QObject* parent)
    : QObject(parent)
{
}

WheelScroller::~WheelScroller()
{
    // Restoring properties can deliver another wheel event. A surviving
    // view must handle it without borrowing our temporary parameters.
    if (m_area) {
        m_area->removeEventFilter(this);
    }
    if (m_flickable) {
        m_flickable->removeEventFilter(this);
        disconnect(m_flickable, nullptr, this, nullptr);
    }
    release();
}

void WheelScroller::setFlickable(QQuickItem* flickable)
{
    if (m_flickable == flickable) {
        return;
    }
    const QPointer<QQuickItem> next(flickable);
    if (!release()) {
        return;
    }
    if (m_flickable) {
        disconnect(m_flickable, nullptr, this, nullptr);
        if (m_flickable != m_area) {
            m_flickable->removeEventFilter(this);
        }
    }
    m_flickable = next;
    if (next && !next->inherits("QQuickFlickable")) {
        qmlWarning(this) << "WheelScroll needs a Flickable";
        m_flickable = nullptr;
    }
    if (m_flickable) {
        m_flickable->installEventFilter(this);
        // Its QML interface: QQuickFlickable is private C++.
        connect(m_flickable, SIGNAL(movementEnded()), this, SLOT(movementEnded()));
        connect(m_flickable, SIGNAL(draggingChanged()), this, SLOT(release()));
        if (m_flickable->inherits("QQuickListView")) {
            connect(m_flickable, SIGNAL(contentXChanged()), this, SLOT(positionChanged()));
            connect(m_flickable, SIGNAL(contentYChanged()), this, SLOT(positionChanged()));
            // A new model or viewport supersedes the pending edge. Changes
            // to origin and content size alone are normal during a flick.
            for (const char* signal : { SIGNAL(modelChanged()), SIGNAL(countChanged()), SIGNAL(orientationChanged()),
                     SIGNAL(effectiveLayoutDirectionChanged()), SIGNAL(verticalLayoutDirectionChanged()),
                     SIGNAL(spacingChanged()), SIGNAL(widthChanged()), SIGNAL(heightChanged()),
                     SIGNAL(topMarginChanged()), SIGNAL(bottomMarginChanged()), SIGNAL(leftMarginChanged()),
                     SIGNAL(rightMarginChanged()) }) {
                connect(m_flickable, signal, this, SLOT(forgetEdge()));
            }
        }
    }
    emit flickableChanged();
}

void WheelScroller::setArea(QQuickItem* area)
{
    if (m_area == area) {
        return;
    }
    if (m_area && m_area != m_flickable) {
        m_area->removeEventFilter(this);
    }
    m_area = area;
    if (m_area) {
        m_area->installEventFilter(this);
    }
    emit areaChanged();
}

void WheelScroller::componentComplete()
{
    if (!m_flickable) {
        setFlickable(qobject_cast<QQuickItem*>(parent()));
    }
}

bool WheelScroller::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() != QEvent::Wheel || !m_flickable) {
        return false;
    }
    const auto& wheel = *static_cast<QWheelEvent*>(event);
    if (m_zooms && wheel.modifiers().testFlag(Qt::ControlModifier)) {
        return false;
    }
    const QPointer<QObject> receiver(watched);
    const bool fromArea = watched != m_flickable;
    if (!handle(wheel, fromArea) && receiver) {
#if QT_VERSION < QT_VERSION_CHECK(6, 8, 0)
        // Qt 6.7 Flickable accepts a notch even at a hard limit. Skip
        // its handler and let Qt Quick offer the wheel to the parent.
        if (!fromArea && wheel.source() == Qt::MouseEventNotSynthesized && !wheel.angleDelta().isNull()
            && QLibraryInfo::version() < QVersionNumber(6, 8)) {
            event->ignore();
            return true;
        }
#endif
        return false;
    }
    event->accept();
    return true;
}

// False leaves the event to the view, then to what is around it.
bool WheelScroller::handle(const QWheelEvent& event, bool fromArea)
{
    const quint64 input = ++m_input;
    // A handler of movingChanged or movementEnded can start a new burst
    // before we have restored the view's original flick parameters.
    if (m_launched && !m_flickable->property("moving").toBool()) {
        m_edge.reset();
        clearGoals();
    }
    // A touchpad, or a trackpoint's button held, says how many pixels.
    const bool wheel = event.source() == Qt::MouseEventNotSynthesized;
    const bool interactive = m_flickable->property("interactive").toBool();
    if (!wheel && event.phase() != Qt::NoScrollPhase && interactive && !m_strip && !fromArea) {
        // Restore the view's own flick parameters before handing touchpad
        // momentum back to QQuickFlickable.
        release();
        return false; // the Flickable follows the fingers, and glides after them
    }
    const qreal line = lineHeight * std::max(1, QGuiApplication::styleHints()->wheelScrollLines());
    QPointF distance = wheel ? -QPointF(event.angleDelta()) / notch * line : -QPointF(event.pixelDelta());
    const Motion motion = wheel                                          ? Motion::Animated
        : interactive && event.phase() == Qt::NoScrollPhase && !fromArea ? Motion::Short
                                                                         : Motion::Set;

    const QPointer<WheelScroller> self(this);
    const QPointer<QQuickItem> view = m_flickable;
    const auto current = [&] { return self && view && input == m_input && view == m_flickable; };
    if (m_strip) {
        const Step x = plan(Qt::Horizontal, distance.x() != 0 ? distance.x() : distance.y(), motion, wheel);
        if (x.delta != 0) {
            glide(x.delta, 0, motion == Motion::Animated ? m_duration : 0);
        }
        return x.handled;
    }
    if (m_ownSideways) {
        if (distance.x() == 0 && event.modifiers().testFlag(Qt::ShiftModifier)) {
            distance = distance.transposed();
        }
        const bool aside = distance.x() != 0;
        if (aside) {
            emit sideways(distance.x());
            if (!current()) {
                return true;
            }
        }
        const Step y = plan(Qt::Vertical, distance.y(), motion, wheel);
        if (y.delta != 0) {
            glide(0, y.delta, motion == Motion::Animated ? m_duration : 0);
        }
        return y.handled || aside;
    }
    const Step x = plan(Qt::Horizontal, distance.x(), motion, wheel);
    if (!current()) {
        return true;
    }
    const Step y = plan(Qt::Vertical, distance.y(), motion, wheel);
    if (x.delta != 0 || y.delta != 0) {
        glide(x.delta, y.delta, motion == Motion::Animated ? m_duration : 0);
    }
    return x.handled || y.handled;
}

bool WheelScroller::canScroll(Qt::Orientation orientation) const
{
    const bool vertical = orientation == Qt::Vertical;
    const QMetaObject* meta = m_flickable->metaObject();
    const auto enumValue = [meta](const char* enumName, const char* key, int fallback) {
        const int idx = meta->indexOfEnumerator(enumName);
        if (idx < 0) {
            return fallback;
        }
        const int value = meta->enumerator(idx).keyToValue(key);
        return value >= 0 ? value : fallback;
    };
    const int dir = m_flickable->property("flickableDirection").toInt();
    const int horizontalFlick = enumValue("FlickableDirection", "HorizontalFlick", 1);
    const int verticalFlick = enumValue("FlickableDirection", "VerticalFlick", 2);
    const int bothFlick = enumValue("FlickableDirection", "HorizontalAndVerticalFlick", 3);
    const int autoFlick = enumValue("FlickableDirection", "AutoFlickDirection", 0);
    const int autoFlickIfNeeded = enumValue("FlickableDirection", "AutoFlickIfNeeded", 0xc);
    if (vertical && dir == horizontalFlick) {
        return false;
    }
    if (!vertical && dir == verticalFlick) {
        return false;
    }
    if (dir == bothFlick) {
        return true;
    }
    if (m_flickable->inherits("QQuickListView")) {
        const int listOrientation = m_flickable->property("orientation").toInt();
        return vertical ? (listOrientation == Qt::Vertical) : (listOrientation == Qt::Horizontal);
    }
    if (m_flickable->inherits("QQuickGridView")) {
        const int flow = m_flickable->property("flow").toInt();
        const int leftToRight = enumValue("Flow", "FlowLeftToRight", 0);
        const int topToBottom = enumValue("Flow", "FlowTopToBottom", 2);
        return vertical ? (flow == leftToRight) : (flow == topToBottom);
    }
    if (dir == autoFlick || dir == autoFlickIfNeeded) {
        const qreal content = m_flickable->property(vertical ? "contentHeight" : "contentWidth").toReal()
            + m_flickable->property(vertical ? "topMargin" : "leftMargin").toReal()
            + m_flickable->property(vertical ? "bottomMargin" : "rightMargin").toReal();
        const qreal extent = vertical ? m_flickable->height() : m_flickable->width();
        return content - extent >= still;
    }
    return true;
}

WheelScroller::Step WheelScroller::plan(Qt::Orientation orientation, qreal distance, Motion motion, bool wheel)
{
    if (distance == 0 || !canScroll(orientation)) {
        return {};
    }
    const bool vertical = orientation == Qt::Vertical;
    const char* const contentPosition = vertical ? "contentY" : "contentX";
    const qreal position = m_flickable->property(contentPosition).toReal();
    const bool listAxis = m_edge && m_edge->axis == orientation;
    // A diagonal event plans both axes. Preserve the list's request
    // while planning the other axis, including its untravelled distance.
    const auto previous = listAxis ? std::exchange(m_edge, std::nullopt) : std::nullopt;
    if (motion == Motion::Set && (m_own || m_goalX || m_goalY)) {
        // Cancel an in-flight wheel glide before applying direct touchpad
        // deltas so the old goal neither teleports nor fights the fingers.
        m_edge.reset();
        const QPointer<WheelScroller> self(this);
        const QPointer<QQuickItem> view = m_flickable;
        const quint64 input = m_input;
        QMetaObject::invokeMethod(view, "cancelFlick");
        if (!self || !view || view != m_flickable || input != m_input || !release()
            || view->property(contentPosition).toReal() != position || !canScroll(orientation)) {
            return { true, 0 };
        }
    }
    // A movementEnded handler may have resized the view or its contents.
    const auto [first, last] = bounds(*m_flickable, orientation);
    if (last - first < still) {
        return {};
    }

    qreal& remainder = vertical ? m_remainderY : m_remainderX;
    if (wheel) {
        if (remainder * distance < 0) {
            remainder = 0;
        }
        distance += remainder;
    } else {
        remainder = 0;
    }

    std::optional<qreal>& goal = vertical ? m_goalY : m_goalX;
    // The other way: at once, from where it is.
    const qreal pending = wheel && goal && previous ? previous->request : goal.value_or(position);
    const bool onward = (pending - position) * distance > 0;
    const qreal target = (onward ? pending : position) + distance;
    const qreal to = std::clamp(target, first, last);
    if (std::abs(to - position) < still) {
        if (wheel && previous && onward && to != target) {
            m_edge = ListEdge { orientation, to, target };
        }
        if (wheel && std::abs(distance) < still
            && ((distance > 0 && position < last - still) || (distance < 0 && position > first + still))) {
            remainder = distance;
            return { true, 0 };
        }
        remainder = 0;
        return { onward, 0 }; // at the end: what is around it scrolls, once it stops
    }
    remainder = 0;
    if (motion == Motion::Set) {
        m_flickable->setProperty(contentPosition, to);
        return { true, 0 };
    }
    goal = to;
    if (wheel && target != to && m_flickable->inherits("QQuickListView")
        && m_flickable->property("orientation").toInt() == orientation) {
        m_edge = ListEdge { orientation, to, target };
    }
    // Flickable rounds its destination to a whole pixel and adjusts its
    // deceleration accordingly. Start with that same distance, or from a
    // fractional position the adjustment can cut a short flick by 1 ms.
    // Keep the unrounded goal above for the next high-resolution tick.
    return { true, std::round(to) - position };
}

// The view's own flick, with the speed and the deceleration that end after
// `duration` and `distance`: the view knows it is moving (its scroll bar
// shows, a list corrects its end, a press stops it).
void WheelScroller::glide(qreal dx, qreal dy, int duration)
{
    // Qt's timeline truncates to milliseconds. Leave a microsecond of
    // headroom for rounding in the velocity and deceleration calculation.
    const qreal seconds = (std::max(duration, shortest) + 0.001) / 1000.0;
    const qreal major = std::max(std::abs(dx), std::abs(dy));
    const qreal deceleration = 2 * major / (seconds * seconds);
    const qreal vx = dx == 0 ? 0 : -std::copysign(std::sqrt(2 * deceleration * std::abs(dx)), dx);
    const qreal vy = dy == 0 ? 0 : -std::copysign(std::sqrt(2 * deceleration * std::abs(dy)), dy);
    const qreal peak = std::max(std::abs(vx), std::abs(vy));
    if (!m_own) {
        m_own = Flick { m_flickable->property("flickDeceleration"), m_flickable->property("maximumFlickVelocity") };
    }
    if (applyFlick({ deceleration, peak + 1 })) {
        m_launched = true;
        QMetaObject::invokeMethod(m_flickable, "flick", Q_ARG(qreal, vx), Q_ARG(qreal, vy));
    }
}

// Either setter can run QML that redirects the wheel or starts another
// movement. Only the latest assignment may write the next value.
bool WheelScroller::applyFlick(Flick parameters)
{
    const quint64 revision = ++m_revision;
    const QPointer<WheelScroller> self(this);
    const QPointer<QQuickItem> view = m_flickable;
    const auto current = [&] { return self && view && revision == m_revision && view == m_flickable; };
    view->setProperty("flickDeceleration", parameters.deceleration);
    if (!current()) {
        return false;
    }
    view->setProperty("maximumFlickVelocity", parameters.maximumVelocity);
    return current();
}

// A position set by the application after the flick takes precedence,
// even if its handler runs before ours.
void WheelScroller::positionChanged()
{
    if (m_edge && m_flickable && !m_flickable->property("moving").toBool()) {
        m_edge.reset();
    }
}

// On a list of uneven rows Qt may correct a flick as it goes but still
// stop inside the last row. Finish only a wheel movement that reached its
// old limit, and only as far as the user actually scrolled.
void WheelScroller::movementEnded()
{
    // A handler connected before us may already have started a new flick.
    if (m_flickable && m_flickable->property("moving").toBool()) {
        return;
    }
    if (!m_edge || !m_flickable) {
        release();
        return;
    }
    const auto view = m_flickable;
    const bool vertical = m_edge->axis == Qt::Vertical;
    const char* const name = vertical ? "contentY" : "contentX";
    const qreal pos = view->property(name).toReal();
    if (!restoreFlick() || !m_edge || !view) {
        return;
    }
    const ListEdge edge = *std::exchange(m_edge, std::nullopt);
    if (view->property(name).toReal() != pos || view->property("moving").toBool() || view->property("snapMode").toInt()
        || view->property("highlightRangeMode").toInt()) {
        return;
    }
    const auto [first, last] = bounds(*view, edge.axis);
    const qreal goal = std::clamp(std::round(edge.request), first, last);
    const qreal gap = std::abs(goal - pos);
    const bool reached =
        edge.request > edge.estimate ? pos >= std::round(edge.estimate) : pos <= std::round(edge.estimate);
    if (reached && gap >= still && gap < (vertical ? view->height() : view->width())) {
        view->setProperty(name, goal);
    }
}

// The view stopped, or a finger or the mouse took it.
bool WheelScroller::release()
{
    m_edge.reset();
    return restoreFlick();
}

void WheelScroller::clearGoals()
{
    m_launched = false;
    m_goalX.reset();
    m_goalY.reset();
    m_remainderX = 0;
    m_remainderY = 0;
}

bool WheelScroller::restoreFlick()
{
    clearGoals();
    if (m_own && m_flickable && !applyFlick(*m_own)) {
        return false;
    }
    m_own.reset();
    return true;
}
