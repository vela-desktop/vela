// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "touchevents.h"

#include <QQuickWindow>
#include <QTouchEvent>

uint TouchEvents::observe(QQuickItem* item)
{
    if (item && item->window()) item->window()->installEventFilter(this);
    return m_sequence;
}

bool TouchEvents::eventFilter(QObject*, QEvent* event)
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
        break;
    }
    case QEvent::TouchCancel:
    case QEvent::MouseButtonPress: ++m_sequence; break;
    default: break;
    }
    return false;
}
