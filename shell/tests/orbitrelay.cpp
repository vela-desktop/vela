// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "orbitrelay.h"

#include <QTest>

class OrbitRelayTest : public QObject {
    Q_OBJECT

private slots:
    void explicitCopy()
    {
        OrbitRelay relay;
        QVERIFY(!relay.holdText("private"));
        relay.setEnabled(true);
        QVERIFY(relay.holdText("first\nsecond"));
        QVERIFY(!relay.available());
        QVERIFY(!relay.holdText("replacement"));
        const uint drag = relay.generation();
        QCOMPARE(relay.mimeData().value("text/plain").toString(), "first\nsecond");
        QCOMPARE(relay.fileCount(), 0);
        relay.remove(drag);
        QVERIFY(relay.available());
        QVERIFY(relay.mimeData().isEmpty());
    }

    void files()
    {
        OrbitRelay relay;
        relay.setEnabled(true);
        const QUrl a = QUrl::fromLocalFile("/tmp/one two.txt");
        const QUrl b = QUrl::fromLocalFile("/tmp/notes#3");
        QVERIFY(relay.holdFiles({ a, b }));
        QCOMPARE(relay.fileCount(), 2);
        QCOMPARE(relay.fileName(), "one two.txt");
        QCOMPARE(relay.mimeData().keys(), QStringList { "text/uri-list" });
        QCOMPARE(
            relay.mimeData().value("text/uri-list").toString(), "file:///tmp/one%20two.txt\r\nfile:///tmp/notes%233");
        const uint drag = relay.generation();
        relay.setEnabled(false);
        QVERIFY(!relay.available());
        QVERIFY(!relay.holding());
        QVERIFY(relay.fileName().isEmpty());
        QVERIFY(relay.mimeData().isEmpty());
        relay.setEnabled(true);
        QVERIFY(relay.holdText("new"));
        relay.remove(drag);
        QVERIFY(relay.holding());
        relay.clear();
        QVERIFY(relay.available());
    }

    void rejectWholeOffer()
    {
        OrbitRelay relay;
        relay.setEnabled(true);
        QVERIFY(!relay.holdText(""));
        QVERIFY(!relay.holdText(QString(32769, u'a')));
        QVERIFY(!relay.holdText(QStringLiteral("a\0b")));
        QVERIFY(!relay.holdFiles({}));
        const QUrl local = QUrl::fromLocalFile("/tmp/a");
        QVERIFY(!relay.holdFiles(QList<QUrl>(17, local)));
        for (const char* bad : { "file:relative", "https://example.org", "file://elsewhere/tmp/a",
                 "file:///tmp/a#anchor", "file:///tmp/a?query", "file:///tmp/a%00b" }) {
            QVERIFY2(!relay.holdFiles({ local, QUrl(QString::fromLatin1(bad)) }), bad);
            QVERIFY(relay.available());
            QVERIFY(relay.mimeData().isEmpty());
        }
    }
};

QTEST_GUILESS_MAIN(OrbitRelayTest)
#include "orbitrelay.moc"
