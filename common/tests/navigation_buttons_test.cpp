// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "navigationbuttons.h"

#include <QCoreApplication>
#include <QEnterEvent>
#include <QList>
#include <QMouseEvent>
#include <QPair>
#include <QSignalSpy>
#include <QTabletEvent>
#include <QTest>
#include <QWindow>

#include <memory>

namespace {

QMouseEvent makeMouseEvent(QEvent::Type type, Qt::MouseButton button)
{
    return QMouseEvent(type, QPointF(10, 10), QPointF(10, 10), button, button, Qt::NoModifier);
}

class RecordingWindow : public QWindow {
public:
    QList<QPair<QEvent::Type, Qt::MouseButton>> mouseEvents;

protected:
    bool event(QEvent* ev) override
    {
        const QEvent::Type type = ev->type();
        if (type == QEvent::MouseButtonPress || type == QEvent::MouseButtonRelease
            || type == QEvent::MouseButtonDblClick) {
            mouseEvents.append({ type, static_cast<QMouseEvent*>(ev)->button() });
        }
        return QWindow::event(ev);
    }
};

class NavigationButtonsTest : public QObject {
    Q_OBJECT

private slots:
    void penAndMouseHover()
    {
        auto* buttons = vela::navigation::Buttons::instance();
        RecordingWindow window;
        const QPointF pos(50, 20);
        QPointingDevice pen(QStringLiteral("Pen"), 42, QInputDevice::DeviceType::Stylus,
            QPointingDevice::PointerType::Pen, QInputDevice::Capability::Position | QInputDevice::Capability::Pressure,
            1, 1);
        auto tablet = [&](QEvent::Type type, bool down) {
            const auto button = down ? Qt::LeftButton : Qt::NoButton;
            QTabletEvent event(type, &pen, pos, pos, down ? 0.8 : 0.0, 0, 0, 0, 0, 0, Qt::NoModifier, button, button);
            QCoreApplication::sendEvent(&window, &event);
        };
        auto move = [&](Qt::MouseEventSource source) {
            QMouseEvent event(QEvent::MouseMove, pos, pos, pos, Qt::NoButton, Qt::NoButton, Qt::NoModifier, source);
            QCoreApplication::sendEvent(&window, &event);
        };

        tablet(QEvent::TabletPress, true);
        QVERIFY(!buttons->hoverAllowed());
        tablet(QEvent::TabletMove, true);
        // MouseMove is also used for single-point events synthesized
        // during direct manipulation. It does not imply QMouseEvent.
        struct Point final : QSinglePointEvent {
            Point()
                : QSinglePointEvent(QEvent::MouseMove, QPointingDevice::primaryPointingDevice(), QPointF(), QPointF(),
                      QPointF(), Qt::NoButton, Qt::NoButton, Qt::NoModifier)
            {
            }
        } point;
        QObject receiver;
        QCoreApplication::sendEvent(&receiver, &point);
        QVERIFY(!buttons->hoverAllowed());
        move(Qt::MouseEventSynthesizedByQt);
        QVERIFY(!buttons->hoverAllowed());
        tablet(QEvent::TabletRelease, false);
        QTest::keyClick(&window, Qt::Key_A);
        QVERIFY(!buttons->hoverAllowed());
        QEnterEvent synthetic(pos, pos, pos);
        QCoreApplication::sendEvent(&window, &synthetic);
        QVERIFY(!buttons->hoverAllowed());
        tablet(QEvent::TabletMove, false);
        QVERIFY(buttons->hoverAllowed());
        tablet(QEvent::TabletPress, true);
        tablet(QEvent::TabletRelease, false);
        move(Qt::MouseEventNotSynthesized);
        QVERIFY(buttons->hoverAllowed());
    }

    void compositorDeterminesHoverUntilDisconnected()
    {
        auto* buttons = vela::navigation::Buttons::instance();
        RecordingWindow window;
        QSignalSpy changes(buttons, &vela::navigation::Buttons::hoverAllowedChanged);
        const QPointF pos(50, 20);
        QMouseEvent move(QEvent::MouseMove, pos, pos, pos, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        buttons->setCompositorHover(false);
        QCoreApplication::sendEvent(&window, &move);
        QVERIFY(!buttons->hoverAllowed());
        buttons->setCompositorHover(true);
        buttons->setCompositorHover(true);
        QVERIFY(buttons->hoverAllowed());
        buttons->setCompositorHover(false);
        buttons->releaseCompositorHover();
        QCoreApplication::sendEvent(&window, &move);
        QVERIFY(buttons->hoverAllowed());
        QCOMPARE(changes.count(), 4);
    }

    void activeWindowDispatchesAndSwallowsSideButtons()
    {
        auto* buttons = vela::navigation::Buttons::instance();
        QSignalSpy backSpy(buttons, &vela::navigation::Buttons::backRequested);
        QSignalSpy forwardSpy(buttons, &vela::navigation::Buttons::forwardRequested);

        RecordingWindow window;
        window.resize(200, 150);
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window, 2000));

        QMouseEvent backPress = makeMouseEvent(QEvent::MouseButtonPress, Qt::BackButton);
        QCoreApplication::sendEvent(&window, &backPress);
        // Queued delivery: nothing emitted synchronously during sendEvent.
        QCOMPARE(backSpy.count(), 0);
        QCoreApplication::processEvents();
        QCOMPARE(backSpy.count(), 1);
        QCOMPARE(backSpy.at(0).at(0).value<QWindow*>(), &window);

        // Release and double-click are swallowed too without emitting again.
        QMouseEvent backRelease = makeMouseEvent(QEvent::MouseButtonRelease, Qt::BackButton);
        QMouseEvent backDblClick = makeMouseEvent(QEvent::MouseButtonDblClick, Qt::BackButton);
        QCoreApplication::sendEvent(&window, &backRelease);
        QCoreApplication::sendEvent(&window, &backDblClick);
        QCoreApplication::processEvents();
        QCOMPARE(backSpy.count(), 1);

        QMouseEvent fwdPress = makeMouseEvent(QEvent::MouseButtonPress, Qt::ForwardButton);
        QMouseEvent fwdRelease = makeMouseEvent(QEvent::MouseButtonRelease, Qt::ForwardButton);
        QCoreApplication::sendEvent(&window, &fwdPress);
        QCoreApplication::sendEvent(&window, &fwdRelease);
        QCoreApplication::processEvents();
        QCOMPARE(forwardSpy.count(), 1);
        QCOMPARE(forwardSpy.at(0).at(0).value<QWindow*>(), &window);

        QVERIFY(window.mouseEvents.isEmpty());
    }

    void inactiveWindowWaitsForActivation()
    {
        auto* buttons = vela::navigation::Buttons::instance();
        QSignalSpy backSpy(buttons, &vela::navigation::Buttons::backRequested);

        QWindow window;
        window.resize(200, 150);
        // Hidden window is not active.
        QVERIFY(!window.isActive());

        QMouseEvent backPress = makeMouseEvent(QEvent::MouseButtonPress, Qt::BackButton);
        QCoreApplication::sendEvent(&window, &backPress);
        QCoreApplication::processEvents();
        QCOMPARE(backSpy.count(), 0);

        // Activation of an unrelated window must not trigger the pending command.
        QWindow other;
        QEvent otherActivate(QEvent::WindowActivate);
        QCoreApplication::sendEvent(&other, &otherActivate);
        QCoreApplication::processEvents();
        QCOMPARE(backSpy.count(), 0);

        // Activation of the target window dispatches the queued Back request.
        QEvent activate(QEvent::WindowActivate);
        QCoreApplication::sendEvent(&window, &activate);
        QCoreApplication::processEvents();
        QCOMPARE(backSpy.count(), 1);
        QCOMPARE(backSpy.at(0).at(0).value<QWindow*>(), &window);
    }

    void activePressClearsStalePendingInactiveWindow()
    {
        auto* buttons = vela::navigation::Buttons::instance();
        QSignalSpy backSpy(buttons, &vela::navigation::Buttons::backRequested);
        QSignalSpy forwardSpy(buttons, &vela::navigation::Buttons::forwardRequested);

        QWindow active;
        active.resize(200, 150);
        active.show();
        QVERIFY(QTest::qWaitForWindowActive(&active, 2000));

        QWindow inactive;
        inactive.resize(200, 150);
        QVERIFY(!inactive.isActive());

        // Arm a pending Back on the inactive window, then press Forward on the active one.
        QMouseEvent inactiveBack = makeMouseEvent(QEvent::MouseButtonPress, Qt::BackButton);
        QCoreApplication::sendEvent(&inactive, &inactiveBack);
        QMouseEvent activeForward = makeMouseEvent(QEvent::MouseButtonPress, Qt::ForwardButton);
        QCoreApplication::sendEvent(&active, &activeForward);
        QCoreApplication::processEvents();
        QCOMPARE(forwardSpy.count(), 1);
        QCOMPARE(backSpy.count(), 0);

        // Activating the previously inactive window must not replay the stale Back.
        QEvent activate(QEvent::WindowActivate);
        QCoreApplication::sendEvent(&inactive, &activate);
        QCoreApplication::processEvents();
        QCOMPARE(backSpy.count(), 0);
    }

    void destroyedWindowDropsQueuedSignal()
    {
        auto* buttons = vela::navigation::Buttons::instance();
        QSignalSpy backSpy(buttons, &vela::navigation::Buttons::backRequested);

        auto window = std::make_unique<QWindow>();
        window->resize(200, 150);
        window->show();
        QVERIFY(QTest::qWaitForWindowActive(window.get(), 2000));

        QMouseEvent backPress = makeMouseEvent(QEvent::MouseButtonPress, Qt::BackButton);
        QCoreApplication::sendEvent(window.get(), &backPress);
        window.reset();
        QCoreApplication::processEvents();
        QCOMPARE(backSpy.count(), 0);
    }

    void scopedNavigation()
    {
        auto* buttons = vela::navigation::Buttons::instance();
        buttons->useRegisteredWindows();
        QSignalSpy back(buttons, &vela::navigation::Buttons::backRequested);
        RecordingWindow window;
        window.resize(320, 240);
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window, 2000));
        auto press = [&] {
            auto event = makeMouseEvent(QEvent::MouseButtonPress, Qt::BackButton);
            QCoreApplication::sendEvent(&window, &event);
        };
        press();
        QCoreApplication::processEvents();
        QCOMPARE(back.size(), 0);
        QCOMPARE(window.mouseEvents.size(), 1);
        auto* route = buttons->forWindow(&window);
        QObject page;
        route->registerHandler(&page);
        press();
        route->invalidate(); // tab away and back
        QCoreApplication::processEvents();
        QCOMPARE(back.size(), 0);
        {
            QObject modal;
            press();
            route->enter(&modal);
            press();
            route->leave(&modal);
            QCoreApplication::processEvents();
            QCOMPARE(back.size(), 0);
            QCOMPARE(window.mouseEvents.size(), 1);
            route->enter(&modal);
        }
        QVERIFY(!route->overlay());
        {
            QObject transient;
            route->registerHandler(&transient);
            press();
        }
        route->registerHandler(&page);
        QCoreApplication::processEvents();
        QCOMPARE(back.size(), 0);
        press();
        QCoreApplication::processEvents();
        QCOMPARE(back.size(), 1);
        press();
        window.hide();
        QCoreApplication::processEvents();
        QCOMPARE(back.size(), 1);
    }

    void ordinaryMouseButtonsPassThrough()
    {
        auto* buttons = vela::navigation::Buttons::instance();
        QSignalSpy backSpy(buttons, &vela::navigation::Buttons::backRequested);
        QSignalSpy forwardSpy(buttons, &vela::navigation::Buttons::forwardRequested);

        RecordingWindow window;
        window.resize(200, 150);
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window, 2000));

        QMouseEvent leftPress = makeMouseEvent(QEvent::MouseButtonPress, Qt::LeftButton);
        QCoreApplication::sendEvent(&window, &leftPress);
        QCoreApplication::processEvents();
        QCOMPARE(backSpy.count(), 0);
        QCOMPARE(forwardSpy.count(), 0);
        QCOMPARE(window.mouseEvents.size(), 1);
        QCOMPARE(window.mouseEvents.at(0), qMakePair(QEvent::MouseButtonPress, Qt::LeftButton));
    }
};

} // namespace

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("QT_QPA_PLATFORMTHEME", "generic");
    QGuiApplication app(argc, argv);
    NavigationButtonsTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "navigation_buttons_test.moc"
