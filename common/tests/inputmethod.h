// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QCoreApplication>
#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QInputMethodQueryEvent>
#include <QPointingDevice>
#include <QTabletEvent>
#include <QWindow>

namespace vela::test {

// Stand in for a keyboard outside the client. Never read or save the
// answer. Use the same input-method queries as a platform input context.
class InputMethod : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool shown READ shown NOTIFY changed)
    Q_PROPERTY(bool manual READ manual WRITE setManual NOTIFY changed)

public:
    bool shown() const { return m_manual || m_automatic; }
    bool manual() const { return m_manual; }
    void setManual(bool manual)
    {
        m_manual = manual;
        m_automatic = false;
        emit changed();
    }

    Q_INVOKABLE void observe(QWindow* window) { window->installEventFilter(this); }

    Q_INVOKABLE int hints() const
    {
        auto* editor = QGuiApplication::focusObject();
        if (!editor) {
            return -1;
        }
        QInputMethodQueryEvent event(Qt::ImEnabled | Qt::ImHints);
        QCoreApplication::sendEvent(editor, &event);
        return event.value(Qt::ImEnabled).toBool() ? event.value(Qt::ImHints).toInt() : -1;
    }

    Q_INVOKABLE void penTap(QWindow* window, const QPointF& point)
    {
        const auto global = window->mapToGlobal(point.toPoint());
        for (auto type : { QEvent::TabletPress, QEvent::TabletRelease }) {
            const bool down = type == QEvent::TabletPress;
            QTabletEvent event(type, &m_pen, point, global, down ? 0.6 : 0.0, 0, 0, 0, 0, 0, Qt::NoModifier,
                Qt::LeftButton, down ? Qt::LeftButton : Qt::NoButton);
            QCoreApplication::sendEvent(window, &event);
        }
    }

signals:
    void changed();

protected:
    bool eventFilter(QObject*, QEvent* event) override
    {
        if (event->type() == QEvent::KeyPress) {
            m_automatic = false;
            emit changed();
        } else if (event->type() == QEvent::TouchBegin || event->type() == QEvent::TabletPress) {
            // Let Qt transfer focus before asking the new editor.
            QMetaObject::invokeMethod(
                this,
                [this] {
                    m_automatic = !m_manual && hints() >= 0;
                    emit changed();
                },
                Qt::QueuedConnection);
        }
        return false;
    }

private:
    QPointingDevice m_pen { QStringLiteral("Pen"), 72, QInputDevice::DeviceType::Stylus,
        QPointingDevice::PointerType::Pen, QInputDevice::Capability::Position | QInputDevice::Capability::Pressure, 1,
        1 };
    bool m_manual = false;
    bool m_automatic = false;
};

} // namespace vela::test
