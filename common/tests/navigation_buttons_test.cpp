// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "navigationbuttons.h"

#include <QCoreApplication>
#include <QMouseEvent>
#include <QSignalSpy>
#include <QTest>
#include <QWindow>

namespace {

QMouseEvent makeMouseEvent(QEvent::Type type, Qt::MouseButton button)
{
    return QMouseEvent(type, QPointF(10, 10), QPointF(10, 10), button, button, Qt::NoModifier);
}

class NavigationButtonsTest : public QObject {
    Q_OBJECT

private slots:
    void activeWindowDispatchesBackAndForward()
    {
        auto* buttons = vela::navigation::Buttons::instance();
        QSignalSpy backSpy(buttons, &vela::navigation::Buttons::backRequested);
        QSignalSpy forwardSpy(buttons, &vela::navigation::Buttons::forwardRequested);

        QWindow window;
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

        QMouseEvent fwdPress = makeMouseEvent(QEvent::MouseButtonPress, Qt::ForwardButton);
        QCoreApplication::sendEvent(&window, &fwdPress);
        QCoreApplication::processEvents();
        QCOMPARE(forwardSpy.count(), 1);
        QCOMPARE(forwardSpy.at(0).at(0).value<QWindow*>(), &window);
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

    void ordinaryMouseButtonsPassThrough()
    {
        auto* buttons = vela::navigation::Buttons::instance();
        QSignalSpy backSpy(buttons, &vela::navigation::Buttons::backRequested);
        QSignalSpy forwardSpy(buttons, &vela::navigation::Buttons::forwardRequested);

        QWindow window;
        window.resize(200, 150);
        window.show();
        QVERIFY(QTest::qWaitForWindowActive(&window, 2000));

        QMouseEvent leftPress = makeMouseEvent(QEvent::MouseButtonPress, Qt::LeftButton);
        QCoreApplication::sendEvent(&window, &leftPress);
        QCoreApplication::processEvents();
        QCOMPARE(backSpy.count(), 0);
        QCOMPARE(forwardSpy.count(), 0);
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
