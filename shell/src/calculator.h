// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QLocale>
#include <QString>
#include <QStringList>
#include <QStringView>

#include <optional>

// Quick calculations and unit conversions for Start's search
// (docs/start-menu.md §4.6): "12*7", "50*20%", "sqrt(2)", "5 km in mi",
// "0 °C to °F", "1 GiB in GB". A small recursive-descent parser with fixed
// limits; nothing is ever handed to an interpreter. It doesn't depend on the
// shell, so Run or a calculator can use it too.
namespace Calculator {

constexpr int maxLength = 256;
constexpr int maxDepth = 64; // nested parentheses, signs and functions

struct Answer {
    double value = 0;
    QString number; // the value for the locale, 12 significant digits
    QString text; // what the row shows: the number, with the unit of a conversion
    QString expression; // what was typed, tidied
};

// True when the query is worth parsing: it has a digit and an operator (or
// a function, or a unit conversion), or it starts with "=". Cheap: no
// parsing.
bool looksLikeCalculation(QStringView query);

// The answer to what was typed, in `locale` (its decimal separator; "." is
// always one too, there are no thousands separators). Nothing for an
// unfinished expression, an undefined or infinite result, or a bare number.
std::optional<Answer> evaluate(QStringView query, const QLocale& locale = QLocale());

// The words between two units of a conversion: "in" and "to", and those of
// the user's language.
QStringList connectors();

} // namespace Calculator
