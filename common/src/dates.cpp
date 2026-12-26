// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "dates.h"

#include <QCoreApplication>
#include <QList>
#include <QPointer>
#include <QRegularExpression>
#include <QSettings>

#include <algorithm>

namespace vela::dates {

namespace {

// A pattern's pieces: a field ("dd", "MMMM") or what is between two fields,
// quoted text included ("' de '", ". 'gada' ").
struct Piece {
    QString text;
    QChar field; // 'd', 'M', 'y' or null
};

QList<Piece> split(const QString& pattern)
{
    QList<Piece> pieces;
    bool quoted = false;
    for (const QChar c : pattern) {
        if (c == u'\'') {
            quoted = !quoted;
        }
        const bool isField = !quoted && (c == u'd' || c == u'M' || c == u'y');
        const QChar field = isField ? c : QChar();
        if (pieces.isEmpty() || pieces.last().field != field) {
            pieces.append({ QString(), field });
        }
        pieces.last().text.append(c);
    }
    return pieces;
}

QString join(const QList<Piece>& pieces)
{
    QString pattern;
    for (const Piece& piece : pieces) {
        pattern += piece.text;
    }
    return pattern.trimmed();
}

// Without the year and what ties it to the rest: after it ("yyyy年M月d日"),
// or on both sides when it comes last ("d 'de' MMMM 'de' yyyy").
QString withoutYear(const QString& pattern)
{
    QList<Piece> pieces = split(pattern);
    const auto year = std::ranges::find(pieces, QChar(u'y'), &Piece::field);
    if (year == pieces.end()) {
        return pattern;
    }
    qsizetype at = year - pieces.begin();
    pieces.removeAt(at);
    if (at < pieces.size() && pieces.at(at).field.isNull()) {
        pieces.removeAt(at);
    }
    if (at == pieces.size() && at > 0 && pieces.at(at - 1).field.isNull()) {
        pieces.removeAt(at - 1);
    }
    return join(pieces);
}

QString withoutWeekday(const QString& pattern)
{
    static const QRegularExpression separators(QStringLiteral("[\\s,،]*$"));
    QList<Piece> pieces = split(pattern);
    const auto weekday =
        std::ranges::find_if(pieces, [](const Piece& piece) { return piece.field == u'd' && piece.text.size() > 2; });
    if (weekday == pieces.end()) {
        return pattern;
    }
    const qsizetype at = weekday - pieces.begin();
    pieces.removeAt(at);
    if (at < pieces.size() && pieces.at(at).field.isNull()) {
        pieces.removeAt(at);
    }
    // Last, it leaves only its comma: what is before belongs to the day
    // ("M月d日dddd").
    return at == pieces.size() ? join(pieces).remove(separators) : join(pieces);
}

QString withoutDay(const QString& pattern)
{
    QList<Piece> pieces = split(pattern);
    const auto day =
        std::ranges::find_if(pieces, [](const Piece& piece) { return piece.field == u'd' && piece.text.size() <= 2; });
    if (day == pieces.end()) {
        return pattern;
    }
    const qsizetype at = day - pieces.begin();
    pieces.removeAt(at);
    if (at < pieces.size() && pieces.at(at).field.isNull()) {
        pieces.removeAt(at);
    }
    return join(pieces);
}

// Two digits of the year read as a day or a month in a short date.
QString withWholeYear(const QString& pattern)
{
    QList<Piece> pieces = split(pattern);
    for (Piece& piece : pieces) {
        if (piece.field == u'y') {
            piece.text = QStringLiteral("yyyy");
        }
    }
    return join(pieces);
}

} // namespace

const QStringList& orders()
{
    static const QStringList all { QString(), QStringLiteral("dmy"), QStringLiteral("mdy"), QStringLiteral("ymd") };
    return all;
}

QString chosenOrder(const QSettings& settings)
{
    const QString order = settings.value(QStringLiteral("clock/date")).toString();
    return orders().contains(order) ? order : QString();
}

Formats formats(const QString& order, const QLocale& locale)
{
    Formats result;
    // The words keep the language's own grammar. English alone is written
    // in both orders, so there the choice applies to them too.
    QLocale words = locale;
    if (order == QLatin1String("dmy")) {
        result.numeric = QStringLiteral("dd/MM/yyyy");
        if (locale.language() == QLocale::English) {
            words = QLocale(QLocale::English, QLocale::UnitedKingdom);
        }
    } else if (order == QLatin1String("mdy")) {
        result.numeric = QStringLiteral("MM/dd/yyyy");
        if (locale.language() == QLocale::English) {
            words = QLocale(QLocale::English, QLocale::UnitedStates);
        }
    } else if (order == QLatin1String("ymd")) {
        result.numeric = QStringLiteral("yyyy-MM-dd");
    } else {
        result.numeric = withWholeYear(locale.dateFormat(QLocale::ShortFormat));
    }
    result.numericDayMonth = withoutYear(result.numeric);
    // The language's own way to put the two together.
    const QString date = locale.dateFormat(QLocale::ShortFormat);
    result.numericTime = locale.dateTimeFormat(QLocale::ShortFormat);
    if (result.numericTime.contains(date)) {
        result.numericTime.replace(date, result.numeric);
    } else {
        result.numericTime = result.numeric + u' ' + locale.timeFormat(QLocale::ShortFormat);
    }
    result.full = words.dateFormat(QLocale::LongFormat);
    result.fullDayMonth = withoutYear(result.full);
    result.written = withoutWeekday(result.full);
    result.monthYear = withoutDay(result.written);
    return result;
}

Dates* Dates::instance()
{
    static QPointer<Dates> dates;
    if (!dates) {
        dates = new Dates(QCoreApplication::instance());
    }
    return dates;
}

Dates::Dates(QObject* parent)
    : QObject(parent)
{
    refresh();
}

QString Dates::numericFor(const QString& order)
{
    return formats(order, QLocale()).numeric;
}

void Dates::refresh()
{
    refresh(QSettings(QStringLiteral("Vela"), QStringLiteral("vela-shell")));
}

void Dates::refresh(const QSettings& settings)
{
    const QLocale locale;
    const Formats now = formats(chosenOrder(settings), locale);
    const QString localeName = locale.name();
    if (now != m_formats || localeName != m_localeName) {
        m_formats = now;
        m_localeName = localeName;
        emit changed();
    }
}

} // namespace vela::dates
