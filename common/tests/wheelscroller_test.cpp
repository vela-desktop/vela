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
    width: 400; height: 200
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
        WheelScroller { duration: 120; strip: true }
    }
})";

class WheelScrollerTest : public QObject {
    Q_OBJECT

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

private:
    QQuickItem* item(const QString& name) const { return m_view->rootObject()->findChild<QQuickItem*>(name); }

    void send(QQuickItem* view, QPoint pixels, QPoint angle, Qt::ScrollPhase phase, Qt::MouseEventSource source)
    {
        const QPointF at = view->mapToScene({ 50, 50 });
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
