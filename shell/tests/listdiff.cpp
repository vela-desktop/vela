// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Tests of the steps that turn one list into another (listdiff.h), for
// models that update their views instead of resetting them: hand-picked
// cases, then random lists, each checked by applying the steps.
//
//   ctest --test-dir build -R listdiff      (or build/shell/vela-listdiff-test)

#include "listdiff.h"

#include <QRandomGenerator>
#include <QTest>

#include <algorithm>
#include <numeric>

using ListDiff::Step;

namespace {

QList<Step> planned(const QList<int>& from, const QList<int>& to, int limit = 1000)
{
    QList<Step> steps;
    if (!ListDiff::plan(from, to, steps, limit)) {
        qFatal("gave up below its limit");
    }
    return steps;
}

QString describe(const QList<Step>& steps)
{
    QStringList out;
    for (const Step& s : steps) {
        out << QStringLiteral("%1%2-%3").arg(QLatin1Char("rim"[s.kind])).arg(s.first).arg(s.last);
    }
    return out.join(u' ');
}

} // namespace

class ListDiffTest : public QObject {
    Q_OBJECT

private slots:
    void cases_data()
    {
        QTest::addColumn<QList<int>>("from");
        QTest::addColumn<QList<int>>("to");
        QTest::addColumn<QString>("steps");
        QTest::newRow("same") << QList<int> { 1, 2, 3 } << QList<int> { 1, 2, 3 } << "";
        // Typing one more letter: fewer matches, in the same order.
        QTest::newRow("narrowing") << QList<int> { 1, 2, 3, 4, 5, 6 } << QList<int> { 2, 3, 6 } << "r3-4 r0-0";
        // Deleting a letter: more matches.
        QTest::newRow("widening") << QList<int> { 2, 3, 6 } << QList<int> { 1, 2, 3, 4, 5, 6 } << "i0-0 i3-4";
        QTest::newRow("from nothing") << QList<int> {} << QList<int> { 4, 5 } << "i0-1";
        QTest::newRow("to nothing") << QList<int> { 4, 5 } << QList<int> {} << "r0-1";
        // A stronger match coming first (a usage change).
        QTest::newRow("move up") << QList<int> { 1, 2, 3, 4 } << QList<int> { 4, 1, 2, 3 } << "m3-0";
        QTest::newRow("everything") << QList<int> { 1, 2 } << QList<int> { 3, 4 } << "r0-1 i0-1";
        QTest::newRow("mixed") << QList<int> { 1, 2, 3, 4, 5 } << QList<int> { 5, 9, 2, 3, 8 }
                               << "r3-3 r0-0 m2-0 i1-1 i4-4";
    }
    void cases()
    {
        QFETCH(QList<int>, from);
        QFETCH(QList<int>, to);
        QFETCH(QString, steps);
        const QList<Step> plan = planned(from, to);
        QCOMPARE(describe(plan), steps);
        QList<int> list = from;
        ListDiff::apply(list, plan, to);
        QCOMPARE(list, to);
    }

    // Random subsets of 0..59 in random orders, both ways.
    void randomLists()
    {
        QRandomGenerator random(334);
        const auto pick = [&] {
            QList<int> keys(60);
            std::iota(keys.begin(), keys.end(), 0);
            std::shuffle(keys.begin(), keys.end(), random); // NOSONAR(cpp:S2245)
            keys.resize(random.bounded(61));
            if (random.bounded(2)) {
                std::sort(keys.begin(), keys.end()); // in order, like a search narrowing
            }
            return keys;
        };
        for (int round = 0; round < 5000; ++round) {
            const QList<int> from = pick();
            const QList<int> to = pick();
            const QList<Step> plan = planned(from, to);
            QList<int> list = from;
            ListDiff::apply(list, plan, to);
            QVERIFY2(list == to, qPrintable(describe(plan)));
            // Every step's rows exist when it runs.
            QList<int> check = from;
            for (const Step& s : plan) {
                QVERIFY(s.first >= 0);
                if (s.kind == Step::Remove) {
                    QVERIFY(s.first <= s.last && s.last < check.size());
                } else if (s.kind == Step::Insert) {
                    QVERIFY(s.first <= s.last && s.first <= check.size());
                } else {
                    QVERIFY(s.last < s.first && s.first < check.size());
                }
                ListDiff::apply(check, { s }, to);
            }
        }
    }

    void stringKeys()
    {
        QStringList rows { QStringLiteral("app:a"), QStringLiteral("b.desktop") };
        const QStringList to { QStringLiteral("b.desktop"), QStringLiteral("new.desktop"), QStringLiteral("app:a") };
        QList<Step> steps;
        QVERIFY(ListDiff::plan(rows, to, steps, 2));
        QCOMPARE(describe(steps), QStringLiteral("m1-0 i1-1"));
        ListDiff::apply(rows, steps, to);
        QCOMPARE(rows, to);
        // Ambiguous identity must fall back, never move a nonexistent row.
        rows.append(rows.first());
        QVERIFY(!ListDiff::plan(rows, to, steps, 10));
        QVERIFY(!ListDiff::plan(to, rows, steps, 10));
    }

    void givesUpPastItsLimit()
    {
        const QList<int> from { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 };
        const QList<int> to { 9, 8, 7, 6, 5, 4, 3, 2, 1, 0 }; // nine moves
        QList<Step> steps;
        QVERIFY(!ListDiff::plan(from, to, steps, 4));
        QVERIFY(ListDiff::plan(from, to, steps, 9));
        QCOMPARE(steps.size(), 9);
    }

    // The worst a key can ask: all 5,000 apps back after none.
    void largeInsertIsOneStep()
    {
        QList<int> to(5000);
        std::iota(to.begin(), to.end(), 0);
        const QList<Step> plan = planned({}, to);
        QCOMPARE(plan.size(), 1);
    }
};

QTEST_GUILESS_MAIN(ListDiffTest)
#include "listdiff.moc"
