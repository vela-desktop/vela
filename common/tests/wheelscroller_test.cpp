// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// WheelScroller with the events Qt sends on Wayland, where a mouse's wheel
// has a pixelDelta and the touchpad's device. The rest is in
// tst_wheelscroll.qml.

#include <QGuiApplication>
#include <QPointingDevice>
#include <QQmlComponent>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickView>
#include <QTest>
#include <QWheelEvent>

#include <memory>

Q_IMPORT_QML_PLUGIN(Vela_ControlsPlugin)

namespace {

const char scene[] = R"(
import QtQuick
import Vela.Controls
Item {
    width: 1000; height: 200
    Flickable {
        objectName: "drags"; width: 100; height: 200; contentHeight: 9000
        boundsBehavior: Flickable.StopAtBounds
        WheelScroller { duration: 120 }
    }
    Flickable {
        objectName: "plain"; x: 100; width: 100; height: 200; contentHeight: 9000
        boundsBehavior: Flickable.StopAtBounds
    }
    Flickable {
        objectName: "still"; x: 200; width: 100; height: 200; contentHeight: 9000; interactive: false
        WheelScroller { duration: 120 }
    }
    Flickable {
        objectName: "strip"; x: 300; width: 100; height: 200; contentWidth: 9000; contentHeight: height
        flickableDirection: Flickable.HorizontalFlick
        WheelScroller { duration: 120; strip: true }
    }
    ListView {
        id: margined
        objectName: "margined"; x: 400; width: 80; height: 200
        leftMargin: 12; rightMargin: 8
        model: 50
        boundsBehavior: Flickable.StopAtBounds
        delegate: Item { width: 60; height: 40 }
        WheelScroller { duration: 120; area: sideArea }
    }
    Item {
        id: sideArea
        objectName: "sideArea"; x: 480; width: 20; height: 200
    }
    Flickable {
        objectName: "both"; x: 500; width: 100; height: 200; contentWidth: 9000; contentHeight: 9000
        // These names alone must not limit a plain Flickable to one axis.
        property int orientation: Qt.Vertical
        property int flow: GridView.FlowTopToBottom
        boundsBehavior: Flickable.StopAtBounds
        WheelScroller { duration: 120 }
    }
    Flickable {
        objectName: "marginOnly"; x: 600; width: 100; height: 200; contentHeight: 200; bottomMargin: 24
        boundsBehavior: Flickable.StopAtBounds
        WheelScroller { duration: 120 }
    }
    ListView {
        objectName: "twoAxisList"; x: 700; width: 100; height: 200
        contentWidth: 400
        flickableDirection: Flickable.HorizontalAndVerticalFlick
        model: 50
        boundsBehavior: Flickable.StopAtBounds
        delegate: Item { width: 400; height: 40 }
        WheelScroller { duration: 120 }
    }
    GridView {
        objectName: "rows"; x: 800; width: 100; height: 200
        interactive: false; flow: GridView.FlowLeftToRight
        flickableDirection: Flickable.AutoFlickDirection
        rightMargin: 40; contentWidth: 100
        model: 100; cellWidth: 50; cellHeight: 40; delegate: Item {}
        WheelScroller {}
    }
    GridView {
        objectName: "columns"; x: 900; width: 100; height: 200
        interactive: false; flow: GridView.FlowTopToBottom
        flickableDirection: Flickable.AutoFlickDirection
        bottomMargin: 40; contentHeight: 200
        model: 100; cellWidth: 50; cellHeight: 40; delegate: Item {}
        WheelScroller {}
    }
})";

class WheelScrollerTest : public QObject {
    Q_OBJECT

public slots:
    void shrinkAfterCancel()
    {
        QQuickItem* view = item(QStringLiteral("still"));
        view->setProperty("contentHeight", view->height() + m_space);
    }

    void wheelAfterCancel()
    {
        QQuickItem* view = item(QStringLiteral("still"));
        disconnect(view, SIGNAL(movementEnded()), this, SLOT(wheelAfterCancel()));
        view->setProperty("contentY", 400);
        send(view, { 0, -15 }, { 0, -120 }, Qt::NoScrollPhase, Qt::MouseEventNotSynthesized);
    }

private slots:
    void init()
    {
        m_view = std::make_unique<QQuickView>();
        QQmlComponent component(m_view->engine());
        component.setData(scene, QUrl());
        auto* root = qobject_cast<QQuickItem*>(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        m_view->setContent(QUrl(), nullptr, root);
        m_view->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_view.get()));
        m_time = 1000;
    }
    void cleanup() { m_view.reset(); }

    // 15 pixels and 120 units: three lines, not 15 pixels.
    void aWaylandNotchIsThreeLines_data()
    {
        QTest::addColumn<QString>("name");
        QTest::newRow("a view that drags") << QStringLiteral("drags");
        QTest::newRow("a view that doesn't") << QStringLiteral("still");
    }
    void aWaylandNotchIsThreeLines()
    {
        QFETCH(QString, name);
        QQuickItem* view = item(name);
        send(view, { 0, -15 }, { 0, -120 }, Qt::NoScrollPhase, Qt::MouseEventNotSynthesized);
        QTRY_COMPARE(view->property("contentY").toReal(), 72);
        for (int i = 0; i < 30; ++i) {
            send(view, { 0, -15 }, { 0, -120 }, Qt::NoScrollPhase, Qt::MouseEventNotSynthesized);
        }
        QTRY_COMPARE(view->property("contentY").toReal(), 72 * 31);
    }

    // Two fingers on a view that drags: Qt's own handling, as without a
    // WheelScroller.
    void aTouchpadDragsAsBefore()
    {
        QQuickItem* drags = item(QStringLiteral("drags"));
        QQuickItem* plain = item(QStringLiteral("plain"));
        QList<qreal> with;
        QList<qreal> without;
        const auto swipe = [this](QQuickItem* view, QList<qreal>& positions) {
            m_time = 1000;
            send(view, {}, {}, Qt::ScrollBegin, Qt::MouseEventNotSynthesized);
            for (int i = 0; i < 20; ++i) {
                send(view, { 0, -10 }, { 0, -120 }, Qt::ScrollUpdate, Qt::MouseEventSynthesizedBySystem);
                positions.append(view->property("contentY").toReal());
            }
        };
        swipe(drags, with);
        swipe(plain, without);
        QCOMPARE(with, without);
        QVERIFY2(with.last() > 100, qPrintable(QString::number(with.last())));
        QCOMPARE(drags->property("flickDeceleration"), plain->property("flickDeceleration"));
    }

    void aTouchpadMovesTheRestByItsPixels()
    {
        QQuickItem* still = item(QStringLiteral("still"));
        QQuickItem* strip = item(QStringLiteral("strip"));
        for (QQuickItem* view : { still, strip }) {
            send(view, {}, {}, Qt::ScrollBegin, Qt::MouseEventNotSynthesized);
            for (int i = 0; i < 10; ++i) {
                send(view, { 0, -7 }, { 0, -84 }, Qt::ScrollUpdate, Qt::MouseEventSynthesizedBySystem);
            }
            send(view, {}, {}, Qt::ScrollEnd, Qt::MouseEventSynthesizedBySystem);
        }
        QTRY_COMPARE(still->property("contentY").toReal(), 70);
        QTRY_COMPARE(strip->property("contentX").toReal(), 70);
    }

    // A trackpoint with its button held: no phases, and pixels.
    void aContinuousDeviceMovesByItsPixels()
    {
        for (const QString& name : { QStringLiteral("drags"), QStringLiteral("still") }) {
            QQuickItem* view = item(name);
            for (int i = 0; i < 10; ++i) {
                send(view, { 0, -4 }, { 0, -48 }, Qt::NoScrollPhase, Qt::MouseEventSynthesizedBySystem);
            }
            QTRY_COMPARE(view->property("contentY").toReal(), 40);
        }
    }

    // Touchpad over a sibling area (e.g. Start's Alphabet strip) still scrolls
    // the associated Flickable instead of falling through to the background.
    void touchpadOverSiblingAreaScrollsList()
    {
        QQuickItem* list = item(QStringLiteral("margined"));
        QQuickItem* area = item(QStringLiteral("sideArea"));
        send(area, {}, {}, Qt::ScrollBegin, Qt::MouseEventNotSynthesized);
        for (int i = 0; i < 10; ++i) {
            send(area, { 0, -8 }, { 0, -96 }, Qt::ScrollUpdate, Qt::MouseEventSynthesizedBySystem);
        }
        send(area, {}, {}, Qt::ScrollEnd, Qt::MouseEventSynthesizedBySystem);
        QTRY_COMPARE(list->property("contentY").toReal(), 80);
    }

    // Horizontal drift on a vertical ListView with left/right margins must not
    // shift contentX or strand flickDeceleration.
    void verticalListMarginsIgnoreHorizontalScroll()
    {
        QQuickItem* list = item(QStringLiteral("margined"));
        const QVariant initialDecel = list->property("flickDeceleration");
        const qreal initialX = list->property("contentX").toReal();
        send(list, { -10, -10 }, { -120, -120 }, Qt::NoScrollPhase, Qt::MouseEventNotSynthesized);
        QTRY_COMPARE(list->property("contentY").toReal(), 72);
        QCOMPARE(list->property("contentX").toReal(), initialX);
        QCOMPARE(list->property("flickDeceleration"), initialDecel);
        send(list, { -10, 0 }, { -120, 0 }, Qt::NoScrollPhase, Qt::MouseEventNotSynthesized);
        QCOMPARE(list->property("contentX").toReal(), initialX);
        QCOMPARE(list->property("flickDeceleration"), initialDecel);
    }

    // Touchpad interrupting an in-flight wheel glide must not teleport by the
    // remaining wheel goal or strand WheelScroller's high deceleration.
    void touchpadInterruptingWheelGlideDoesNotTeleport()
    {
        QQuickItem* still = item(QStringLiteral("still"));
        for (int i = 0; i < 10; ++i) {
            send(still, { 0, -15 }, { 0, -120 }, Qt::NoScrollPhase, Qt::MouseEventNotSynthesized);
        }
        const qreal before = still->property("contentY").toReal();
        QVERIFY(before < 720);
        send(still, { 0, -5 }, { 0, -60 }, Qt::ScrollUpdate, Qt::MouseEventSynthesizedBySystem);
        const qreal after = still->property("contentY").toReal();
        QVERIFY2(after < before + 20, qPrintable(QStringLiteral("teleported from %1 to %2").arg(before).arg(after)));
        QTest::qWait(150);
        QCOMPARE(still->property("contentY").toReal(), after);

        QQuickItem* drags = item(QStringLiteral("drags"));
        const QVariant ownDecel = drags->property("flickDeceleration");
        send(drags, { 0, -15 }, { 0, -120 }, Qt::NoScrollPhase, Qt::MouseEventNotSynthesized);
        send(drags, { 0, -5 }, { 0, -60 }, Qt::ScrollUpdate, Qt::MouseEventSynthesizedBySystem);
        QCOMPARE(drags->property("flickDeceleration"), ownDecel);
    }

    void resizeDuringTouchpadTakeover_data()
    {
        QTest::addColumn<int>("space");
        QTest::newRow("fits") << 0;
        QTest::newRow("two pixels left") << 2;
    }
    void resizeDuringTouchpadTakeover()
    {
        QFETCH(int, space);
        m_space = space;
        QQuickItem* view = item(QStringLiteral("still"));
        connect(view, SIGNAL(movementEnded()), this, SLOT(shrinkAfterCancel()));
        send(view, { 0, -15 }, { 0, -120 }, Qt::NoScrollPhase, Qt::MouseEventNotSynthesized);
        QVERIFY(view->property("moving").toBool());
        send(view, { 0, -5 }, { 0, -60 }, Qt::ScrollUpdate, Qt::MouseEventSynthesizedBySystem);
        QCOMPARE(view->property("contentHeight").toReal(), view->height() + space);
        QCOMPARE(view->property("contentY").toReal(), space);
    }

    void wheelDuringTouchpadTakeover()
    {
        QQuickItem* view = item(QStringLiteral("still"));
        const QVariant deceleration = view->property("flickDeceleration");
        connect(view, SIGNAL(movementEnded()), this, SLOT(wheelAfterCancel()));
        send(view, { 0, -15 }, { 0, -120 }, Qt::NoScrollPhase, Qt::MouseEventNotSynthesized);
        QVERIFY(view->property("moving").toBool());
        send(view, { 0, -5 }, { 0, -60 }, Qt::ScrollUpdate, Qt::MouseEventSynthesizedBySystem);
        QTRY_VERIFY(!view->property("moving").toBool());
        QCOMPARE(view->property("contentY").toReal(), 472);
        QCOMPARE(view->property("flickDeceleration"), deceleration);
    }

    // Tiny hi-res wheel ticks advance reliably across repeated events.
    void hiResWheelTicksAccumulate()
    {
        QQuickItem* drags = item(QStringLiteral("drags"));
        for (int i = 0; i < 20; ++i) {
            send(drags, {}, { 0, -1 }, Qt::NoScrollPhase, Qt::MouseEventNotSynthesized);
        }
        QTRY_VERIFY(qAbs(drags->property("contentY").toReal() - 12.0) < 1.5);
    }

    // Automatic-direction Flickables include margins in their scrollable range,
    // and explicit HorizontalAndVerticalFlick on a ListView permits horizontal scroll.
    void marginsAndExplicitTwoAxisListScroll()
    {
        QQuickItem* marginOnly = item(QStringLiteral("marginOnly"));
        send(marginOnly, { 0, -15 }, { 0, -120 }, Qt::NoScrollPhase, Qt::MouseEventNotSynthesized);
        QTRY_COMPARE(marginOnly->property("contentY").toReal(), 24);

        QQuickItem* twoAxis = item(QStringLiteral("twoAxisList"));
        send(twoAxis, { -15, 0 }, { -120, 0 }, Qt::NoScrollPhase, Qt::MouseEventNotSynthesized);
        QTRY_COMPARE(twoAxis->property("contentX").toReal(), 72);
    }

    // Both axes have room, but only the one across the grid's flow should move.
    void gridScrollsAcrossItsFlow()
    {
        QQuickItem* rows = item(QStringLiteral("rows"));
        QQuickItem* columns = item(QStringLiteral("columns"));
        for (auto* grid : { rows, columns }) {
            send(grid, { -10, -10 }, { -120, -120 }, Qt::ScrollUpdate, Qt::MouseEventSynthesizedBySystem);
        }
        QCOMPARE(rows->property("contentX").toReal(), 0);
        QCOMPARE(rows->property("contentY").toReal(), 10);
        QCOMPARE(columns->property("contentX").toReal(), 10);
        QCOMPARE(columns->property("contentY").toReal(), 0);
    }

    void customPropertiesDoNotRestrictAFlickable()
    {
        QQuickItem* both = item(QStringLiteral("both"));
        // Disable the view's own gesture handling so it cannot hide a missed event.
        QVERIFY(both->setProperty("interactive", false));
        send(both, { -10, -20 }, { -120, -120 }, Qt::ScrollUpdate, Qt::MouseEventSynthesizedBySystem);
        QCOMPARE(both->property("contentX").toReal(), 10);
        QCOMPARE(both->property("contentY").toReal(), 20);
    }

    // Simultaneous X+Y wheel deltas glide along both axes instead of cancelling X.
    void diagonalWheelGlidesBothAxes()
    {
        QQuickItem* both = item(QStringLiteral("both"));
        send(both, { -15, -15 }, { -120, -120 }, Qt::NoScrollPhase, Qt::MouseEventNotSynthesized);
        QTRY_VERIFY(qAbs(both->property("contentX").toReal() - 72.0) < 1.5);
        QTRY_VERIFY(qAbs(both->property("contentY").toReal() - 72.0) < 1.5);
    }

private:
    QQuickItem* item(const QString& name) const { return m_view->rootObject()->findChild<QQuickItem*>(name); }

    void send(QQuickItem* view, QPoint pixels, QPoint angle, Qt::ScrollPhase phase, Qt::MouseEventSource source)
    {
        const QPointF at = view->mapToScene({ view->width() / 2, view->height() / 2 });
        QWheelEvent event(at, m_view->mapToGlobal(at), pixels, angle, Qt::NoButton, Qt::NoModifier, phase, false,
            source, &m_touchpad);
        event.setTimestamp(m_time += 8);
        QCoreApplication::sendEvent(m_view.get(), &event);
    }

    QPointingDevice m_touchpad { QStringLiteral("touchpad"), 0, QInputDevice::DeviceType::TouchPad,
        QPointingDevice::PointerType::Finger, QInputDevice::Capability::Position | QInputDevice::Capability::Scroll, 2,
        0 };
    std::unique_ptr<QQuickView> m_view;
    quint64 m_time = 0;
    int m_space = 0;
};

} // namespace

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("QT_QPA_PLATFORMTHEME", "generic");
    qputenv("QT_QUICK_BACKEND", "software");
    QGuiApplication app(argc, argv);
    WheelScrollerTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "wheelscroller_test.moc"
