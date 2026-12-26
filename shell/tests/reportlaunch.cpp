// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Vela Report's window that can't open is said, not nothing
// (SystemActions::openReport, docs/post-crash-notification.md): the launcher
// starts even without a display, so the shell asks it first.

#include "systemactions.h"

#include <QCoreApplication>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <cstdlib>

class ReportLaunchTest : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void aWindowThatCannotOpenIsSaid()
    {
        // No display to open a window on: an empty private runtime
        // directory, and Qt told to use Wayland there.
        QTemporaryDir runtime;
        QVERIFY(runtime.isValid());
        qputenv("XDG_RUNTIME_DIR", QFile::encodeName(runtime.path()));
        qunsetenv("WAYLAND_DISPLAY");
        qunsetenv("DISPLAY");
        qputenv("QT_QPA_PLATFORM", "wayland");

        SystemActions system;
        if (!system.hasReport()) {
            QSKIP("vela-report isn't built here");
        }
        QSignalSpy failed(&system, &SystemActions::reportFailed);
        QVERIFY(system.openReport({ QStringLiteral("--title"), QStringLiteral("Vela's shell stopped") }));
        QVERIFY(failed.wait(30000));
        QCOMPARE(failed.count(), 1);
    }
};

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    ReportLaunchTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "reportlaunch.moc"
