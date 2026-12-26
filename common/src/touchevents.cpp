// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "touchevents.h"

#include <QLineF>
#include <QQuickWindow>
#include <QTouchEvent>

uint TouchEvents::observe(QQuickItem* item, int id, int tolerance)
{
    auto* window = item ? item->window() : nullptr;
    if (window && m_lastWindow != window) {
        // The first press in a window arrives before its filter is
        // installed. Switching windows always breaks a double tap.
        ++m_sequence;
        m_tolerance = 0;
        m_lastWindow = window;
        window->installEventFilter(this);
    }
    if (tolerance > 0) {
        m_point = id;
        m_tolerance = tolerance;
    }
    return m_sequence;
}

bool TouchEvents::eventFilter(QObject* watched, QEvent* event)
{
    switch (event->type()) {
    case QEvent::TouchBegin:
    case QEvent::TouchUpdate:
    case QEvent::TouchEnd: {
        const auto* touch = static_cast<QTouchEvent*>(event);
        // Wayland times wrap at 32 bits. Subtract them as unsigned values,
        // including the time a possible edge gesture waited for a decision.
        m_time = static_cast<uint>(touch->timestamp());
        if (touch->touchPointStates().testFlag(QEventPoint::State::Pressed)) ++m_sequence;
        // Flickable can steal a button's press at Qt's drag distance,
        // even when the user chose a larger tolerance. Keep just the
        // initial jitter out of the list. Never filter a release, a
        // second finger or a return to the origin after a real drag.
        if (watched == m_lastWindow && m_tolerance > 0) {
            if (event->type() == QEvent::TouchUpdate && touch->pointCount() == 1) {
                const auto& point = touch->points().constFirst();
                if (point.id() == m_point && point.state() == QEventPoint::State::Updated
                    && QLineF(point.pressPosition(), point.position()).length() <= m_tolerance) {
                    return true;
                }
            }
            m_tolerance = 0;
        }
        break;
    }
    case QEvent::FocusOut: // A tap in another client never enters our event loop.
    case QEvent::TouchCancel:
    case QEvent::MouseButtonPress:
        ++m_sequence;
        if (watched == m_lastWindow) m_tolerance = 0;
        break;
    default: break;
    }
    return false;
}
