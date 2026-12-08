// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "waylandwindow.h"

#include <QGuiApplication>
#include <QObject>
#include <QTest>
#include <QWindow>

namespace {

class WaylandWindowTest : public QObject {
    Q_OBJECT

private slots:
    void nullInputsReturnSafely()
    {
        QCOMPARE(vela::wayland::surface(nullptr), nullptr);
        QObject context;
        QVERIFY(!vela::wayland::followSurface(nullptr, &context, {}, {}));
        QWindow window;
        QVERIFY(!vela::wayland::followSurface(&window, nullptr, {}, {}));
    }

    void offscreenWindowHasNoWaylandSurface()
    {
        QWindow window;
        window.resize(100, 100);
        window.show();
        QCOMPARE(vela::wayland::surface(&window), nullptr);

        QObject context;
        bool created = false;
        bool destroyed = false;
        QVERIFY(!vela::wayland::followSurface(
            &window, &context, [&created] { created = true; }, [&destroyed] { destroyed = true; }));
        QVERIFY(!created);
        QVERIFY(!destroyed);
    }
};

} // namespace

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("QT_QPA_PLATFORMTHEME", "generic");
    QGuiApplication app(argc, argv);
    WaylandWindowTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "wayland_window_test.moc"
