// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "archive.h"

#include <QDir>
#include <QFile>
#include <QMap>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include <optional>

using namespace Qt::StringLiterals;
using namespace vela::secrets;

class ArchiveTest : public QObject {
    Q_OBJECT

    std::optional<QTemporaryDir> home;

    static bool fixture(const QString& path)
    {
        QFile file(path);
        return file.open(QIODevice::NewOnly | QIODevice::WriteOnly) && file.write("{}") == 2;
    }

    static void unavailable(const QString& id)
    {
        const auto sources = listArchives();
        for (const auto& row : sources) QVERIFY(row.toObject().value(u"id").toString() != id);
        int skipped = 0;
        int failed = 0;
        bool copied = false;
        const auto copy = [&](const ImportMetadata&, QByteArrayView) {
            copied = true;
            return false;
        };
        QCOMPARE(readArchive(id, "fixture", nullptr, copy, skipped, failed), ArchiveResult::Unavailable);
        QVERIFY(!copied);
        QCOMPARE(skipped, 0);
        QCOMPARE(failed, 0);
    }

private slots:
    void init()
    {
        home.emplace();
        QVERIFY(home->isValid());
        QVERIFY(qputenv("XDG_DATA_HOME", QFile::encodeName(home->path())));
        QCOMPARE(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation), home->path());
        // Even a regression in ID matching must not start a private bus.
        QVERIFY(qputenv("VELA_IMPORT_RUNTIME", QFile::encodeName(home->filePath(u"absent"_s))));
    }

    void missingAndUnknown()
    {
        QVERIFY(listArchives().isEmpty());
        unavailable({});
        QVERIFY(QDir(home->path()).mkdir(u"kwalletd"_s));
        QVERIFY(fixture(home->filePath(u"kwalletd/example.kwl.bak"_s)));
        QVERIFY(fixture(home->filePath(u"kwalletd/example.salt"_s)));
        const auto outside = home->filePath(u"outside.kwl"_s);
        QVERIFY(fixture(outside));
        QVERIFY(listArchives().isEmpty());
        unavailable(u"../outside.kwl"_s);
        unavailable(outside);
    }

    void distinctSources()
    {
        QVERIFY(QDir(home->path()).mkdir(u"kwalletd"_s));
        QVERIFY(QDir(home->path()).mkdir(u"keyrings"_s));
        QVERIFY(fixture(home->filePath(u"kwalletd/example.v2.kwl"_s)));
        QVERIFY(fixture(home->filePath(u"keyrings/example.v2.keyring"_s)));
        const auto rows = listArchives();
        QCOMPARE(rows.size(), 2);
        QCOMPARE(listArchives(), rows);
        QMap<QString, QString> ids;
        for (const auto& row : rows) {
            const auto source = row.toObject();
            QCOMPARE(source.value(u"name").toString(), u"example.v2"_s);
            ids.insert(source.value(u"kind").toString(), source.value(u"id").toString());
        }
        QVERIFY(!ids.value(u"gnome"_s).isEmpty());
        QVERIFY(!ids.value(u"kwallet"_s).isEmpty());
        QVERIFY(ids.value(u"gnome"_s) != ids.value(u"kwallet"_s));
    }

    void linkedDirectory()
    {
        const auto dir = home->filePath(u"elsewhere"_s);
        QVERIFY(QDir().mkdir(dir));
        QVERIFY(fixture(dir + u"/example.keyring"_s));
        QVERIFY(QFile::link(dir, home->filePath(u"keyrings"_s)));
        QVERIFY(listArchives().isEmpty());
    }

    void fileBoundaries_data()
    {
        QTest::addColumn<QString>("suffix");
        QTest::newRow("gnome") << u".keyring"_s;
        QTest::newRow("wallet") << u".kwl"_s;
        QTest::newRow("salt") << u".salt"_s;
        QTest::newRow("attributes") << u"_attributes.json"_s;
    }

    void fileBoundaries()
    {
        QFETCH(QString, suffix);
        const auto folder = suffix == u".keyring" ? u"keyrings"_s : u"kwalletd"_s;
        QVERIFY(QDir(home->path()).mkdir(folder));
        const auto base = home->filePath(folder + u"/example"_s);
        const bool sidecar = suffix == u".salt" || suffix == u"_attributes.json";
        if (sidecar) QVERIFY(fixture(base + u".kwl"_s));
        const auto path = base + suffix;
        QVERIFY(fixture(path));
        const auto rows = listArchives();
        QCOMPARE(rows.size(), 1);
        const auto selected = rows.first().toObject().value(u"id").toString();
        QVERIFY(!selected.isEmpty());

        // Keep the original inode alive while replacing it with identical bytes.
        const auto old = home->filePath(u"old"_s);
        QVERIFY(QFile::rename(path, old));
        QCOMPARE(listArchives().size(), sidecar ? 1 : 0);
        unavailable(selected);
        QVERIFY(fixture(path));
        QCOMPARE(listArchives().size(), 1);
        unavailable(selected);
        QVERIFY(QFile::resize(path, 0));
        QVERIFY(listArchives().isEmpty());
        constexpr qint64 limit = 32 * 1024 * 1024;
        QVERIFY(QFile::resize(path, limit));
        QCOMPARE(listArchives().size(), 1);
        QVERIFY(QFile::resize(path, limit + 1));
        QVERIFY(listArchives().isEmpty());
        QVERIFY(QFile::remove(path));
        QVERIFY(QFile::link(old, path));
        QVERIFY(listArchives().isEmpty());
    }
};

QTEST_GUILESS_MAIN(ArchiveTest)
#include "archive_test.moc"
