// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Tests of the apps Start has seen (knownapps.h, docs/start-menu.md §5.6):
// the first time nothing is new, then apps that appear are; launching or
// three openings of Start end it; the file survives a restart, is written
// in batches and atomically, and a damaged file marks nothing.
//
//   ctest --test-dir build -R knownapps

#include "knownapps.h"

#include <QFile>
#include <QTemporaryDir>
#include <QTest>

namespace {

QSet<QString> ids(std::initializer_list<const char*> list)
{
    QSet<QString> out;
    for (const char* id : list) {
        out.insert(QString::fromLatin1(id));
    }
    return out;
}

} // namespace

class KnownAppsTest : public QObject {
    Q_OBJECT

private slots:
    void firstTimeNothingIsNew()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("known-apps"));
        KnownApps known(path);
        known.update(ids({ "a.desktop", "b.desktop" }));
        QVERIFY(!known.isNew(QStringLiteral("a.desktop")));
        QVERIFY(QFile::exists(path)); // written at once: the next start compares with it
        known.update(ids({ "a.desktop", "b.desktop", "c.desktop" }));
        QVERIFY(known.isNew(QStringLiteral("c.desktop")));
        QVERIFY(known.writePending()); // later, not per change
    }

    void newUntilLaunchedOrSeenThreeTimes()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("known-apps"));
        {
            KnownApps known(path);
            known.update(ids({ "a.desktop" }));
        }
        KnownApps known(path);
        known.update(ids({ "a.desktop", "b.desktop", "c.desktop" }));
        QVERIFY(!known.isNew(QStringLiteral("a.desktop")));
        QVERIFY(known.isNew(QStringLiteral("b.desktop")));
        known.launched(QStringLiteral("b.desktop"));
        QVERIFY(!known.isNew(QStringLiteral("b.desktop")));
        for (int i = 1; i < KnownApps::opensWhileNew; ++i) {
            known.startOpened();
            QVERIFY(known.isNew(QStringLiteral("c.desktop")));
        }
        known.startOpened();
        QVERIFY(!known.isNew(QStringLiteral("c.desktop")));
    }

    // A restart keeps what is new and how often Start was opened since.
    void survivesARestart()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("known-apps"));
        {
            KnownApps known(path);
            known.update(ids({ "a.desktop" }));
            known.update(ids({ "a.desktop", "b.desktop" }));
            known.startOpened();
        } // written when the shell exits
        KnownApps known(path);
        QVERIFY(known.isNew(QStringLiteral("b.desktop")));
        known.startOpened();
        QVERIFY(known.isNew(QStringLiteral("b.desktop")));
        known.startOpened();
        QVERIFY(!known.isNew(QStringLiteral("b.desktop")));
        // Uninstalled: forgotten, and new again if it comes back.
        known.update(ids({ "a.desktop" }));
        known.update(ids({ "a.desktop", "b.desktop" }));
        QVERIFY(known.isNew(QStringLiteral("b.desktop")));
        // An empty catalogue (unreadable directories) changes nothing.
        known.update({});
        QVERIFY(known.isNew(QStringLiteral("b.desktop")));
    }

    void damagedFile()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("known-apps"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("# comment\na.desktop\nb.desktop\tnope\nbad/id\nc.desktop\t1\nd.desktop\t1\t2\n\n");
        file.close();
        KnownApps known(path);
        QVERIFY(!known.isNew(QStringLiteral("a.desktop")));
        QVERIFY(!known.isNew(QStringLiteral("b.desktop"))); // a bad number: known, not new
        QVERIFY(known.isNew(QStringLiteral("c.desktop")));
        known.update(ids({ "a.desktop", "b.desktop", "c.desktop", "d.desktop", "e.desktop" }));
        QVERIFY(!known.isNew(QStringLiteral("b.desktop"))); // still known after the update
        QVERIFY(known.isNew(QStringLiteral("e.desktop")));
        QVERIFY(known.isNew(QStringLiteral("c.desktop")));
        // Three fields: not a record, so d.desktop is found as a new app.
        QVERIFY(known.isNew(QStringLiteral("d.desktop")));
        known.flush();
        QFile written(path);
        QVERIFY(written.open(QIODevice::ReadOnly));
        const QByteArray text = written.readAll();
        QVERIFY(!text.contains("bad/id"));
        QVERIFY(text.contains("d.desktop\t0\n"));
        QVERIFY(!text.contains("d.desktop\t1"));
        QVERIFY(text.contains("e.desktop\t0\n"));

        // Too large: ignored, as if it weren't there.
        QFile big(dir.filePath(QStringLiteral("big")));
        QVERIFY(big.open(QIODevice::WriteOnly));
        big.write(QByteArray(2 * 1024 * 1024, 'x'));
        big.close();
        KnownApps fromBig(big.fileName());
        fromBig.update(ids({ "a.desktop" }));
        QVERIFY(!fromBig.isNew(QStringLiteral("a.desktop")));
    }
};

QTEST_GUILESS_MAIN(KnownAppsTest)
#include "knownapps.moc"
