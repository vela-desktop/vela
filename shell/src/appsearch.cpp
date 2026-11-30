// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "appsearch.h"

#include <QRegularExpression>
#include <QVarLengthArray>

#include <algorithm>

namespace AppSearch {

namespace {

bool isMark(QChar c)
{
    const QChar::Category category = c.category();
    return category == QChar::Mark_NonSpacing || category == QChar::Mark_SpacingCombining
        || category == QChar::Mark_Enclosing;
}

bool isAscii(QStringView text)
{
    return std::all_of(text.begin(), text.end(), [](QChar c) { return c.unicode() < 0x80; });
}

QString fileName(const QString& path)
{
    return path.section(u'/', -1);
}

bool anyStartsWith(const QStringList& words, QStringView prefix)
{
    return std::any_of(words.cbegin(), words.cend(), [&](const QString& word) { return word.startsWith(prefix); });
}

bool isWordStart(QStringView text, qsizetype i)
{
    return i == 0 || !text[i - 1].isLetterOrNumber();
}

// One word of what was typed against an app, strongest tier first.
int wordTier(const Fields& f, QStringView w)
{
    if (f.name == w) {
        return ExactName;
    }
    if (f.name.startsWith(w)) {
        return NamePrefix;
    }
    if (anyStartsWith(f.nameWords, w)) {
        return NameWordPrefix;
    }
    if (w.size() >= 2 && f.initials.size() >= 2 && f.initials.startsWith(w)) {
        return Initials;
    }
    if (!f.command.isEmpty() && f.command.startsWith(w)) {
        return CommandPrefix;
    }
    if (w.size() >= 3 && (f.name.contains(w) || f.command.contains(w))) {
        return Substring;
    }
    if (anyStartsWith(f.tagWords, w)) {
        return TagPrefix;
    }
    if (w.size() >= 4) {
        // Against the start of each word, one letter shorter, as long or one
        // longer than the query: "firfox" finds "firefox" while it's typed.
        for (const QString& word : f.nameWords) {
            for (qsizetype length = w.size() - 1; length <= std::min(word.size(), w.size() + 1); ++length) {
                if (withinOneEdit(w, QStringView(word).left(length))) {
                    return Typo;
                }
            }
        }
    }
    if (w.size() >= 3 && looseSubsequence(f.name, w)) {
        return Subsequence;
    }
    if (anyStartsWith(f.commentWords, w)) {
        return CommentPrefix;
    }
    return NoMatch;
}

} // namespace

QString fold(QStringView text)
{
    if (isAscii(text)) {
        return text.toString().toLower();
    }
    const QString decomposed = text.toString().normalized(QString::NormalizationForm_D);
    QString out;
    out.reserve(decomposed.size());
    for (QChar c : decomposed) {
        if (!isMark(c)) {
            out.append(c);
        }
    }
    return out.toCaseFolded();
}

QStringList words(QStringView text)
{
    QStringList out;
    qsizetype start = -1;
    const auto flush = [&](qsizetype end) {
        if (start >= 0) {
            out.append(fold(text.sliced(start, end - start)));
            start = -1;
        }
    };
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar c = text[i];
        if (c.isLetterOrNumber() || (start >= 0 && isMark(c))) {
            if (start >= 0 && c.isUpper() && text[i - 1].isLower()) {
                flush(i);
            }
            if (start < 0) {
                start = i;
            }
        } else {
            flush(i);
        }
    }
    flush(text.size());
    return out;
}

QString commandName(const QStringList& arguments)
{
    qsizetype i = 0;
    const auto at = [&](qsizetype index) { return index < arguments.size() ? arguments.at(index) : QString(); };

    QString program = fileName(at(i));
    if (program == QLatin1String("env")) {
        // env [-i] [-u NAME] [-C DIR] [NAME=value]... program
        for (++i; i < arguments.size(); ++i) {
            const QString& argument = arguments.at(i);
            if (argument == QLatin1String("-u") || argument == QLatin1String("--unset")
                || argument == QLatin1String("-C") || argument == QLatin1String("--chdir")) {
                ++i;
            } else if (!argument.startsWith(u'-') && !argument.contains(u'=')) {
                break;
            }
        }
        program = fileName(at(i));
    }

    // sh -c "command arguments": the command, as if it were the Exec line.
    static const QStringList shells { QStringLiteral("sh"), QStringLiteral("bash"), QStringLiteral("dash"),
        QStringLiteral("zsh") };
    if (shells.contains(program) && at(i + 1) == QLatin1String("-c") && i + 2 < arguments.size()) {
        const QStringList script = arguments.at(i + 2).split(u' ', Qt::SkipEmptyParts);
        return script.isEmpty() || shells.contains(fileName(script.first())) ? QString() : commandName(script);
    }

    if ((program == QLatin1String("flatpak") || program == QLatin1String("snap"))
        && at(i + 1) == QLatin1String("run")) {
        const bool flatpak = program == QLatin1String("flatpak");
        for (qsizetype j = i + 2; j < arguments.size(); ++j) {
            const QString& argument = arguments.at(j);
            if (flatpak && argument.startsWith(QLatin1String("--command="))) {
                return fold(fileName(argument.mid(10)));
            }
            if (!argument.startsWith(u'-')) {
                // flatpak: org.gimp.GIMP -> gimp; snap: app.command -> app.
                return fold(flatpak ? argument.section(u'.', -1) : argument.section(u'.', 0, 0));
            }
        }
        return {};
    }
    if (at(i).startsWith(QLatin1String("/snap/bin/"))) {
        return fold(program.section(u'.', 0, 0));
    }
    if (program.endsWith(QLatin1String(".appimage"), Qt::CaseInsensitive)) {
        // Cursor-0.42.3-x86_64.AppImage -> cursor.
        static const QRegularExpression suffix(
            QStringLiteral(R"(([-_ .](x86[-_]64|amd64|aarch64|arm64|i686))?([-_ ]v?\d[\w.+-]*)?$)"),
            QRegularExpression::CaseInsensitiveOption);
        program.chop(9);
        program.remove(suffix);
    }
    return fold(program);
}

Fields prepare(const QString& name, const QString& genericName, const QString& keywords, const QString& comment,
    const QString& command)
{
    Fields f;
    f.name = fold(name).simplified();
    f.nameWords = words(name);
    for (const QString& word : std::as_const(f.nameWords)) {
        f.initials.append(word.front());
    }
    f.command = command;
    f.tagWords = words(genericName) + words(keywords);
    f.commentWords = words(comment);
    return f;
}

Query::Query(QStringView typed)
    : text(fold(typed).simplified())
    , words(text.split(u' ', Qt::SkipEmptyParts))
{
}

int tier(const Fields& f, const Query& query)
{
    if (query.words.isEmpty()) {
        return NoMatch;
    }
    if (query.words.size() == 1) {
        return wordTier(f, query.text);
    }
    // Several words: each must match somewhere, and the weakest decides;
    // unless the whole query matches the name better.
    int weakest = NoMatch;
    for (const QString& word : query.words) {
        const int t = wordTier(f, word);
        if (t == NoMatch) {
            weakest = NoMatch;
            break;
        }
        weakest = std::max(weakest, t);
    }
    int whole = NoMatch;
    if (f.name == query.text) {
        whole = ExactName;
    } else if (f.name.startsWith(query.text)) {
        whole = NamePrefix;
    } else if (f.name.contains(query.text)) {
        whole = Substring;
    }
    if (whole == NoMatch || weakest == NoMatch) {
        return std::max(whole, weakest);
    }
    return std::min(whole, weakest);
}

bool withinOneEdit(QStringView a, QStringView b)
{
    if (a.size() > b.size()) {
        std::swap(a, b);
    }
    const qsizetype length = a.size();
    if (b.size() - length > 1) {
        return false;
    }
    qsizetype i = 0;
    while (i < length && a[i] == b[i]) {
        ++i;
    }
    if (i == length) {
        return true; // equal, or one letter added at the end
    }
    if (b.size() > length) {
        return a.sliced(i) == b.sliced(i + 1); // one letter added
    }
    if (a.sliced(i + 1) == b.sliced(i + 1)) {
        return true; // one letter changed
    }
    return i + 1 < length && a[i] == b[i + 1] && a[i + 1] == b[i] && a.sliced(i + 2) == b.sliced(i + 2);
}

bool looseSubsequence(QStringView text, QStringView letters)
{
    if (letters.isEmpty()) {
        return true;
    }
    // A cheap rejection first: the letters in order at all.
    for (qsizetype i = 0, j = 0; j < letters.size(); ++i) {
        if (i == text.size()) {
            return false;
        }
        if (text[i] == letters[j]) {
            ++j;
        }
    }
    // Then every position each letter can take, from those the previous
    // letter could: one pass over the text per letter.
    QVarLengthArray<bool, 64> first(text.size(), false);
    QVarLengthArray<bool, 64> second(text.size(), false);
    bool* reach = first.data();
    bool* next = second.data();
    for (qsizetype i = 0; i < text.size(); ++i) {
        reach[i] = text[i] == letters[0] && isWordStart(text, i);
    }
    for (qsizetype k = 1; k < letters.size(); ++k) {
        qsizetype last = -1; // the latest reachable position before i
        bool any = false;
        for (qsizetype i = 0; i < text.size(); ++i) {
            next[i] = text[i] == letters[k] && any && (i - last - 1 <= 3 || isWordStart(text, i));
            if (reach[i]) {
                last = i;
                any = true;
            }
        }
        std::swap(reach, next);
    }
    return std::any_of(reach, reach + text.size(), [](bool r) { return r; });
}

} // namespace AppSearch
