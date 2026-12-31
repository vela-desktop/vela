// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "quickitems.h"

#include <QImage>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

class QuickItemsTest : public QObject {
    Q_OBJECT

private slots:
    void onlyLoadedPicturesCount()
    {
        QTemporaryDir directory;
        const QString file = directory.filePath(QStringLiteral("picture.png"));
        QImage picture(8, 8, QImage::Format_RGB32);
        picture.fill(Qt::blue);
        QVERIFY(picture.save(file));

        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(R"(
            import QtQuick
            Item {
                Image { objectName: "picture" }
                Loader { sourceComponent: Item {} }
                Item {
                    property int status: Image.Ready
                    property real paintedWidth: 8
                    property real paintedHeight: 8
                }
            }
        )",
            QUrl());
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto* image = root->findChild<QQuickItem*>(QStringLiteral("picture"));
        QVERIFY(image);
        const auto items = root->findChildren<QQuickItem*>(Qt::FindDirectChildrenOnly);
        QCOMPARE(items.size(), 3);
        for (auto* item : items) {
            QVERIFY(!vela::quick::isReadyImage(item));
        }
        QVERIFY(image->setProperty("source", QUrl::fromLocalFile(file)));
        QTRY_VERIFY(vela::quick::isReadyImage(image));
        QVERIFY(image->setProperty("source", QUrl()));
        QVERIFY(!vela::quick::isReadyImage(image));
    }
};

QTEST_MAIN(QuickItemsTest)
#include "quickitems_test.moc"
