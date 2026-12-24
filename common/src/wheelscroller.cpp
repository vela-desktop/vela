// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "wheelscroller.h"

#include <QGuiApplication>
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
    if (event->type() != QEvent::Wheel || !m_flickable || !handle(*static_cast<QWheelEvent*>(event))) {
        return QObject::eventFilter(watched, event);
    }
    event->accept();
    return true;
}

// False leaves the event to the view, then to what is around it.
bool WheelScroller::handle(const QWheelEvent& event)
{
    if (m_zooms && event.modifiers().testFlag(Qt::ControlModifier)) {
        return false;
    }
    // A touchpad, or a trackpoint's button held, says how many pixels.
    const bool wheel = event.source() == Qt::MouseEventNotSynthesized;
    const bool interactive = m_flickable->property("interactive").toBool();
    if (!wheel && event.phase() != Qt::NoScrollPhase && interactive && !m_strip) {
        return false; // the Flickable follows the fingers, and glides after them
    }
    const qreal line = lineHeight * std::max(1, QGuiApplication::styleHints()->wheelScrollLines());
    QPointF distance = wheel ? -QPointF(event.angleDelta()) / notch * line : -QPointF(event.pixelDelta());
    const Motion motion = wheel                             ? Motion::Animated
        : interactive && event.phase() == Qt::NoScrollPhase ? Motion::Short
                                                            : Motion::Set;

    if (m_strip) {
        return scroll(Qt::Horizontal, distance.x() != 0 ? distance.x() : distance.y(), motion);
    }
    if (m_ownSideways) {
        if (distance.x() == 0 && event.modifiers().testFlag(Qt::ShiftModifier)) {
            distance = distance.transposed();
        }
        const bool aside = distance.x() != 0;
        if (aside) {
            emit sideways(distance.x());
        }
        return scroll(Qt::Vertical, distance.y(), motion) || aside;
    }
    const bool horizontally = scroll(Qt::Horizontal, distance.x(), motion);
    const bool vertically = scroll(Qt::Vertical, distance.y(), motion);
    return horizontally || vertically;
}

bool WheelScroller::scroll(Qt::Orientation orientation, qreal distance, Motion motion)
{
    const bool vertical = orientation == Qt::Vertical;
    const auto number = [this](const char* name) { return m_flickable->property(name).toReal(); };
    const qreal origin = number(vertical ? "originY" : "originX");
    const qreal first = origin - number(vertical ? "topMargin" : "leftMargin");
    const qreal last = std::max(first,
        origin + number(vertical ? "contentHeight" : "contentWidth") + number(vertical ? "bottomMargin" : "rightMargin")
            - (vertical ? m_flickable->height() : m_flickable->width()));
    if (distance == 0 || last - first < still) {
        return false;
    }

    const char* const contentPosition = vertical ? "contentY" : "contentX";
    const qreal position = number(contentPosition);
    std::optional<qreal>& goal = vertical ? m_goalY : m_goalX;
    // The other way: at once, from where it is.
    const bool onward = goal && (*goal - position) * distance > 0;
    const qreal to = std::clamp((onward ? *goal : position) + distance, first, last);
    if (std::abs(to - position) < still) {
        return onward; // at the end: what is around it scrolls, once it stops
    }
    if (motion == Motion::Set) {
        m_flickable->setProperty(contentPosition, to);
        return true;
    }
    goal = to;
    glide(orientation, to - position, motion == Motion::Animated ? m_duration : 0);
    return true;
}

// The view's own flick, with the speed and the deceleration that end after
// `duration` and `distance`: the view knows it is moving (its scroll bar
// shows, a list corrects its end, a press stops it).
void WheelScroller::glide(Qt::Orientation orientation, qreal distance, int duration)
{
    const qreal seconds = std::max(duration, shortest) / 1000.0;
    const qreal velocity = -2 * distance / seconds;
    if (!m_own) {
        m_own = Flick { m_flickable->property("flickDeceleration"), m_flickable->property("maximumFlickVelocity") };
    }
    m_flickable->setProperty("flickDeceleration", std::abs(velocity) / seconds);
    m_flickable->setProperty("maximumFlickVelocity", std::abs(velocity) + 1);
    const bool vertical = orientation == Qt::Vertical;
    QMetaObject::invokeMethod(
        m_flickable, "flick", Q_ARG(qreal, vertical ? 0 : velocity), Q_ARG(qreal, vertical ? velocity : 0));
}

// The view stopped, or a finger or the mouse took it.
void WheelScroller::release()
{
    m_goalX.reset();
    m_goalY.reset();
    if (m_own && m_flickable) {
        const Flick own = *std::exchange(m_own, std::nullopt);
        m_flickable->setProperty("flickDeceleration", own.deceleration);
        m_flickable->setProperty("maximumFlickVelocity", own.maximumVelocity);
    }
}
