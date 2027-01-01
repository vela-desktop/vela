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
        QString focused = QStringLiteral("editor");
        relay.setOriginProvider([&focused] { return focused; });
        relay.setEnabled(true);
        // A fictional project. Relay transports URLs without touching the files.
        const QUrl a = QUrl::fromLocalFile("/project/one two.txt");
        const QUrl b = QUrl::fromLocalFile("/project/notes#3");
        QVERIFY(relay.holdFiles({ a, b }));
        QCOMPARE(relay.fileCount(), 2);
        focused = QStringLiteral("mail");
        QCOMPARE(relay.origin(), "editor");
        QCOMPARE(relay.fileName(), "one two.txt");
        QCOMPARE(relay.mimeData().keys(), QStringList { "text/uri-list" });
        QCOMPARE(relay.mimeData().value("text/uri-list").toString(),
            "file:///project/one%20two.txt\r\nfile:///project/notes%233");
        const uint drag = relay.generation();
        relay.setEnabled(false);
        QVERIFY(!relay.available());
        QVERIFY(!relay.holding());
        QVERIFY(relay.fileName().isEmpty());
        QVERIFY(relay.origin().isEmpty());
        QVERIFY(relay.mimeData().isEmpty());
        relay.setEnabled(true);
        QVERIFY(relay.holdText("new"));
        QCOMPARE(relay.origin(), "mail");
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
        const QUrl local = QUrl::fromLocalFile("/project/a");
        QVERIFY(!relay.holdFiles(QList<QUrl>(17, local)));
        for (const char* bad : { "file:relative", "https://example.org", "file://elsewhere/project/a",
                 "file:///project/a#anchor", "file:///project/a?query", "file:///project/a%00b" }) {
            QVERIFY2(!relay.holdFiles({ local, QUrl(QString::fromLatin1(bad)) }), bad);
            QVERIFY(relay.available());
            QVERIFY(relay.mimeData().isEmpty());
        }
    }
};

QTEST_GUILESS_MAIN(OrbitRelayTest)
#include "orbitrelay.moc"
