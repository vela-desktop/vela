// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "windowpreviews.h"

#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QSignalSpy>
#include <QTest>

#include <memory>

class Capture : public QObject, private PreviewPool::Backend {
    Q_OBJECT

public:
    QStringList started;
    QList<quint64> tokens;
    QList<quint64> cancelled;
    PreviewPool pool { *this };

    bool startPreview(quint64 token, const QString& id, bool) override
    {
        started.append(id);
        tokens.append(token);
        return id != QStringLiteral("missing");
    }

    void cancelPreview(quint64 token) noexcept override { cancelled.append(token); }

    Q_INVOKABLE QObject* previews(QObject* owner, const QStringList& ids, const QStringList& screens)
    {
        return pool.open(owner, ids, screens);
    }

    void deliver(quint64 token, int width = 8)
    {
        QImage photo(width, 6, QImage::Format_RGB32);
        photo.fill(Qt::green);
        pool.complete(token, photo);
    }
};

class CountingProvider : public ThumbnailProvider {
public:
    using ThumbnailProvider::ThumbnailProvider;
    QStringList reads;

    QImage requestImage(const QString& id, QSize* size, const QSize& requested) override
    {
        reads.append(id);
        return ThumbnailProvider::requestImage(id, size, requested);
    }
};

class WindowPreviewsTest : public QObject {
    Q_OBJECT

private slots:
    void oneReadPerDelegate_data()
    {
        QTest::addColumn<int>("count");
        for (int n : { 10, 50, 100, 200 }) {
            QTest::addRow("%d", n) << n;
        }
    }

    void oneReadPerDelegate()
    {
        QFETCH(int, count);
        Capture capture;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("Capture"), &capture);
        auto* provider = new CountingProvider(&capture.pool);
        engine.addImageProvider(QStringLiteral("thumbnail"), provider);
        QQmlComponent component(&engine);
        component.setData(R"(
            import QtQuick
            Item {
                WindowPreviews { id: photos }
                function open(count) {
                    const ids = []
                    for (let i = 0; i < count; ++i) ids.push("w" + i)
                    cards.model = ids
                    photos.start(ids)
                }
                function close() { photos.close() }
                readonly property int firstWidth: cards.count ? cards.itemAt(0)?.implicitWidth ?? 0 : 0
                Repeater {
                    id: cards
                    delegate: WindowThumbnail {
                        required property string modelData
                        identifier: modelData
                        previews: photos
                    }
                }
            }
        )",
            QUrl::fromLocalFile(QStringLiteral(PREVIEW_QML_DIR "/Probe.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        std::unique_ptr<QObject> panel(component.create());
        QVERIFY(panel);
        QVERIFY(QMetaObject::invokeMethod(panel.get(), "open", Q_ARG(QVariant, count)));
        for (int i = 0; i < count; ++i) {
            QCOMPARE(capture.tokens.size(), qMin(count, i + PreviewPool::limit));
            capture.deliver(capture.tokens.at(i));
            QCOMPARE(provider->reads.size(), i + 1);
            QCOMPARE(provider->reads.last(), QString::number(capture.tokens.at(i)));
        }
        // Keep the entire delegate tree alive, like a hidden shell panel.
        QVERIFY(QMetaObject::invokeMethod(panel.get(), "close"));
        for (quint64 token : std::as_const(capture.tokens)) {
            QVERIFY(capture.pool.image(token).isNull());
        }
        auto* other = capture.pool.open(this, { "w0" }, {});
        capture.deliver(capture.tokens.last());
        QVERIFY(!capture.pool.image(capture.tokens.last()).isNull());
        QCOMPARE(provider->reads.size(), count);
        other->close();

        // The chooser can reopen on the same output with a different image.
        QVERIFY(QMetaObject::invokeMethod(panel.get(), "open", Q_ARG(QVariant, 1)));
        capture.deliver(capture.tokens.last(), 24);
        QCOMPARE(provider->reads.size(), count + 1);
        QCOMPARE(panel->property("firstWidth").toInt(), 24);
        QVERIFY(QMetaObject::invokeMethod(panel.get(), "close"));
    }

    void shareOnlyInFlight()
    {
        Capture capture;
        auto* a = capture.pool.open(this, { "a", "a", "" }, {});
        QObject owner;
        auto* b = capture.pool.open(&owner, { "a" }, {});
        QCOMPARE(capture.started.size(), 1);
        QCOMPARE(a->frame("a"), b->frame("a"));
        a->close();
        QVERIFY(capture.cancelled.isEmpty());
        capture.deliver(1);
        auto* c = capture.pool.open(this, { "a" }, {});
        QCOMPARE(capture.started.size(), 2);
        QVERIFY(b->frame("a") != c->frame("a"));
        c->close();
        QCOMPARE(capture.cancelled, QList<quint64> { 2 });
        capture.deliver(2);
        QVERIFY(capture.pool.image(2).isNull());
        QVERIFY(!capture.pool.image(1).isNull());
    }

    void lateResultsAndOwnerDestruction()
    {
        Capture capture;
        {
            QObject owner;
            capture.pool.open(&owner, { "missing", "a", "b", "c", "d", "gone", "e", "f" }, {});
            capture.pool.forget("gone");
            capture.pool.forget("a");
            QCOMPARE(capture.started.last(), QStringLiteral("e"));
            capture.deliver(2);
            QVERIFY(capture.pool.image(2).isNull());
            capture.pool.complete(3, {});
            QCOMPARE(capture.started.last(), QStringLiteral("f"));
        }
        QCOMPARE(capture.cancelled.size(), 5);
        QVERIFY(!capture.started.contains("gone"));
    }

    void destructionDefersWorkForTheOtherPanel()
    {
        Capture capture;
        QObject other;
        {
            QObject transient;
            {
                QObject first;
                capture.pool.open(&first, { "a", "b", "c", "d" }, {});
                capture.pool.open(&transient, { "abandoned" }, {});
                capture.pool.open(&other, { "e" }, {});
            }
            QCOMPARE(capture.cancelled.size(), 4);
            QCOMPARE(capture.started.size(), 4);
        }
        // The second panel disappeared before the queued dispatch ran.
        QTRY_COMPARE(capture.started.size(), 5);
        QCOMPARE(capture.started.last(), QStringLiteral("e"));
    }

    void onlyLiveChoosersCountSharedScreens()
    {
        Capture capture;
        auto* a = capture.pool.open(this, {}, { "screen:1", "screen:2" });
        auto* b = capture.pool.open(this, {}, { "screen:1", "screen:2" });
        QSignalSpy first(a, &PreviewSession::screensReady);
        QSignalSpy second(b, &PreviewSession::screensReady);
        capture.deliver(1);
        QCOMPARE(second.size(), 0);
        a->close();
        capture.deliver(2);
        QCOMPARE(first.size(), 0);
        QCOMPARE(second.size(), 1);
        b->close();
    }

    void chooserDeadline()
    {
        Capture capture;
        auto* a = capture.pool.open(this, { "a", "b", "c" }, {});
        auto* chooser = capture.pool.open(this, { "window" }, { "screen:1", "screen:2", "screen:3" });
        QSignalSpy ready(chooser, &PreviewSession::screensReady);
        const quint64 first = capture.tokens.last();
        capture.deliver(first);
        const quint64 pending = capture.tokens.last();
        QCOMPARE(ready.size(), 0);
        chooser->finishScreens();
        a->close();
        QCOMPARE(capture.started.size(), 6);
        QCOMPARE(capture.started.last(), QStringLiteral("window"));
        QVERIFY(!capture.pool.image(first).isNull());
        capture.deliver(pending);
        QVERIFY(capture.pool.image(pending).isNull());
        chooser->close();
        auto* next = capture.pool.open(this, {}, { "screen:1" });
        QSignalSpy nextReady(next, &PreviewSession::screensReady);
        capture.deliver(capture.tokens.last());
        QCOMPARE(nextReady.size(), 1);
        next->close();
    }

    void stalledCapturesReleaseTheirSlots()
    {
        Capture capture;
        auto* session = capture.pool.open(this, { "a", "b", "c", "d", "e" }, {});
        QTRY_COMPARE_WITH_TIMEOUT(capture.started.size(), 5, 4000);
        QVERIFY(!capture.cancelled.isEmpty());
        session->close();
    }
};

QTEST_MAIN(WindowPreviewsTest)
#include "windowpreviews_test.moc"
