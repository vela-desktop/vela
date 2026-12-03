// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "calculator.h"

#include <QCoreApplication>

#include <cmath>
#include <numbers>

namespace Calculator {

namespace {

// ---------------------------------------------------------------- units --

enum class Kind { Length, Mass, Temperature, Volume, Area, Speed, Time, Data };

// A unit: a value in it is `value * factor + offset` in its kind's base
// unit (metre, kilogram, kelvin, litre, square metre, metre per second,
// second, byte).
struct Unit {
    Kind kind;
    double factor;
    double offset;
    // Symbols are case-sensitive ("Mb" a megabit, "MB" a megabyte), names
    // are not; separated by spaces.
    const char* symbols;
    const char* names;
};

constexpr double inch = 0.0254;
constexpr double foot = 0.3048;
constexpr double mile = 1609.344;
constexpr double usGallon = 3.785411784;

const Unit units[] = {
    { Kind::Length, 1, 0, "m", "metre metres meter meters" },
    { Kind::Length, 1000, 0, "km", "kilometre kilometres kilometer kilometers" },
    { Kind::Length, 0.01, 0, "cm", "centimetre centimetres centimeter centimeters" },
    { Kind::Length, 0.001, 0, "mm", "millimetre millimetres millimeter millimeters" },
    { Kind::Length, 1e-6, 0, "µm μm um", "micrometre micrometres micrometer micrometers" },
    { Kind::Length, 1e-9, 0, "nm", "nanometre nanometres nanometer nanometers" },
    { Kind::Length, mile, 0, "mi", "mile miles" },
    { Kind::Length, 0.9144, 0, "yd", "yard yards" },
    { Kind::Length, foot, 0, "ft ′", "foot feet" },
    { Kind::Length, inch, 0, "in ″", "inch inches" },
    { Kind::Length, 1852, 0, "nmi", "" },

    { Kind::Mass, 1, 0, "kg", "kilogram kilograms" },
    { Kind::Mass, 0.001, 0, "g", "gram grams gramme grammes" },
    { Kind::Mass, 1e-6, 0, "mg", "milligram milligrams" },
    { Kind::Mass, 1000, 0, "t", "tonne tonnes" },
    { Kind::Mass, 0.45359237, 0, "lb lbs", "pound pounds" },
    { Kind::Mass, 0.028349523125, 0, "oz", "ounce ounces" },
    { Kind::Mass, 6.35029318, 0, "st", "stone stones" },

    { Kind::Temperature, 1, 273.15, "°C ℃ C", "celsius" },
    { Kind::Temperature, 5.0 / 9.0, 459.67 * 5.0 / 9.0, "°F ℉ F", "fahrenheit" },
    { Kind::Temperature, 1, 0, "K", "kelvin kelvins" },

    { Kind::Volume, 1, 0, "l L", "litre litres liter liters" },
    { Kind::Volume, 0.001, 0, "ml mL", "millilitre millilitres milliliter milliliters" },
    { Kind::Volume, 0.01, 0, "cl cL", "centilitre centilitres centiliter centiliters" },
    { Kind::Volume, 0.1, 0, "dl dL", "decilitre decilitres deciliter deciliters" },
    { Kind::Volume, 1000, 0, "m³ m3", "" },
    { Kind::Volume, 0.001, 0, "cm³ cm3 cc", "" },
    { Kind::Volume, usGallon, 0, "gal", "gallon gallons" },
    { Kind::Volume, usGallon / 4, 0, "qt", "quart quarts" },
    { Kind::Volume, usGallon / 8, 0, "pt", "pint pints" },
    { Kind::Volume, usGallon / 16, 0, "", "cup cups" },
    { Kind::Volume, usGallon / 128, 0, "floz", "" },
    { Kind::Volume, usGallon / 256, 0, "tbsp", "tablespoon tablespoons" },
    { Kind::Volume, usGallon / 768, 0, "tsp", "teaspoon teaspoons" },

    { Kind::Area, 1, 0, "m² m2", "" },
    { Kind::Area, 1e6, 0, "km² km2", "" },
    { Kind::Area, 1e-4, 0, "cm² cm2", "" },
    { Kind::Area, 1e4, 0, "ha", "hectare hectares" },
    { Kind::Area, 4046.8564224, 0, "ac", "acre acres" },
    { Kind::Area, foot* foot, 0, "ft² ft2 sqft", "" },
    { Kind::Area, inch* inch, 0, "in² in2", "" },
    { Kind::Area, mile* mile, 0, "mi² mi2", "" },

    { Kind::Speed, 1, 0, "m/s", "" },
    { Kind::Speed, 1000.0 / 3600, 0, "km/h kmh kph", "" },
    { Kind::Speed, mile / 3600, 0, "mph", "" },
    { Kind::Speed, 1852.0 / 3600, 0, "kn kt", "knot knots" },
    { Kind::Speed, foot, 0, "ft/s fps", "" },

    { Kind::Time, 1, 0, "s sec", "second seconds" },
    { Kind::Time, 0.001, 0, "ms", "millisecond milliseconds" },
    { Kind::Time, 60, 0, "min", "minute minutes" },
    { Kind::Time, 3600, 0, "h hr", "hour hours" },
    { Kind::Time, 86400, 0, "d", "day days" },
    { Kind::Time, 7 * 86400, 0, "wk", "week weeks" },
    { Kind::Time, 365.25 * 86400, 0, "yr", "year years" },

    // Data sizes: kB = 1000, KiB = 1024; b is a bit, B a byte.
    { Kind::Data, 0.125, 0, "b bit", "bit bits" },
    { Kind::Data, 1, 0, "B", "byte bytes" },
    { Kind::Data, 1e3, 0, "kB KB", "kilobyte kilobytes" },
    { Kind::Data, 1e6, 0, "MB", "megabyte megabytes" },
    { Kind::Data, 1e9, 0, "GB", "gigabyte gigabytes" },
    { Kind::Data, 1e12, 0, "TB", "terabyte terabytes" },
    { Kind::Data, 1e15, 0, "PB", "petabyte petabytes" },
    { Kind::Data, 1024.0, 0, "KiB", "kibibyte kibibytes" },
    { Kind::Data, 1048576.0, 0, "MiB", "mebibyte mebibytes" },
    { Kind::Data, 1073741824.0, 0, "GiB", "gibibyte gibibytes" },
    { Kind::Data, 1099511627776.0, 0, "TiB", "tebibyte tebibytes" },
    { Kind::Data, 1e3 / 8, 0, "kb Kb kbit", "kilobit kilobits" },
    { Kind::Data, 1e6 / 8, 0, "Mb Mbit", "megabit megabits" },
    { Kind::Data, 1e9 / 8, 0, "Gb Gbit", "gigabit gigabits" },
    { Kind::Data, 1e12 / 8, 0, "Tb Tbit", "terabit terabits" },
    { Kind::Data, 1024.0 / 8, 0, "Kib", "kibibit kibibits" },
    { Kind::Data, 1048576.0 / 8, 0, "Mib", "mebibit mebibits" },
    { Kind::Data, 1073741824.0 / 8, 0, "Gib", "gibibit gibibits" },
};

// The table's words, split once.
struct UnitWords {
    const Unit* unit = nullptr;
    QStringList symbols;
    QStringList names;
};

const QList<UnitWords>& unitWords()
{
    static const QList<UnitWords> list = [] {
        QList<UnitWords> out;
        for (const Unit& unit : units) {
            out.append({ &unit, QString::fromUtf8(unit.symbols).split(u' ', Qt::SkipEmptyParts),
                QString::fromUtf8(unit.names).split(u' ', Qt::SkipEmptyParts) });
        }
        return out;
    }();
    return list;
}

const Unit* findUnit(QStringView word)
{
    if (word.isEmpty()) {
        return nullptr;
    }
    for (const UnitWords& u : unitWords()) {
        if (std::any_of(u.symbols.cbegin(), u.symbols.cend(), [word](const QString& s) { return word == s; })) {
            return u.unit;
        }
    }
    for (const UnitWords& u : unitWords()) {
        if (std::any_of(u.names.cbegin(), u.names.cend(),
                [word](const QString& n) { return word.compare(n, Qt::CaseInsensitive) == 0; })) {
            return u.unit;
        }
    }
    return nullptr;
}

// The unit `text` ends with, the longest, where it can start: after a digit,
// a space or a parenthesis. `length` gets how many characters it takes.
const Unit* unitAtEnd(QStringView text, qsizetype* length)
{
    const Unit* best = nullptr;
    *length = 0;
    for (qsizetype start = text.size() - 1; start > 0; --start) {
        const QChar before = text[start - 1];
        if (!before.isDigit() && !before.isSpace() && before != u')') {
            continue;
        }
        if (const Unit* unit = findUnit(text.sliced(start).trimmed()); unit && text.size() - start > *length) {
            best = unit;
            *length = text.size() - start;
        }
    }
    return best;
}

// ------------------------------------------------------------- arithmetic --

class Parser {
public:
    Parser(QStringView text, QChar decimal)
        : m_text(text)
        , m_decimal(decimal)
    {
    }

    // The value of the whole text, or nothing.
    std::optional<double> parse()
    {
        const double value = expression();
        skipSpaces();
        if (m_failed || m_pos != m_text.size() || !std::isfinite(value)) {
            return std::nullopt;
        }
        return value;
    }

    // Something more than a number was computed: an operator, a function, a
    // constant.
    bool computed() const { return m_operations > 0; }

private:
    void skipSpaces()
    {
        while (m_pos < m_text.size() && m_text[m_pos].isSpace()) {
            ++m_pos;
        }
    }

    QChar peek()
    {
        skipSpaces();
        return m_pos < m_text.size() ? m_text[m_pos] : QChar();
    }

    bool isDecimal(QChar c) const { return c == u'.' || c == m_decimal; }

    // Could an operand start at `pos` (past spaces)? For telling 10%3 from
    // 50%.
    bool operandAt(qsizetype pos) const
    {
        while (pos < m_text.size() && m_text[pos].isSpace()) {
            ++pos;
        }
        if (pos >= m_text.size()) {
            return false;
        }
        const QChar c = m_text[pos];
        return c.isDigit() || isDecimal(c) || c == u'(' || c.isLetter() || c == u'π';
    }

    double fail()
    {
        m_failed = true;
        return 0;
    }

    struct Depth {
        explicit Depth(Parser& parser)
            : p(parser)
        {
            if (++p.m_depth > maxDepth) {
                p.m_failed = true;
            }
        }
        ~Depth() { --p.m_depth; }
        Parser& p;
    };

    double expression()
    {
        double value = term();
        while (!m_failed) {
            const QChar c = peek();
            if (c == u'+') {
                ++m_pos;
                value += term();
            } else if (c == u'-' || c == u'−') {
                ++m_pos;
                value -= term();
            } else {
                break;
            }
            ++m_operations;
        }
        return value;
    }

    double term()
    {
        double value = unary();
        while (!m_failed) {
            const QChar c = peek();
            if (c == u'*' || c == u'×' || c == u'·') {
                ++m_pos;
                value *= unary();
            } else if (c == u'/' || c == u'÷') {
                ++m_pos;
                const double divisor = unary();
                if (divisor == 0) {
                    return fail();
                }
                value /= divisor;
            } else if (c == u'%' && operandAt(m_pos + 1)) {
                ++m_pos;
                const double divisor = unary();
                if (divisor == 0) {
                    return fail();
                }
                value = std::fmod(value, divisor);
            } else {
                break;
            }
            ++m_operations;
        }
        return value;
    }

    // A sign binds less tightly than ^: -2^2 is -4.
    double unary()
    {
        const QChar c = peek();
        if (c == u'-' || c == u'−' || c == u'+') {
            ++m_pos;
            const Depth depth(*this);
            if (m_failed) {
                return 0;
            }
            const double value = unary();
            return c == u'+' ? value : -value;
        }
        return power();
    }

    // Right-associative, and a sign may follow: 2^3^2 is 512, 2^-3 is 0.125.
    // An undefined power fails here, before another operation can hide it:
    // 1/(0^-1) is no answer, not 0.
    double power()
    {
        const double base = postfix();
        if (!m_failed && peek() == u'^') {
            ++m_pos;
            ++m_operations;
            const Depth depth(*this);
            if (m_failed) {
                return 0;
            }
            const double value = std::pow(base, unary());
            return std::isfinite(value) ? value : fail();
        }
        return base;
    }

    // 50% is 0.5, when no operand follows the %.
    double postfix()
    {
        double value = primary();
        while (!m_failed && peek() == u'%' && !operandAt(m_pos + 1)) {
            ++m_pos;
            ++m_operations;
            value /= 100;
        }
        return value;
    }

    double primary()
    {
        if (m_failed) {
            return 0;
        }
        const QChar c = peek();
        if (c == u'(') {
            ++m_pos;
            const Depth depth(*this);
            if (m_failed) {
                return 0;
            }
            const double value = expression();
            if (peek() != u')') {
                return fail(); // unfinished: "12*("
            }
            ++m_pos;
            return value;
        }
        if (c.isDigit() || isDecimal(c)) {
            return number();
        }
        if (c.isLetter() || c == u'π') {
            return identifier();
        }
        return fail();
    }

    double number()
    {
        QString digits;
        bool point = false;
        while (m_pos < m_text.size()) {
            const QChar c = m_text[m_pos];
            if (c.isDigit()) {
                digits.append(QChar(u'0' + c.digitValue()));
            } else if (isDecimal(c) && !point) {
                point = true;
                digits.append(u'.');
            } else {
                break;
            }
            ++m_pos;
        }
        if (digits == QLatin1String(".")) {
            return fail();
        }
        // A second separator ("1.2.3") or a letter stuck to it ("2pi").
        if (m_pos < m_text.size() && (isDecimal(m_text[m_pos]) || m_text[m_pos].isLetter())) {
            return fail();
        }
        bool ok = false;
        const double value = digits.toDouble(&ok);
        return ok ? value : fail();
    }

    double identifier()
    {
        const qsizetype start = m_pos;
        while (m_pos < m_text.size() && (m_text[m_pos].isLetter() || m_text[m_pos] == u'π')) {
            ++m_pos;
        }
        const QString name = m_text.sliced(start, m_pos - start).toString().toLower();
        ++m_operations;
        if (name == QLatin1String("pi") || name == QStringLiteral("π")) {
            return std::numbers::pi;
        }
        if (name == QLatin1String("e")) {
            return std::numbers::e;
        }
        // Functions take what follows, with or without parentheses: "ln 2".
        // In parentheses the argument ends at their close, and what follows
        // applies to the result: sin(30)^2 is 0.25.
        using Function = double (*)(double, bool*);
        static const std::pair<const char*, Function> functions[] = {
            { "sqrt",
                [](double x, bool* ok) {
                    *ok = x >= 0;
                    return std::sqrt(x);
                } },
            { "abs",
                [](double x, bool* ok) {
                    *ok = true;
                    return std::fabs(x);
                } },
            { "ln",
                [](double x, bool* ok) {
                    *ok = x > 0;
                    return std::log(x);
                } },
            { "log",
                [](double x, bool* ok) {
                    *ok = x > 0;
                    return std::log10(x);
                } },
            { "sin",
                [](double x, bool* ok) {
                    *ok = true;
                    return std::sin(x * std::numbers::pi / 180);
                } },
            { "cos",
                [](double x, bool* ok) {
                    *ok = true;
                    return std::cos(x * std::numbers::pi / 180);
                } },
            { "tan",
                [](double x, bool* ok) {
                    // Undefined at 90° and the like, not a huge number.
                    const double c = std::cos(x * std::numbers::pi / 180);
                    *ok = std::fabs(c) > 1e-12;
                    return std::sin(x * std::numbers::pi / 180) / c;
                } },
        };
        for (const auto& [function, apply] : functions) {
            if (name == QLatin1String(function)) {
                const Depth depth(*this);
                if (m_failed) {
                    return 0;
                }
                const double argument = peek() == u'(' ? primary() : unary();
                if (m_failed) {
                    return 0;
                }
                bool ok = false;
                const double value = apply(argument, &ok);
                return ok ? value : fail();
            }
        }
        return fail();
    }

    QStringView m_text;
    QChar m_decimal;
    qsizetype m_pos = 0;
    int m_depth = 0;
    int m_operations = 0;
    bool m_failed = false;
};

bool hasOperator(QStringView text)
{
    for (const QChar c : text) {
        switch (c.unicode()) {
        case u'+':
        case u'-':
        case u'−':
        case u'*':
        case u'×':
        case u'·':
        case u'/':
        case u'÷':
        case u'^':
        case u'%':
        case u'(': return true;
        default: break;
        }
    }
    return false;
}

QString format(double value, const QLocale& locale)
{
    QLocale l = locale;
    l.setNumberOptions(QLocale::OmitGroupSeparator);
    if (value == 0) {
        value = 0; // never "-0"
    }
    // Whole numbers in full while a double holds them exactly (2^40 is
    // 1099511627776, not 1.09951162778e+12); the rest to 12 significant
    // digits, so that 0.1+0.2 is 0.3.
    if (std::fabs(value) < 1e15 && value == std::trunc(value)) {
        return l.toString(value, 'f', 0);
    }
    return l.toString(value, 'g', 12);
}

QChar decimalOf(const QLocale& locale)
{
    const QString point = locale.decimalPoint();
    return point.size() == 1 ? point.front() : QChar(u'.');
}

std::optional<Answer> conversion(QStringView query, const QLocale& locale)
{
    const QList<QStringView> tokens = query.split(u' ', Qt::SkipEmptyParts);
    const QStringList words = connectors();
    // The last connecting word that has something on both sides: "5 in in
    // cm" converts inches.
    for (qsizetype i = tokens.size() - 2; i >= 1; --i) {
        if (!std::any_of(words.cbegin(), words.cend(),
                [&](const QString& w) { return tokens[i].compare(w, Qt::CaseInsensitive) == 0; })) {
            continue;
        }
        const QStringView rightText = query.sliced(tokens[i + 1].data() - query.data()).trimmed();
        const Unit* to = findUnit(rightText);
        const QStringView left = query.first(tokens[i].data() - query.data()).trimmed();
        qsizetype unitLength = 0;
        const Unit* from = unitAtEnd(left, &unitLength);
        if (!to || !from || from->kind != to->kind) {
            continue;
        }
        Parser parser(left.first(left.size() - unitLength).trimmed(), decimalOf(locale));
        const std::optional<double> amount = parser.parse();
        if (!amount) {
            return std::nullopt;
        }
        // Without offsets (all but temperatures) by the ratio, so that a
        // representable answer doesn't overflow on the way: 10^300 PB in TB.
        const double value = from->offset == 0 && to->offset == 0
            ? *amount * (from->factor / to->factor)
            : (*amount * from->factor + from->offset - to->offset) / to->factor;
        if (!std::isfinite(value)) {
            return std::nullopt;
        }
        Answer answer;
        answer.value = value;
        answer.number = format(value, locale);
        answer.text = answer.number + u' ' + rightText.toString();
        answer.expression = query.toString().simplified();
        return answer;
    }
    return std::nullopt;
}

} // namespace

QStringList connectors()
{
    QStringList words { QStringLiteral("in"), QStringLiteral("to") };
    //: The words that may join two units in Start's search ("5 km in mi"),
    //: separated by |. English's "in" and "to" always work too.
    const QString local = QCoreApplication::translate("Calculator", "in|to");
    const QStringList localWords = local.split(u'|', Qt::SkipEmptyParts);
    for (const QString& word : localWords) {
        if (!words.contains(word.trimmed(), Qt::CaseInsensitive)) {
            words.append(word.trimmed());
        }
    }
    return words;
}

bool looksLikeCalculation(QStringView query)
{
    query = query.trimmed();
    if (query.isEmpty() || query.size() > maxLength) {
        return false;
    }
    if (query.startsWith(u'=')) {
        return true;
    }
    if (!std::any_of(query.cbegin(), query.cend(), [](QChar c) { return c.isDigit(); })) {
        return false;
    }
    if (hasOperator(query)) {
        return true;
    }
    // A function ("sqrt 2") or a conversion ("5 km in mi"): a letter after
    // the digit, and a space.
    return query.contains(u' ') || std::any_of(query.cbegin(), query.cend(), [](QChar c) { return c.isLetter(); });
}

std::optional<Answer> evaluate(QStringView query, const QLocale& locale)
{
    query = query.trimmed();
    if (!looksLikeCalculation(query)) {
        return std::nullopt;
    }
    const bool asked = query.startsWith(u'=');
    const QStringView text = asked ? query.sliced(1).trimmed() : query;
    if (text.isEmpty()) {
        return std::nullopt;
    }
    if (std::optional<Answer> converted = conversion(text, locale)) {
        return converted;
    }
    Parser parser(text, decimalOf(locale));
    const std::optional<double> value = parser.parse();
    // A bare number ("42", "-5") isn't a calculation, unless asked with "=".
    if (!value || (!parser.computed() && !asked)) {
        return std::nullopt;
    }
    Answer answer;
    answer.value = *value;
    answer.number = format(*value, locale);
    answer.text = answer.number;
    answer.expression = text.toString().simplified();
    return answer;
}

} // namespace Calculator
