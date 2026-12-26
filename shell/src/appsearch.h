// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QString>
#include <QStringList>
#include <QStringView>

// How Start matches an app to what is typed (docs/start-menu.md §4.1). The
// work is split so that a key costs as little as possible: each app's text
// is prepared once, when the catalogue loads (prepare), and a key only
// folds the query (Query) and walks the tiers, strongest first, stopping at
// the first that matches.
namespace AppSearch {

// Lower case (full case folding) without accents: "Éclair" -> "eclair".
QString fold(QStringView text);

// The words of a text, folded: split at anything that isn't a letter or a
// digit, and where a lower-case letter is followed by an upper-case one
// ("LibreOffice" -> "libre", "office").
QStringList words(QStringView text);

// The command an app is known by in a terminal, from its Exec= arguments
// as DesktopExec::split() gives them: the program's file name, past the
// usual wrappers (env, flatpak run, snap run, an AppImage's version),
// folded. Empty when there is nothing to go by.
QString commandName(const QStringList& arguments);

// An app's searchable text, prepared once.
struct Fields {
    QString name; // folded, as it reads
    QStringList nameWords;
    QString initials; // the first letter of each word of the name
    QString command; // commandName()
    QStringList tagWords; // GenericName= and Keywords=
    QStringList commentWords;
};

Fields prepare(const QString& name, const QString& genericName, const QString& keywords, const QString& comment,
    const QString& command);

// What was typed, folded once per key.
struct Query {
    explicit Query(QStringView text);
    bool isEmpty() const { return text.isEmpty(); }

    QString text; // folded, single spaces
    QStringList words;
};

// The strength of a match, 1 (the name is the query) to 10 (a word of the
// comment); 0 when the app doesn't match.
enum Tier : int {
    NoMatch = 0,
    ExactName = 1,
    NamePrefix,
    NameWordPrefix,
    Initials,
    CommandPrefix,
    Substring,
    TagPrefix,
    Typo,
    Subsequence,
    CommentPrefix,
};

int tier(const Fields& fields, const Query& query);

// True when a and b differ by at most one edit: a letter missing, extra or
// different, or two adjacent letters swapped. Gives up at the second
// difference.
bool withinOneEdit(QStringView a, QStringView b);

// True when the letters appear in order in text, each either at most
// three characters after the previous one or at the start of a word.
bool looseSubsequence(QStringView text, QStringView letters);

} // namespace AppSearch
