// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QLocale>
#include <QObject>
#include <QString>
#include <QStringList>

class QSettings;

// How Vela writes a date. Nothing else in Vela may hold a date pattern: the
// shell, the lock screen, Settings and Files all ask here, so a date reads
// the same everywhere.
//
// The one reference is the interface language with its region (QLocale's
// default, set by language.h). Settings > Date & time can choose another
// order (clock/date= in vela-shell.conf: "dmy", "mdy" or "ymd", anything
// else follows the language).
namespace vela::dates {

// QLocale and Qt.formatDate() patterns.
struct Formats {
    QString numeric; // 1/14/2026, always with the whole year
    QString numericDayMonth; // 1/14, for a narrow column
    QString numericTime; // 1/14/2026, 1:45 PM: the language's short time
    QString full; // Wednesday, January 14, 2026
    QString fullDayMonth; // Wednesday, January 14
    QString written; // January 14, 2026
    QString monthYear; // January 2026
    bool operator==(const Formats&) const = default;
};

// The orders the user can choose, "" (the language's) first.
const QStringList& orders();
// The user's choice: one of orders().
QString chosenOrder(const QSettings& settings);
Formats formats(const QString& order, const QLocale& locale);

// The formats in use. Read once and kept: rows of a list ask for them.
// Vela.Controls registers it for QML as Dates and refreshes it when
// vela-shell.conf or the language change (appearance.cpp).
class Dates : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString numeric READ numeric NOTIFY changed)
    Q_PROPERTY(QString numericDayMonth READ numericDayMonth NOTIFY changed)
    Q_PROPERTY(QString numericTime READ numericTime NOTIFY changed)
    Q_PROPERTY(QString full READ full NOTIFY changed)
    Q_PROPERTY(QString fullDayMonth READ fullDayMonth NOTIFY changed)
    Q_PROPERTY(QString monthYear READ monthYear NOTIFY changed)

public:
    // Belongs to the application, which must exist.
    static Dates* instance();

    QString numeric() const { return m_formats.numeric; }
    QString numericDayMonth() const { return m_formats.numericDayMonth; }
    QString numericTime() const { return m_formats.numericTime; }
    QString full() const { return m_formats.full; }
    QString fullDayMonth() const { return m_formats.fullDayMonth; }
    QString written() const { return m_formats.written; }
    QString monthYear() const { return m_formats.monthYear; }

    // The numeric pattern an order would give, for Settings' choices.
    Q_INVOKABLE static QString numericFor(const QString& order);

    void refresh();
    void refresh(const QSettings& settings);

signals:
    void changed();

private:
    explicit Dates(QObject* parent);

    Formats m_formats;
    QString m_localeName;
};

} // namespace vela::dates
