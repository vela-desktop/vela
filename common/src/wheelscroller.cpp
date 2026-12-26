// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "wheelscroller.h"

#include <QGuiApplication>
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

} // namespace

WheelScroller::WheelScroller(QObject* parent)
    : QObject(parent)
{
}

WheelScroller::~WheelScroller()
{
    release();
}

void WheelScroller::setFlickable(QQuickItem* flickable)
{
    if (m_flickable == flickable) {
        return;
    }
    if (m_flickable) {
        release();
        disconnect(m_flickable, nullptr, this, nullptr);
        if (m_flickable != m_area) {
            m_flickable->removeEventFilter(this);
        }
    }
    m_flickable = flickable;
    if (flickable && !flickable->inherits("QQuickFlickable")) {
        qmlWarning(this) << "WheelScroll needs a Flickable";
        m_flickable = nullptr;
    }
    if (m_flickable) {
        m_flickable->installEventFilter(this);
        // Its QML interface: QQuickFlickable is private C++.
        connect(m_flickable, SIGNAL(movementEnded()), this, SLOT(release()));
        connect(m_flickable, SIGNAL(draggingChanged()), this, SLOT(release()));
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
    if (event->type() != QEvent::Wheel || !m_flickable
        || !handle(*static_cast<QWheelEvent*>(event), watched != m_flickable)) {
        return QObject::eventFilter(watched, event);
    }
    event->accept();
    return true;
}

// False leaves the event to the view, then to what is around it.
bool WheelScroller::handle(const QWheelEvent& event, bool fromArea)
{
    if (m_zooms && event.modifiers().testFlag(Qt::ControlModifier)) {
        return false;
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
        }
        const Step y = plan(Qt::Vertical, distance.y(), motion, wheel);
        if (y.delta != 0) {
            glide(0, y.delta, motion == Motion::Animated ? m_duration : 0);
        }
        return y.handled || aside;
    }
    const Step x = plan(Qt::Horizontal, distance.x(), motion, wheel);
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
    const auto number = [this](const char* name) { return m_flickable->property(name).toReal(); };
    const qreal origin = number(vertical ? "originY" : "originX");
    const qreal first = origin - number(vertical ? "topMargin" : "leftMargin");
    const qreal last = std::max(first,
        origin + number(vertical ? "contentHeight" : "contentWidth") + number(vertical ? "bottomMargin" : "rightMargin")
            - (vertical ? m_flickable->height() : m_flickable->width()));
    if (last - first < still) {
        return {};
    }

    const char* const contentPosition = vertical ? "contentY" : "contentX";
    const qreal position = number(contentPosition);
    if (motion == Motion::Set && (m_own || m_goalX || m_goalY)) {
        // Cancel an in-flight wheel glide before applying direct touchpad
        // deltas so the old goal neither teleports nor fights the fingers.
        QMetaObject::invokeMethod(m_flickable, "cancelFlick");
        release();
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
    const bool onward = goal && (*goal - position) * distance > 0;
    const qreal target = (onward ? *goal : position) + distance;
    const qreal to = std::clamp(target, first, last);
    if (std::abs(to - position) < still) {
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
    m_flickable->setProperty("flickDeceleration", deceleration);
    m_flickable->setProperty("maximumFlickVelocity", peak + 1);
    QMetaObject::invokeMethod(m_flickable, "flick", Q_ARG(qreal, vx), Q_ARG(qreal, vy));
}

// The view stopped, or a finger or the mouse took it.
void WheelScroller::release()
{
    m_goalX.reset();
    m_goalY.reset();
    m_remainderX = 0;
    m_remainderY = 0;
    if (m_own && m_flickable) {
        const Flick own = *std::exchange(m_own, std::nullopt);
        m_flickable->setProperty("flickDeceleration", own.deceleration);
        m_flickable->setProperty("maximumFlickVelocity", own.maximumVelocity);
    }
}
