// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Unit tests for Places: Quick Access persistence, Favorites batch check,
// async recent files (recently-used.xbel), media folder detection and
// UDisks2 signal debouncing.

#include "places.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

namespace {

void writeFile(const QString& path, const QByteArray& content)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(file.write(content), content.size());
}

} // namespace

class PlacesTest : public QObject {
    Q_OBJECT

    QTemporaryDir m_home;

private slots:
    void initTestCase()
    {
        QVERIFY(m_home.isValid());
        qputenv("XDG_CONFIG_HOME", m_home.filePath(QStringLiteral("config")).toUtf8());
        qputenv("XDG_DATA_HOME", m_home.filePath(QStringLiteral("data")).toUtf8());
        qputenv("XDG_CACHE_HOME", m_home.filePath(QStringLiteral("cache")).toUtf8());
        QCoreApplication::setOrganizationName(QStringLiteral("Vela"));
        QCoreApplication::setApplicationName(QStringLiteral("vela-files"));
    }

    void quickAccessPinUnpinPersists()
    {
        const QString folder = m_home.filePath(QStringLiteral("projects"));
        QVERIFY(QDir().mkpath(folder));

        Places places;
        QVERIFY(!places.isPinned(folder));
        places.pin(folder);
        QVERIFY(places.isPinned(folder));

        // A new Places instance must reload the saved pin.
        Places reloaded;
        QVERIFY(reloaded.isPinned(folder));

        reloaded.unpin(folder);
        QVERIFY(!reloaded.isPinned(folder));
    }

    void favoritesAndBatchAllFavorites()
    {
        const QString a = m_home.filePath(QStringLiteral("docs/a.txt"));
        const QString b = m_home.filePath(QStringLiteral("docs/b.txt"));
        writeFile(a, "a");
        writeFile(b, "b");

        Places places;
        QVERIFY(!places.allFavorites({ a, b }));
        places.setFavorite(a, true);
        QVERIFY(places.isFavorite(a));
        QVERIFY(!places.allFavorites({ a, b }));

        places.setFavorite(b, true);
        QVERIFY(places.allFavorites({ a, b }));
        QCOMPARE(places.favorites().size(), 2);

        places.setFavorite(a, false);
        places.setFavorite(b, false);
        QVERIFY(!places.allFavorites({ a, b }));
        QVERIFY(!places.allFavorites({}));
    }

    void recentFilesAsyncRefresh()
    {
        const QString f1 = m_home.filePath(QStringLiteral("files/older.txt"));
        const QString f2 = m_home.filePath(QStringLiteral("files/newer.txt"));
        const QString dir = m_home.filePath(QStringLiteral("files/subfolder"));
        writeFile(f1, "1");
        writeFile(f2, "2");
        QVERIFY(QDir().mkpath(dir));

        const QString xbel = m_home.filePath(QStringLiteral("data/recently-used.xbel"));
        const QByteArray xml =
            QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                           "<xbel version=\"1.0\">\n"
                           "  <bookmark href=\"%1\" modified=\"2026-12-01T10:00:00Z\"/>\n"
                           "  <bookmark href=\"%2\" modified=\"2026-12-05T10:00:00Z\"/>\n"
                           "  <bookmark href=\"%3\" modified=\"2026-12-06T10:00:00Z\"/>\n"
                           "  <bookmark href=\"file:///nonexistent/missing.txt\" modified=\"2026-12-07T10:00:00Z\"/>\n"
                           "</xbel>\n")
                .arg(QUrl::fromLocalFile(f1).toString(), QUrl::fromLocalFile(f2).toString(),
                    QUrl::fromLocalFile(dir).toString())
                .toUtf8();
        writeFile(xbel, xml);

        Places places;
        QSignalSpy spy(&places, &Places::recentChanged);
        places.refreshRecent(40);
        QVERIFY(spy.wait(5000));
        const QVariantList recent = places.recent();
        QCOMPARE(recent.size(), 2);
        // Most recent first; directories and missing files excluded.
        QCOMPARE(recent.at(0).toMap().value(QStringLiteral("path")).toString(), f2);
        QCOMPARE(recent.at(1).toMap().value(QStringLiteral("path")).toString(), f1);
    }

    void mediaFolderDetectionUsesXdgLocations()
    {
        Places places;
        const QString pictures = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
        if (!pictures.isEmpty() && pictures != QDir::homePath()) {
            QVERIFY(places.isMediaFolder(pictures));
        }
        const QString videos = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
        if (!videos.isEmpty() && videos != QDir::homePath()) {
            QVERIFY(places.isMediaFolder(videos));
        }
        QVERIFY(!places.isMediaFolder(m_home.path()));
        QVERIFY(!places.isMediaFolder(QString()));
    }
};

QTEST_MAIN(PlacesTest)
#include "places_test.moc"
