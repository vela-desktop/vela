// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Tests of Start's usage ranking (appusage.h, docs/start-menu.md §4.2):
// halving over time, an order that doesn't depend on when it's computed,
// batched atomic writes, forgetting (uninstalled, faded, turned off,
// cleared) and a damaged file.
//
//   ctest --test-dir build -R appusage      (or build/shell/vela-appusage-test)

#include "appusage.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

namespace {

constexpr qint64 day = 24 * 3600;
constexpr qint64 start = 1'800'000'000; // a fixed "now"

QByteArray read(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool write(const QString& path, const QByteArray& text)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(text) == text.size();
}

} // namespace

class AppUsageTest : public QObject {
    Q_OBJECT

    QTemporaryDir m_dir;
    qint64 m_now = start;

    QString path() const { return m_dir.filePath(QStringLiteral("state/vela/app-usage")); }
    std::function<qint64()> clock()
    {
        return [this] { return m_now; };
    }

private slots:
    void init()
    {
        m_now = start;
        QFile::remove(path());
    }

    void halvesEveryFourteenDays()
    {
        AppUsage usage(path(), clock());
        usage.record(QStringLiteral("kate.desktop"));
        usage.record(QStringLiteral("kate.desktop"));
        QCOMPARE(usage.score(QStringLiteral("kate.desktop")), 2.0);
        m_now += 14 * day;
        QCOMPARE(usage.score(QStringLiteral("kate.desktop")), 1.0);
        m_now += 14 * day;
        QCOMPARE(usage.score(QStringLiteral("kate.desktop")), 0.5);
        usage.record(QStringLiteral("kate.desktop"));
        QCOMPARE(usage.score(QStringLiteral("kate.desktop")), 1.5);
        QCOMPARE(usage.score(QStringLiteral("never.desktop")), 0.0);
    }

    // Each launch is worth more the more recent it is, and the order of two
    // apps doesn't change as time passes without launches.
    void rankOrdersByFrecency()
    {
        AppUsage usage(path(), clock());
        for (int i = 0; i < 3; ++i) {
            usage.record(QStringLiteral("old.desktop"));
        }
        m_now += 30 * day; // three launches a month ago: 3 / 2^(30/14) ≈ 0.68
        usage.record(QStringLiteral("new.desktop")); // one today: 1
        QVERIFY(usage.rank(QStringLiteral("new.desktop")) > usage.rank(QStringLiteral("old.desktop")));
        QVERIFY(usage.score(QStringLiteral("new.desktop")) > usage.score(QStringLiteral("old.desktop")));
        const double before = usage.rank(QStringLiteral("new.desktop")) - usage.rank(QStringLiteral("old.desktop"));
        m_now += 100 * day;
        QCOMPARE(usage.rank(QStringLiteral("new.desktop")) - usage.rank(QStringLiteral("old.desktop")), before);
        QVERIFY(usage.rank(QStringLiteral("never.desktop")) < usage.rank(QStringLiteral("old.desktop")));
    }

    void writesInBatchesNotAtOnce()
    {
        {
            AppUsage usage(path(), clock());
            QSignalSpy changes(&usage, &AppUsage::changed);
            usage.record(QStringLiteral("kate.desktop"));
            QCOMPARE(changes.count(), 1);
            QVERIFY(usage.writePending());
            QVERIFY(!QFile::exists(path())); // nothing on disk yet
            usage.flush();
            QVERIFY(!usage.writePending());
            QVERIFY(QFile::exists(path()));
            usage.record(QStringLiteral("konsole.desktop"));
        } // the rest when it's destroyed (the shell exiting)
        AppUsage again(path(), clock());
        QCOMPARE(again.score(QStringLiteral("kate.desktop")), 1.0);
        QCOMPARE(again.score(QStringLiteral("konsole.desktop")), 1.0);
    }

    void timerWritesAfterTenSeconds()
    {
        AppUsage usage(path(), clock());
        usage.record(QStringLiteral("kate.desktop"));
        QVERIFY(!QFile::exists(path()));
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(path()), 12000);
    }

    void forgetsUninstalledApps()
    {
        AppUsage usage(path(), clock());
        usage.record(QStringLiteral("kate.desktop"));
        usage.record(QStringLiteral("gone.desktop"));
        usage.keepOnly({ QStringLiteral("kate.desktop") });
        QCOMPARE(usage.score(QStringLiteral("gone.desktop")), 0.0);
        QCOMPARE(usage.score(QStringLiteral("kate.desktop")), 1.0);
    }

    void fadedAppsAreDropped()
    {
        {
            AppUsage usage(path(), clock());
            for (int i = 0; i < 40; ++i) {
                usage.record(QStringLiteral("kate.desktop"));
            }
            usage.record(QStringLiteral("rare.desktop"));
        }
        m_now += 5 * 14 * day; // 1/32 < 0.05, 40/32 > 0.05
        AppUsage usage(path(), clock());
        QCOMPARE(usage.score(QStringLiteral("rare.desktop")), 0.0);
        QCOMPARE(usage.score(QStringLiteral("kate.desktop")), 1.25);
        usage.record(QStringLiteral("kate.desktop"));
        usage.flush();
        QVERIFY(!read(path()).contains("rare.desktop"));
    }

    void turnedOffForgetsEverything()
    {
        AppUsage usage(path(), clock());
        usage.record(QStringLiteral("kate.desktop"));
        usage.flush();
        QVERIFY(QFile::exists(path()));
        QSignalSpy changes(&usage, &AppUsage::changed);
        usage.setEnabled(false);
        QCOMPARE(changes.count(), 1);
        QVERIFY(!QFile::exists(path()));
        QCOMPARE(usage.score(QStringLiteral("kate.desktop")), 0.0);
        usage.record(QStringLiteral("kate.desktop"));
        QCOMPARE(usage.score(QStringLiteral("kate.desktop")), 0.0);
        usage.flush();
        QVERIFY(!QFile::exists(path()));
        usage.setEnabled(true);
        usage.record(QStringLiteral("kate.desktop"));
        QCOMPARE(usage.score(QStringLiteral("kate.desktop")), 1.0);
    }

    // "Clear" while the shell runs forgets every launch until then, even
    // one in the same second or with the clock turned back; the same value
    // again (another key of the file changed) does nothing.
    void clearForgetsWhatCameBefore()
    {
        AppUsage usage(path(), clock());
        usage.setClearedAt(0); // the shell starting: never cleared
        usage.record(QStringLiteral("before.desktop"));
        usage.flush();
        const qint64 pressed = m_now; // the launch's second
        usage.setClearedAt(pressed);
        QCOMPARE(usage.score(QStringLiteral("before.desktop")), 0.0);
        QVERIFY(!QFile::exists(path())); // on disk at once
        m_now += 60;
        usage.record(QStringLiteral("after.desktop"));
        usage.setClearedAt(pressed);
        QCOMPARE(usage.score(QStringLiteral("after.desktop")), 1.0);
        usage.setClearedAt(start - day); // pressed again, the clock turned back
        QCOMPARE(usage.score(QStringLiteral("after.desktop")), 0.0);
    }

    // A file from before "Clear" (the shell wasn't running): read, then
    // cleared when the configuration arrives, and written back without the
    // older launches only.
    void clearAppliesToTheFile()
    {
        QVERIFY(QDir().mkpath(QFileInfo(path()).absolutePath()));
        QVERIFY(write(path(),
            "2\t" + QByteArray::number(start - day) + "\tbefore.desktop\n1\t" + QByteArray::number(start)
                + "\tafter.desktop\n"));
        {
            AppUsage usage(path(), clock());
            usage.setClearedAt(start - 60);
            QCOMPARE(usage.score(QStringLiteral("before.desktop")), 0.0);
            QCOMPARE(usage.score(QStringLiteral("after.desktop")), 1.0);
        }
        const AppUsage reopened(path(), clock());
        QCOMPARE(reopened.score(QStringLiteral("before.desktop")), 0.0);
        QCOMPARE(reopened.score(QStringLiteral("after.desktop")), 1.0);
    }

    void damagedLinesAreSkipped()
    {
        QVERIFY(QDir().mkpath(QFileInfo(path()).absolutePath()));
        const QByteArray now = QByteArray::number(start);
        QVERIFY(write(path(),
            "# comment\n"
            "garbage\n"
            "nan\t"
                + now
                + "\tnan.desktop\n"
                  "-1\t"
                + now
                + "\tnegative.desktop\n"
                  "1e300\t"
                + now
                + "\thuge.desktop\n"
                  "1\tsoon\tbadtime.desktop\n"
                  "1\t"
                + now
                + "\t../escape\n"
                  "1\t"
                + now
                + "\t\n"
                  "1\t"
                + now
                + "\textra.desktop\tfield\n"
                  "3\t"
                + QByteArray::number(start + 30 * day)
                + "\tfuture.desktop\n"
                  "2\t"
                + now + "\tgood.desktop\n"));
        AppUsage usage(path(), clock());
        QCOMPARE(usage.score(QStringLiteral("good.desktop")), 2.0);
        QCOMPARE(usage.score(QStringLiteral("future.desktop")), 3.0); // a clock that went back: today
        for (const char* bad :
            { "nan.desktop", "negative.desktop", "huge.desktop", "badtime.desktop", "../escape", "extra.desktop" }) {
            QCOMPARE(usage.score(QString::fromLatin1(bad)), 0.0);
        }
    }

    void oversizedFileIsIgnored()
    {
        QVERIFY(QDir().mkpath(QFileInfo(path()).absolutePath()));
        QByteArray text = "1\t" + QByteArray::number(start) + "\tkate.desktop\n";
        text += QByteArray(2 * 1024 * 1024, '#');
        QVERIFY(write(path(), text));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("larger than")));
        AppUsage usage(path(), clock());
        QCOMPARE(usage.score(QStringLiteral("kate.desktop")), 0.0);
    }

    void boundedNumberOfApps()
    {
        AppUsage usage(path(), clock());
        for (int i = 0; i < AppUsage::maxApps; ++i) {
            usage.record(QStringLiteral("app%1.desktop").arg(i));
        }
        usage.record(QStringLiteral("app0.desktop")); // the one used most
        m_now += 1;
        usage.record(QStringLiteral("new.desktop"));
        QCOMPARE(usage.score(QStringLiteral("new.desktop")), 1.0);
        QVERIFY(usage.score(QStringLiteral("app0.desktop")) > 1.99); // kept, a second later
        int kept = 0;
        for (int i = 0; i < AppUsage::maxApps; ++i) {
            kept += usage.score(QStringLiteral("app%1.desktop").arg(i)) > 0;
        }
        QCOMPARE(kept, AppUsage::maxApps - 1);
    }
};

QTEST_GUILESS_MAIN(AppUsageTest)
#include "appusage.moc"
