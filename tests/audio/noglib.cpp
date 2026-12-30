// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "core.h"

#include <QSignalSpy>
#include <QTest>

using vela::audio::Core;

class NoGlibTest : public QObject {
    Q_OBJECT

private slots:
    void unavailableWithoutGlib()
    {
        QVERIFY(qEnvironmentVariableIsSet("QT_NO_GLIB"));
        QTest::ignoreMessage(
            QtWarningMsg, "Qt isn't running on GLib's main loop (QT_NO_GLIB?): audio is not available");
        auto core = std::make_unique<Core>();
        QSignalSpy disconnects(core.get(), &Core::aboutToDisconnect);
        QTest::qWait(0); // dispatch the first timer
        QVERIFY(!core->connected());
        QVERIFY(!core->pipewire());
        core.reset();
        // Even a connection which never completed would signal teardown.
        QCOMPARE(disconnects.count(), 0);
    }
};

QTEST_GUILESS_MAIN(NoGlibTest)
#include "noglib.moc"
