// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QElapsedTimer>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QWindow>

namespace vela::navigation {

// All overlays in a window share an input stack. An intervening modal,
// tab switch or focus loss cancels work even if the old owner comes back
// before queued delivery.
class Route : public QObject {
    Q_OBJECT
    Q_PROPERTY(QObject* overlay READ overlay NOTIFY changed)
    Q_PROPERTY(QObject* handler READ handler NOTIFY changed)

public:
    using QObject::QObject;
    QObject* overlay() const { return m_overlays.isEmpty() ? nullptr : m_overlays.last(); }
    QObject* handler() const { return m_handler; }
    quint64 generation() const { return m_generation; }
    Q_INVOKABLE void invalidate() { ++m_generation; }
    Q_INVOKABLE void enter(QObject* owner);
    Q_INVOKABLE void leave(QObject* owner);
    Q_INVOKABLE void setRecorder(QObject* owner, QObject* field);
    bool recording(QObject* item) const { return item && item == m_recorder; }
    bool acceptsDrag(QEvent* event);
    Q_INVOKABLE void registerHandler(QObject* handler);
    Q_INVOKABLE void unregisterHandler(QObject* handler);

signals:
    void changed();
    void tabRequested(bool forward);

private:
    QList<QObject*> m_overlays;
    QObject* m_handler = nullptr;
    QPointer<QObject> m_recorder;
    bool m_drag = false;
    quint64 m_generation = 0;
};

// One side-button filter per application. Existing system UI still
// consumes these buttons everywhere. Apps can opt in per window.
class Buttons : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool hoverAllowed READ hoverAllowed NOTIFY hoverAllowedChanged)

public:
    ~Buttons() override;
    bool hoverAllowed() const { return m_hoverAllowed; }
    void setCompositorHover(bool allowed);
    void releaseCompositorHover() { m_compositorHover = false; }

    // Returns the application-wide dispatcher, creating it and installing it
    // as an event filter on QCoreApplication::instance() on first use.
    static Buttons* instance();
    void useRegisteredWindows() { m_registeredOnly = true; }
    Q_INVOKABLE vela::navigation::Route* forWindow(QWindow* window);

signals:
    void hoverAllowedChanged();
    void backRequested(QWindow* window);
    void forwardRequested(QWindow* window);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    explicit Buttons(QObject* parent);
    struct Press {
        QPointer<QWindow> window;
        QPointer<Route> route;
        quint64 generation = 0;
        Qt::MouseButton button = Qt::NoButton;
    };
    void dispatch(const Press& press);
    void setHoverAllowed(bool allowed);

    bool m_registeredOnly = false;
    bool m_hoverAllowed = true;
    bool m_compositorHover = false;
    Press m_waiting;
    QElapsedTimer m_since;
};

} // namespace vela::navigation
