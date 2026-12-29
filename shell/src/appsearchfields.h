// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QString>
#include <QStringList>

namespace AppSearch {

// An app's searchable text, prepared once.
struct Fields {
    QString name; // folded, as it reads
    QStringList nameWords;
    QString initials; // the first letter of each word of the name
    QString command; // commandName()
    QStringList tagWords; // GenericName= and Keywords=
    QStringList commentWords;
};

} // namespace AppSearch
