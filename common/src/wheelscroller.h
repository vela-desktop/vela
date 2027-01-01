// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QObject>
#include <QPointer>
#include <QQmlParserStatus>
#include <QQuickItem>
#include <QtQml/qqmlregistration.h>
#include <optional>

class QWheelEvent;

// The mouse wheel over a Flickable (docs/visual-coherence.md §6.13), for
// WheelScroll.qml: a notch adds its distance to where the view is already
// going. A Flickable on its own starts again from where it is at each notch
// and loses the rest of the one before.
//
// Which device it was comes from the event's source: Qt on Wayland calls the
// wheel's device a touchpad and gives its events a pixelDelta too (15 for a
// notch), and QML's WheelEvent has no source.
class WheelScroller : public QObject, public QQmlParserStatus {
    Q_OBJECT
    Q_INTERFACES(QQmlParserStatus)
    QML_ELEMENT
    // The view it scrolls: its parent, unless set.
    Q_PROPERTY(QQuickItem* flickable READ flickable WRITE setFlickable NOTIFY flickableChanged FINAL)
    // An item beside or around the view where the wheel scrolls it too.
    Q_PROPERTY(QQuickItem* area READ area WRITE setArea NOTIFY areaChanged FINAL)
    // How long a notch's movement takes, in ms; 0 for none.
    Q_PROPERTY(int duration MEMBER m_duration NOTIFY durationChanged FINAL)
    // A horizontal strip: an ordinary wheel moves it sideways.
    Q_PROPERTY(bool strip MEMBER m_strip NOTIFY stripChanged FINAL)
    // Ctrl + wheel is the view's own (zoom): left to it.
    Q_PROPERTY(bool zooms MEMBER m_zooms NOTIFY zoomsChanged FINAL)
    // The view moves sideways by itself: a horizontal wheel, or Shift +
    // wheel, emits sideways().
    Q_PROPERTY(bool ownSideways MEMBER m_ownSideways NOTIFY ownSidewaysChanged FINAL)

public:
    explicit WheelScroller(QObject* parent = nullptr);
    ~WheelScroller() override;

    QQuickItem* flickable() const { return m_flickable; }
    void setFlickable(QQuickItem* flickable);
    QQuickItem* area() const { return m_area; }
    void setArea(QQuickItem* area);

    void classBegin() override { }
    void componentComplete() override;
    bool eventFilter(QObject* watched, QEvent* event) override;

signals:
    void flickableChanged();
    void areaChanged();
    void durationChanged();
    void stripChanged();
    void zoomsChanged();
    void ownSidewaysChanged();
    // In pixels, to the right if positive.
    void sideways(qreal distance);

private slots:
    void positionChanged();
    void movementEnded();
    bool release();
    void forgetEdge() { m_edge.reset(); }

private:
    // Animated by the view for `duration`, or over by the next frame; or set,
    // without the view's own movement (which the end of a touchpad's gesture
    // would cancel).
    enum class Motion { Animated, Short, Set };

    struct Step {
        bool handled = false;
        qreal delta = 0; // non-zero only when gliding
    };

    bool handle(const QWheelEvent& event, bool fromArea);
    bool canScroll(Qt::Orientation orientation) const;
    Step plan(Qt::Orientation orientation, qreal distance, Motion motion, bool wheel);
    void glide(qreal dx, qreal dy, int duration);

    QPointer<QQuickItem> m_flickable;
    QPointer<QQuickItem> m_area;
    int m_duration = 0;
    bool m_strip = false;
    bool m_zooms = false;
    bool m_ownSideways = false;
    // Where the wheel is taking the view, until it gets there.
    bool m_launched = false;
    std::optional<qreal> m_goalX;
    std::optional<qreal> m_goalY;
    // A ListView can revise an estimated end as the last delegates appear.
    struct ListEdge {
        Qt::Orientation axis;
        qreal estimate = 0;
        qreal request = 0;
    };
    std::optional<ListEdge> m_edge;
    // Sub-threshold hi-res wheel remainders accumulated between ticks.
    qreal m_remainderX = 0;
    qreal m_remainderY = 0;
    // The view's own flick, for the touchpad and touch, while the wheel's
    // replaces it.
    struct Flick {
        QVariant deceleration;
        QVariant maximumVelocity;
    };
    bool applyFlick(Flick parameters);
    void clearGoals();
    bool restoreFlick();
    std::optional<Flick> m_own;
    quint64 m_input = 0;
    quint64 m_revision = 0;
};
