// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Tests of Start's calculator (calculator.h, docs/start-menu.md §4.6): every
// rule of the table, conversions in every family, what shows nothing, the
// limits, and random input that must never crash nor answer nonsense.
//
//   ctest --test-dir build -R calculator

#include "calculator.h"

#include <QRandomGenerator>
#include <QTest>

#include <cmath>

using Calculator::evaluate;

namespace {

const QLocale& english()
{
    static const QLocale locale(QLocale::English, QLocale::UnitedStates);
    return locale;
}

const QLocale& italian()
{
    static const QLocale locale(QLocale::Italian, QLocale::Italy);
    return locale;
}

QString answer(const QString& query, const QLocale& locale = english())
{
    const std::optional<Calculator::Answer> a = evaluate(query, locale);
    return a ? a->text : QStringLiteral("<none>");
}

} // namespace

class CalculatorTest : public QObject {
    Q_OBJECT

private slots:
    void rules_data()
    {
        QTest::addColumn<QString>("query");
        QTest::addColumn<QString>("expected");
        QTest::newRow("multiply") << "12*7" << "84";
        QTest::newRow("signs") << "12 × 7 ÷ 4 − 1" << "20";
        QTest::newRow("precedence") << "2+3*4" << "14";
        QTest::newRow("parentheses") << "(2+3)*4" << "20";
        QTest::newRow("right-associative power") << "2^3^2" << "512";
        QTest::newRow("power before minus") << "-2^2" << "-4";
        QTest::newRow("sign after power") << "2^-3" << "0.125";
        QTest::newRow("remainder") << "10%3" << "1";
        QTest::newRow("percent") << "50*20%" << "10";
        QTest::newRow("rounded") << "0.1+0.2" << "0.3";
        QTest::newRow("functions") << "sqrt(16)+abs(-2)" << "6";
        QTest::newRow("function without parentheses") << "ln 1 + log 100" << "2";
        QTest::newRow("degrees") << "sin 30" << "0.5";
        QTest::newRow("cos") << "cos(60)*2" << "1";
        QTest::newRow("power of a function") << "sin(30)^2" << "0.25";
        QTest::newRow("percent of a function") << "sqrt(2500)%" << "0.5";
        QTest::newRow("negative argument") << "sqrt(-(-16))^3" << "64";
        QTest::newRow("constants") << "2*pi" << "6.28318530718";
        QTest::newRow("e") << "e^1+0" << "2.71828182846";
        QTest::newRow("leading point") << ".5*2" << "1";
        QTest::newRow("asked with =") << "=42" << "42";
        QTest::newRow("= and spaces") << "= 1 + 1" << "2";
        QTest::newRow("no thousands separator") << "1.000+1" << "2";
        QTest::newRow("no negative zero") << "-1+1" << "0";
        QTest::newRow("large") << "2^40" << "1099511627776";
    }

    void rules()
    {
        QFETCH(QString, query);
        QFETCH(QString, expected);
        QCOMPARE(answer(query), expected);
    }

    // The locale's decimal separator, "." always too; never thousands.
    void locales()
    {
        QCOMPARE(answer(QStringLiteral("1,5+2"), italian()), QStringLiteral("3,5"));
        QCOMPARE(answer(QStringLiteral("1.5+2"), italian()), QStringLiteral("3,5"));
        QCOMPARE(answer(QStringLiteral("1.000+1"), italian()), QStringLiteral("2"));
        QCOMPARE(answer(QStringLiteral("1,5+2"), english()), QStringLiteral("<none>"));
        QCOMPARE(answer(QStringLiteral("1000*1000"), english()), QStringLiteral("1000000")); // no grouping
        QCOMPARE(answer(QStringLiteral("5 km in mi"), italian()), QStringLiteral("3,10685596119 mi"));
    }

    void nothing_data()
    {
        QTest::addColumn<QString>("query");
        QTest::newRow("bare number") << "42";
        QTest::newRow("signed number") << "-5";
        QTest::newRow("parenthesised number") << "(3)";
        QTest::newRow("no digit") << "pi";
        QTest::newRow("app name") << "7-zip";
        QTest::newRow("app with version") << "firefox 3";
        QTest::newRow("unfinished parenthesis") << "12*(";
        QTest::newRow("unfinished operator") << "12*";
        QTest::newRow("unclosed") << "(1+2";
        QTest::newRow("two points") << "1.2.3+1";
        QTest::newRow("divide by zero") << "1/0";
        QTest::newRow("remainder by zero") << "5%0";
        QTest::newRow("square root of negative") << "sqrt(-1)";
        QTest::newRow("log of zero") << "ln 0";
        QTest::newRow("overflow") << "10^400";
        QTest::newRow("infinity times zero") << "10^400*0";
        QTest::newRow("undefined power hidden by a division") << "1/(0^-1)";
        QTest::newRow("root of a negative as a power") << "(-8)^(1/3)";
        QTest::newRow("tan 90") << "tan 90";
        QTest::newRow("unknown function") << "foo(2)";
        QTest::newRow("implicit multiplication") << "2pi";
        QTest::newRow("only =") << "=";
        QTest::newRow("incompatible units") << "5 km in kg";
        QTest::newRow("unknown unit") << "5 parsecs in m";
        QTest::newRow("missing target") << "5 km in";
        QTest::newRow("currency") << "5 usd in eur";
    }

    void nothing()
    {
        QFETCH(QString, query);
        QCOMPARE(answer(query), QStringLiteral("<none>"));
    }

    void conversions_data()
    {
        QTest::addColumn<QString>("query");
        QTest::addColumn<QString>("expected");
        QTest::newRow("length") << "5 km in mi" << "3.10685596119 mi";
        QTest::newRow("length by name") << "2 Miles to Kilometers" << "3.218688 Kilometers";
        QTest::newRow("inches, with in as connector") << "5 in in cm" << "12.7 cm";
        QTest::newRow("feet") << "6 ft to m" << "1.8288 m";
        QTest::newRow("no space") << "100cm in m" << "1 m";
        QTest::newRow("expression") << "2*5 km in m" << "10000 m";
        QTest::newRow("mass") << "1 kg in lb" << "2.20462262185 lb";
        QTest::newRow("celsius") << "0 °C in °F" << "32 °F";
        QTest::newRow("fahrenheit") << "212 F to C" << "100 C";
        QTest::newRow("kelvin") << "0 K in °C" << "-273.15 °C";
        QTest::newRow("volume") << "1 gal in l" << "3.785411784 l";
        QTest::newRow("area") << "1 ha in m2" << "10000 m2";
        QTest::newRow("speed") << "100 km/h in mph" << "62.1371192237 mph";
        QTest::newRow("time") << "90 min in h" << "1.5 h";
        QTest::newRow("binary to decimal") << "1 GiB in GB" << "1.073741824 GB";
        QTest::newRow("decimal") << "1 GB in MB" << "1000 MB";
        QTest::newRow("bits and bytes") << "8 Mb in MB" << "1 MB";
        QTest::newRow("kibibytes") << "1 MiB in KiB" << "1024 KiB";
        QTest::newRow("asked with =") << "=1 km in m" << "1000 m";
        QTest::newRow("larger than the amount's unit allows") << "10^300 PB in TB" << "1e+303 TB";
    }

    void conversions()
    {
        QFETCH(QString, query);
        QFETCH(QString, expected);
        QCOMPARE(answer(query), expected);
    }

    // Symbols are case-sensitive, names are not.
    void caseOfUnits()
    {
        QCOMPARE(answer(QStringLiteral("1 MB in Mb")), QStringLiteral("8 Mb"));
        QCOMPARE(answer(QStringLiteral("1 mb in MB")), QStringLiteral("<none>")); // "mb" is no unit
        QCOMPARE(answer(QStringLiteral("1 KILOMETRE in m")), QStringLiteral("1000 m"));
    }

    void connectorInTheUsersLanguage()
    {
        QVERIFY(Calculator::connectors().contains(QStringLiteral("in")));
        QVERIFY(Calculator::connectors().contains(QStringLiteral("to")));
    }

    void expression()
    {
        const std::optional<Calculator::Answer> a = evaluate(QStringLiteral("  12 *  7 "), english());
        QVERIFY(a);
        QCOMPARE(a->expression, QStringLiteral("12 * 7"));
        QCOMPARE(a->number, QStringLiteral("84"));
        QCOMPARE(a->value, 84.0);
        const std::optional<Calculator::Answer> c = evaluate(QStringLiteral("0 °C in °F"), english());
        QVERIFY(c);
        QCOMPARE(c->number, QStringLiteral("32"));
        QCOMPARE(c->expression, QStringLiteral("0 °C in °F"));
    }

    void limits()
    {
        // Nesting: 64 levels at most.
        const QString deep = QString(60, u'(') + QStringLiteral("1+1") + QString(60, u')');
        QCOMPARE(answer(deep), QStringLiteral("2"));
        const QString tooDeep = QString(200, u'(') + QStringLiteral("1+1") + QString(200, u')');
        QCOMPARE(answer(tooDeep), QStringLiteral("<none>"));
        QCOMPARE(answer(QString(200, u'-') + QStringLiteral("1+1")), QStringLiteral("<none>"));
        // Length: 256 characters at most.
        QString longest = QStringLiteral("1");
        while (longest.size() + 2 <= Calculator::maxLength) {
            longest += QStringLiteral("+1");
        }
        QVERIFY(evaluate(longest, english()));
        QVERIFY(!evaluate(longest + QStringLiteral("+1"), english()));
        QVERIFY(!Calculator::looksLikeCalculation(longest + QStringLiteral("+1")));
    }

    // The cheap check before parsing.
    void looksLikeCalculation()
    {
        QVERIFY(Calculator::looksLikeCalculation(u"1+1"));
        QVERIFY(Calculator::looksLikeCalculation(u"=pi"));
        QVERIFY(Calculator::looksLikeCalculation(u"5 km in mi"));
        QVERIFY(!Calculator::looksLikeCalculation(u"firefox"));
        QVERIFY(!Calculator::looksLikeCalculation(u"42"));
        QVERIFY(!Calculator::looksLikeCalculation(u""));
    }

    // Random input: never a crash, a hang or a result that isn't finite.
    void fuzz()
    {
        const QString alphabet = QStringLiteral("0123456789.,+-*/^%()×÷ eπpisqrtlnogcabkmMBGiF°C");
        QRandomGenerator random(334);
        for (int i = 0; i < 20000; ++i) {
            QString text;
            const int length = int(random.bounded(1, 40));
            for (int j = 0; j < length; ++j) {
                text.append(alphabet.at(int(random.bounded(qsizetype(alphabet.size())))));
            }
            for (const QLocale& locale : { english(), italian() }) {
                if (const std::optional<Calculator::Answer> a = evaluate(text, locale)) {
                    QVERIFY2(std::isfinite(a->value), qPrintable(text));
                    QVERIFY2(!a->text.isEmpty(), qPrintable(text));
                }
            }
        }
    }
};

QTEST_GUILESS_MAIN(CalculatorTest)
#include "calculator.moc"
