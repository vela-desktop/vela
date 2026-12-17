// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QWindow>

namespace vela::navigation {

// Translates the mouse's Back and Forward side buttons on any QWindow into
// queued signals, using public Qt APIs only (no QWindowSystemInterface).
// One per application: instance().
class Buttons : public QObject {
    Q_OBJECT

public:
    ~Buttons() override;

    // Returns the application-wide dispatcher, creating it and installing it
    // as an event filter on QCoreApplication::instance() on first use.
    static Buttons* instance();

signals:
    void backRequested(QWindow* window);
    void forwardRequested(QWindow* window);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    explicit Buttons(QObject* parent);
    void dispatch(QWindow* window, Qt::MouseButton button);

    QPointer<QWindow> m_waiting;
    Qt::MouseButton m_waitingButton = Qt::NoButton;
    QElapsedTimer m_since;
};

} // namespace vela::navigation
