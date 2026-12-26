// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Tests of the catalogue of Settings' pages (common/src/settingscatalog.h),
// which Settings and Start's search share: every page Settings has is in it,
// with its file, and everything it points to exists.
//
//   ctest --test-dir build -R settingscatalog

#include "settingscatalog.h"

#include <QDir>
#include <QSet>
#include <QTest>

class SettingsCatalogTest : public QObject {
    Q_OBJECT

private slots:
    // Each page has its QML file, and each page file of Settings a page:
    // `vela-settings --page` accepts exactly what the catalogue lists.
    void pagesMatchSettingsFiles()
    {
        const QDir dir(QStringLiteral(SETTINGS_PAGES_DIR));
        QVERIFY(dir.exists());
        QSet<QString> files;
        const QStringList pageFiles = dir.entryList({ QStringLiteral("*Page.qml") }, QDir::Files);
        for (const QString& file : pageFiles) {
            files.insert(file);
        }
        QSet<QString> listed;
        QSet<QString> ids;
        for (const SettingsCatalog::Page& page : SettingsCatalog::pages()) {
            const QString id = QString::fromLatin1(page.id);
            QVERIFY2(!ids.contains(id), qPrintable(id));
            ids.insert(id);
            QVERIFY2(files.contains(QString::fromLatin1(page.file)), page.file);
            listed.insert(QString::fromLatin1(page.file));
            QVERIFY2(*page.title, page.id);
            QVERIFY2(*page.icon, page.id);
            QCOMPARE(page.needsTouchscreen, id == QLatin1String("touch") || id == QLatin1String("touchscreen"));
        }
        QCOMPARE(listed, files);
    }

    void parentsAndEntriesExist()
    {
        for (const SettingsCatalog::Page& page : SettingsCatalog::pages()) {
            if (*page.parent) {
                QVERIFY2(SettingsCatalog::page(QLatin1StringView(page.parent)), page.id);
            }
        }
        QVERIFY(!SettingsCatalog::entries().empty());
        QSet<QString> searched;
        for (const SettingsCatalog::Entry& entry : SettingsCatalog::entries()) {
            const SettingsCatalog::Page* page = SettingsCatalog::page(QLatin1StringView(entry.page));
            QVERIFY2(page && page->searchable, entry.page);
            QVERIFY2(*entry.text, entry.page);
            searched.insert(QString::fromLatin1(entry.page));
        }
        // Every page that can be searched is found by something, Home aside.
        for (const SettingsCatalog::Page& page : SettingsCatalog::pages()) {
            if (page.searchable && QLatin1StringView(page.id) != QLatin1StringView("home")) {
                QVERIFY2(searched.contains(QString::fromLatin1(page.id)), page.id);
            }
        }
    }

    void location()
    {
        QCOMPARE(SettingsCatalog::location(u"night-light"), QStringLiteral("System › Display"));
        QCOMPARE(SettingsCatalog::location(u"display"), QStringLiteral("System"));
        QCOMPARE(SettingsCatalog::location(u"system"), QString());
        QCOMPARE(SettingsCatalog::location(u"no-such-page"), QString());
        QVERIFY(!SettingsCatalog::page(u"no-such-page"));
    }
};

QTEST_GUILESS_MAIN(SettingsCatalogTest)
#include "settingscatalog.moc"
