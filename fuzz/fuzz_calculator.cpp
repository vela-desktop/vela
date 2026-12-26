// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Start search arithmetic and unit-conversion parser (shell/src/calculator.cpp):
// recursive-descent expressions, Unicode operators, locales, and unit tables.

#include "calculator.h"
#include "fuzz.h"

#include <QLocale>
#include <QString>

#include <cmath>
#include <optional>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size == 0) {
        return 0;
    }

    static const QLocale locales[] = {
        QLocale(QLocale::English, QLocale::UnitedStates),
        QLocale(QLocale::Italian, QLocale::Italy),
        QLocale(QLocale::German, QLocale::Germany),
        QLocale::c(),
    };
    const QLocale &locale = locales[data[0] % (sizeof(locales) / sizeof(locales[0]))];
    const QString query = QString::fromUtf8(reinterpret_cast<const char *>(data + 1), qsizetype(size - 1));

    const bool looks = Calculator::looksLikeCalculation(query);
    const std::optional<Calculator::Answer> answer = Calculator::evaluate(query, locale);
    if (!looks && answer.has_value()) {
        __builtin_trap();
    }
    if (answer.has_value()) {
        if (!std::isfinite(answer->value) || answer->number.isEmpty() || answer->text.isEmpty()
            || answer->expression.isEmpty() || !answer->text.startsWith(answer->number)
            || answer->number == QLatin1String("-0") || query.trimmed().size() > Calculator::maxLength) {
            __builtin_trap();
        }
    }
    return 0;
}
