// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The date formats (dates.h): the language's order, the user's, and patterns
// without a year or a weekday that leave nothing behind.

#include "dates.h"

#include <QDirIterator>
#include <QFile>
#include <QRegularExpression>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using vela::dates::Formats;
using vela::dates::formats;

class DatesTest : public QObject {
    Q_OBJECT

private slots:
    void reads_data()
    {
        QTest::addColumn<QString>("locale");
        QTest::addColumn<QString>("order");
        QTest::addColumn<QStringList>("expected"); // numeric, narrow, full, without year, written
        const auto add = [](const char* locale, const char* order, const QStringList& expected) {
            QTest::addRow("%s %s", locale, order)
                << QString::fromLatin1(locale) << QString::fromLatin1(order) << expected;
        };
        add("en_US", "", { "3/5/2026", "3/5", "Thursday, March 5, 2026", "Thursday, March 5", "March 5, 2026" });
        add("en_GB", "", { "05/03/2026", "05/03", "Thursday, 5 March 2026", "Thursday, 5 March", "5 March 2026" });
        add("en_001", "", { "05/03/2026", "05/03", "Thursday, 5 March 2026", "Thursday, 5 March", "5 March 2026" });
        add("it_IT", "", { "05/03/2026", "05/03", "giovedì 5 marzo 2026", "giovedì 5 marzo", "5 marzo 2026" });
        add("de_DE", "", { "05.03.2026", "05.03", "Donnerstag, 5. März 2026", "Donnerstag, 5. März", "5. März 2026" });
        add("fr_FR", "", { "05/03/2026", "05/03", "jeudi 5 mars 2026", "jeudi 5 mars", "5 mars 2026" });
        add("es_ES", "",
            { "5/3/2026", "5/3", "jueves, 5 de marzo de 2026", "jueves, 5 de marzo", "5 de marzo de 2026" });
        add("pt_BR", "",
            { "05/03/2026", "05/03", "quinta-feira, 5 de março de 2026", "quinta-feira, 5 de março",
                "5 de março de 2026" });
        // Not translated yet: the year first, in the middle, with words of its own.
        add("ja_JP", "", { "2026/03/05", "03/05", "2026年3月5日木曜日", "3月5日木曜日", "2026年3月5日" });
        add("lv_LV", "",
            { "05.03.2026", "05.03", "ceturtdiena, 2026. gada 5. marts", "ceturtdiena, 5. marts",
                "2026. gada 5. marts" });
        // The choice; the words follow it where the language has both orders.
        add("en_US", "dmy", { "05/03/2026", "05/03", "Thursday, 5 March 2026", "Thursday, 5 March", "5 March 2026" });
        add("en_GB", "mdy", { "03/05/2026", "03/05", "Thursday, March 5, 2026", "Thursday, March 5", "March 5, 2026" });
        add("en_US", "ymd", { "2026-03-05", "03-05", "Thursday, March 5, 2026", "Thursday, March 5", "March 5, 2026" });
        add("it_IT", "mdy", { "03/05/2026", "03/05", "giovedì 5 marzo 2026", "giovedì 5 marzo", "5 marzo 2026" });
    }

    void reads()
    {
        QFETCH(QString, locale);
        QFETCH(QString, order);
        QFETCH(QStringList, expected);
        const QLocale language(locale);
        const Formats f = formats(order, language);
        QStringList shown;
        for (const QString& pattern : { f.numeric, f.numericDayMonth, f.full, f.fullDayMonth, f.written }) {
            shown.append(language.toString(QDate(2026, 3, 5), pattern));
        }
        QCOMPARE(shown, expected);
    }

    // Languages arrive from Weblate without a change here.
    void everyLocale()
    {
        static const QRegularExpression literal(QStringLiteral("'[^']*'"));
        const auto fields = [](QString pattern) { return pattern.remove(literal); };
        const auto locales = QLocale::matchingLocales(QLocale::AnyLanguage, QLocale::AnyScript, QLocale::AnyTerritory);
        QVERIFY(locales.size() > 100);
        for (const QLocale& locale : locales) {
            const Formats f = formats(QString(), locale);
            const QByteArray name = locale.bcp47Name().toUtf8();
            QVERIFY2(fields(f.numeric).count(u'y') == 4, name);
            for (const QString& pattern : { f.numericDayMonth, f.fullDayMonth }) {
                const QString plain = fields(pattern);
                QVERIFY2(!plain.contains(u'y') && plain.contains(u'd') && plain.contains(u'M'), name);
                QVERIFY2(!QStringLiteral("/-,").contains(pattern.back()), name);
                QVERIFY2(!QStringLiteral("/-,.").contains(pattern.front()), name);
                QVERIFY2(pattern.count(u'\'') % 2 == 0, name);
            }
            QVERIFY2(!fields(f.written).contains(QLatin1String("ddd")), name);
            QVERIFY2(fields(f.written).contains(u'd') && fields(f.written).contains(u'y'), name);
            QVERIFY2(!fields(f.monthYear).contains(u'd') && fields(f.monthYear).contains(u'M')
                    && fields(f.monthYear).contains(u'y'),
                name);
            QVERIFY2(f.monthYear.count(u'\'') % 2 == 0, name);
            QVERIFY2(f.numericTime.startsWith(f.numeric) || f.numericTime.contains(f.numeric), name);
        }
    }

    // dates.h stays the only place: no program holds a date pattern of its
    // own or takes the language's directly.
    void onlyPlace()
    {
        static const QRegularExpression pattern(QStringLiteral(
            "[\"'](d{1,4}|M{1,4})[^\"'A-Za-z]{1,3}(d{1,4}|M{1,4})\\b"
            "|[dD]ate(Time)?Format\\((Locale|QLocale)::?|toLocaleDateString|toLocaleString\\([^)]*\\)?, *Locale\\."
            "|toString\\([^;]*QLocale::(Short|Long)Format"));
        const QDir root(QStringLiteral(SOURCE_ROOT));
        int read = 0;
        for (const char* directory : { "common", "shell", "settings", "explorer", "lock", "polkit" }) {
            QDirIterator files(root.filePath(QLatin1String(directory)), { "*.qml", "*.cpp", "*.h", "*.js" },
                QDir::Files, QDirIterator::Subdirectories);
            while (files.hasNext()) {
                const QString path = files.next();
                if (path.contains(QLatin1String("/tests/")) || path.contains(QLatin1String("/common/src/dates."))) {
                    continue;
                }
                QFile file(path);
                QVERIFY2(file.open(QIODevice::ReadOnly), qPrintable(path));
                const QStringList lines = QString::fromUtf8(file.readAll()).split(u'\n');
                ++read;
                for (qsizetype i = 0; i < lines.size(); ++i) {
                    QVERIFY2(!pattern.match(lines.at(i)).hasMatch(),
                        qPrintable(QStringLiteral("%1:%2 has a date format of its own: use Dates (dates.h)")
                                       .arg(path)
                                       .arg(i + 1)));
                }
            }
        }
        QVERIFY(read > 100);
    }

    void choice()
    {
        QTemporaryDir directory;
        QSettings settings(directory.filePath(QStringLiteral("shell.conf")), QSettings::IniFormat);
        QCOMPARE(vela::dates::chosenOrder(settings), QString());
        settings.setValue(QStringLiteral("clock/date"), QStringLiteral("dd/MM"));
        QCOMPARE(vela::dates::chosenOrder(settings), QString());
        settings.setValue(QStringLiteral("clock/date"), QStringLiteral("ymd"));
        QCOMPARE(vela::dates::chosenOrder(settings), QStringLiteral("ymd"));

        const QLocale before;
        QLocale::setDefault(QLocale(QStringLiteral("en_US")));
        auto* dates = vela::dates::Dates::instance();
        dates->refresh(settings);
        QCOMPARE(dates->numeric(), QStringLiteral("yyyy-MM-dd"));
        QSignalSpy changed(dates, &vela::dates::Dates::changed);
        dates->refresh(settings);
        QCOMPARE(changed.count(), 0);
        settings.remove(QStringLiteral("clock/date"));
        dates->refresh(settings);
        QCOMPARE(dates->numeric(), QStringLiteral("M/d/yyyy"));
        // The language alone changes it too.
        QLocale::setDefault(QLocale(QStringLiteral("it_IT")));
        dates->refresh(settings);
        QCOMPARE(dates->numeric(), QStringLiteral("dd/MM/yyyy"));
        QCOMPARE(changed.count(), 2);
        // Switching between two locales with identical pattern strings still
        // notifies listeners so localized month/weekday names rebuild.
        QLocale::setDefault(QLocale(QStringLiteral("fr_FR")));
        dates->refresh(settings);
        QCOMPARE(dates->numeric(), QStringLiteral("dd/MM/yyyy"));
        QCOMPARE(changed.count(), 3);
        // Year-first and day-first locales preserve their monthYear order.
        const QLocale en(QStringLiteral("en_US"));
        QCOMPARE(en.toString(QDate(2026, 3, 5), formats(QString(), en).monthYear), QStringLiteral("March 2026"));
        const QLocale it(QStringLiteral("it_IT"));
        QCOMPARE(it.toString(QDate(2026, 3, 5), formats(QString(), it).monthYear), QStringLiteral("marzo 2026"));
        const QLocale ja(QStringLiteral("ja_JP"));
        QCOMPARE(ja.toString(QDate(2026, 3, 5), formats(QString(), ja).monthYear), QStringLiteral("2026年3月"));
        const QLocale hu(QStringLiteral("hu_HU"));
        QCOMPARE(hu.toString(QDate(2026, 3, 5), formats(QString(), hu).monthYear), QStringLiteral("2026. március"));
        QLocale::setDefault(before);
    }
};

QTEST_GUILESS_MAIN(DatesTest)
#include "dates_test.moc"
