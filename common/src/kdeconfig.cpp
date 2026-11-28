// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "kdeconfig.h"

extern "C" {
#include "cursor_size.h"
}

#include <QByteArrayList>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QLockFile>
#include <QSaveFile>
#include <QStandardPaths>
#include <QStringList>
#include <QVariant>

#include <algorithm>

namespace vela::kde {

namespace {

// The flags of a suffix made only of "[$x]" parts ("" when there is none);
// nullopt when another bracket is in it: a locale ("key[it]") or a subgroup
// ("[Group][Sub]").
std::optional<QString> flagsOf(QStringView rest)
{
    QString flags;
    while (!rest.isEmpty()) {
        const qsizetype close = rest.indexOf(u']');
        if (!rest.startsWith(u"[$") || close < 0) {
            return std::nullopt;
        }
        flags += rest.mid(2, close - 2);
        rest = rest.mid(close + 1);
    }
    return flags;
}

// One line of the file, trimmed as KConfig trims it.
struct Line {
    enum Kind { Blank, Comment, Group, Key } kind = Blank;
    QString name; // the group, or the key without its flags
    std::optional<QString> flags; // nullopt: a locale or a subgroup
    QString value; // as written (escaped)
};

Line parse(const QString& raw)
{
    Line line;
    const QString text = raw.trimmed();
    if (text.isEmpty()) {
        return line;
    }
    if (text.startsWith(u'#')) {
        line.kind = Line::Comment;
        return line;
    }
    if (text.startsWith(u'[')) {
        line.kind = Line::Group;
        const qsizetype close = text.indexOf(u']');
        if (close < 0) {
            return line; // no name: matches no group
        }
        line.name = text.mid(1, close - 1);
        line.flags = flagsOf(QStringView(text).mid(close + 1));
        return line;
    }
    const qsizetype eq = text.indexOf(u'=');
    if (eq <= 0) {
        line.kind = Line::Comment; // not an entry: kept, never matched
        return line;
    }
    line.kind = Line::Key;
    const QString key = text.left(eq).trimmed();
    const qsizetype bracket = key.indexOf(u'[');
    line.name = bracket < 0 ? key : key.left(bracket);
    line.flags = bracket < 0 ? QString() : flagsOf(QStringView(key).mid(bracket));
    line.value = text.mid(eq + 1).trimmed();
    return line;
}

bool readAll(const QString& path, QByteArray* data)
{
    QFile file(path);
    if (!file.exists()) {
        data->clear();
        return true;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    *data = file.readAll();
    return file.error() == QFileDevice::NoError;
}

// What one file says of a key: its value (nullopt: not set, or deleted
// with "[$d]"), whether it sets it at all, and whether it makes it
// immutable for the files above it (the file, the group or the key).
struct Scan {
    bool ok = true; // read to the end
    bool set = false;
    std::optional<QString> value;
    bool locked = false;
    bool fileLocked = false;
};

Scan scan(const QString& path, const QString& group, const QString& key)
{
    Scan result;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return result; // missing or unreadable: as if empty
    }
    bool inside = false;
    bool seenGroup = false;
    while (!file.atEnd()) {
        const Line line = parse(QString::fromUtf8(file.readLine()));
        if (line.kind == Line::Group) {
            // "[$i]" alone at the top: the whole file.
            if (!seenGroup && line.name == QLatin1String("$i") && line.flags && line.flags->isEmpty()) {
                result.fileLocked = true;
                continue;
            }
            seenGroup = true;
            inside = line.flags && line.name == group;
            if (inside && line.flags->contains(u'i')) {
                result.locked = true;
            }
        } else if (inside && line.kind == Line::Key && line.flags && line.name == key) {
            result.set = true;
            // "[$d]": KDE's mark for a key deleted over the files below.
            result.value = line.flags->contains(u'd') ? std::nullopt : std::optional(unescape(line.value));
            if (line.flags->contains(u'i')) {
                result.locked = true;
            }
        }
    }
    result.ok = file.error() == QFileDevice::NoError;
    result.locked = result.locked || result.fileLocked;
    return result;
}

// Applies one entry to the lines; false when KDE marks it immutable.
bool apply(QByteArrayList& lines, const Entry& entry)
{
    bool inside = false;
    bool groupFound = false;
    qsizetype groupEnd = -1; // the last line that belongs to the group
    QList<qsizetype> keyLines;
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const Line line = parse(QString::fromUtf8(lines[i]));
        switch (line.kind) {
        case Line::Group:
            // "[$i]" alone (at the top of the file) makes the whole file
            // immutable.
            if (line.name == QLatin1String("$i")) {
                return false;
            }
            inside = line.flags && line.name == entry.group;
            if (inside) {
                if (line.flags->contains(u'i')) {
                    return false;
                }
                groupFound = true;
                groupEnd = i;
            }
            break;
        case Line::Key:
            if (inside) {
                groupEnd = i;
                if (line.flags && line.name == entry.key) {
                    if (line.flags->contains(u'i')) {
                        return false;
                    }
                    keyLines.append(i);
                }
            }
            break;
        case Line::Comment:
            if (inside) {
                groupEnd = i;
            }
            break;
        case Line::Blank: break;
        }
    }
    if (!entry.value) {
        // Removed: the files below (a Global Theme's, the system's) decide.
        for (qsizetype i = keyLines.size() - 1; i >= 0; --i) {
            lines.removeAt(keyLines[i]);
        }
        return true;
    }
    const QByteArray written = (entry.key + u'=' + escape(*entry.value)).toUtf8();
    if (!keyLines.isEmpty()) {
        for (const qsizetype i : std::as_const(keyLines)) {
            lines[i] = written;
        }
    } else if (groupFound) {
        lines.insert(groupEnd + 1, written);
    } else {
        if (!lines.isEmpty() && !lines.constLast().trimmed().isEmpty()) {
            lines.append(QByteArray());
        }
        lines.append((u'[' + entry.group + u']').toUtf8());
        lines.append(written);
    }
    return true;
}

void send(const QString& path, const QString& interface, const QString& member, const QVariantList& arguments = {})
{
    QDBusMessage message = QDBusMessage::createSignal(path, interface, member);
    message.setArguments(arguments);
    QDBusConnection::sessionBus().send(message);
}

} // namespace

QString configPath(const QString& file)
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + u'/' + file;
}

QStringList configFiles(const QString& file)
{
    const QString home = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    QStringList files { home + u'/' + file, home + QStringLiteral("/kdedefaults/") + file };
    // The user's directory first, then XDG_CONFIG_DIRS (/etc/xdg when it
    // names none). A directory listed twice (kdedefaults already in
    // XDG_CONFIG_DIRS, as Plasma's session sets it) is read once, where it
    // counts most.
    const QStringList dirs = QStandardPaths::standardLocations(QStandardPaths::GenericConfigLocation);
    for (const QString& dir : dirs) {
        const QString path = dir + u'/' + file;
        if (!files.contains(path)) {
            files.append(path);
        }
    }
    return files;
}

std::optional<QString> read(const QStringList& files, const QString& group, const QString& key)
{
    std::optional<QString> value;
    // From the least important up: each overrides what is below, but what
    // below is immutable.
    for (qsizetype i = files.size() - 1; i >= 0; --i) {
        const Scan file = scan(files[i], group, key);
        if (!file.ok) {
            return std::nullopt; // read only in part: nothing rather than a mix
        }
        if (file.set) {
            value = file.value;
        }
        if (file.locked) {
            break;
        }
    }
    return value;
}

std::optional<QString> read(const QString& path, const QString& group, const QString& key)
{
    return read(QStringList { path }, group, key);
}

std::optional<QString> readConfig(const QString& file, const QString& group, const QString& key)
{
    return read(configFiles(file), group, key);
}

bool usableCursorTheme(const QString& theme)
{
    return !theme.isEmpty() && theme != QLatin1String(".") && theme != QLatin1String("..") && !theme.contains(u'/')
        && std::none_of(
            theme.cbegin(), theme.cend(), [](QChar ch) { return ch.unicode() < 32 || ch.unicode() == 127; });
}

ConfiguredCursor configuredCursor()
{
    ConfiguredCursor cursor;
    const QStringList files = configFiles(QStringLiteral("kcminputrc"));
    const std::optional<QString> theme = read(files, QStringLiteral("Mouse"), QStringLiteral("cursorTheme"));
    if (theme && usableCursorTheme(*theme)) {
        cursor.theme = theme;
    }
    bool ok = false;
    const int size = read(files, QStringLiteral("Mouse"), QStringLiteral("cursorSize")).value_or(QString()).toInt(&ok);
    if (ok && size >= VELA_CURSOR_SIZE_MIN && size <= VELA_CURSOR_SIZE_MAX) {
        cursor.size = size;
    }
    return cursor;
}

bool write(const QString& path, const QList<Entry>& entries)
{
    if (entries.isEmpty()) {
        return true;
    }
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        return false;
    }
    // KConfig's lock: a KDE app saving the same file at the same moment
    // can't interleave with this one. Never wait long on the GUI thread.
    QLockFile lock(path + QStringLiteral(".lock"));
    if (!lock.tryLock(500)) {
        return false;
    }
    QByteArray original;
    if (!readAll(path, &original)) {
        return false;
    }
    // Bytes, not text: a line that isn't UTF-8 stays as it was.
    QByteArrayList lines;
    if (!original.isEmpty()) {
        lines = original.split('\n');
        if (lines.constLast().isEmpty()) {
            lines.removeLast(); // the final newline
        }
    }
    for (const Entry& entry : entries) {
        if (!apply(lines, entry)) {
            return false;
        }
    }
    const QByteArray data = lines.isEmpty() ? QByteArray() : lines.join('\n') + '\n';
    if (data == original) {
        return true;
    }
    // QSaveFile keeps the permissions of the file it replaces and writes
    // through a symbolic link to its target.
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size()) {
        return false;
    }
    return file.commit();
}

bool writeConfig(const QString& file, const QList<Entry>& entries)
{
    const QStringList files = configFiles(file);
    for (qsizetype i = 1; i < files.size(); ++i) {
        for (const Entry& entry : entries) {
            if (scan(files[i], entry.group, entry.key).locked) {
                return false; // the administrator's (or a Global Theme's) lock
            }
        }
    }
    return write(files.constFirst(), entries);
}

void notifyChanged(const QString& path, const QList<Entry>& entries)
{
    // KConfig's object path is "/" and the file's name, every character that
    // can't be in a D-Bus path made '_' (kconfigDBusSanitizePath()), as
    // KConfigWatcher listens for it.
    QString name = QFileInfo(path).fileName();
    if (name.isEmpty()) {
        return;
    }
    for (QChar& ch : name) {
        if (!((ch >= u'a' && ch <= u'z') || (ch >= u'A' && ch <= u'Z') || (ch >= u'0' && ch <= u'9') || ch == u'_')) {
            ch = u'_';
        }
    }
    QHash<QString, QByteArrayList> changes;
    for (const Entry& entry : entries) {
        QByteArrayList& keys = changes[entry.group];
        if (!keys.contains(entry.key.toUtf8())) {
            keys.append(entry.key.toUtf8());
        }
    }
    qDBusRegisterMetaType<QByteArrayList>();
    qDBusRegisterMetaType<QHash<QString, QByteArrayList>>();
    send(u'/' + name, QStringLiteral("org.kde.kconfig.notify"), QStringLiteral("ConfigChanged"),
        { QVariant::fromValue(changes) });
}

void notifyGlobalChange(GlobalChange change)
{
    send(QStringLiteral("/KGlobalSettings"), QStringLiteral("org.kde.KGlobalSettings"), QStringLiteral("notifyChange"),
        { static_cast<int>(change), 0 });
}

void refreshFonts()
{
    send(QStringLiteral("/KDEPlatformTheme"), QStringLiteral("org.kde.KDEPlatformTheme"),
        QStringLiteral("refreshFonts"));
}

void iconLoaderChanged()
{
    send(QStringLiteral("/KIconLoader"), QStringLiteral("org.kde.KIconLoader"), QStringLiteral("iconChanged"), { 0 });
}

QString escape(const QString& value)
{
    QString out;
    out.reserve(value.size());
    for (qsizetype i = 0; i < value.size(); ++i) {
        const QChar ch = value[i];
        if (ch == u' ' && (i == 0 || i == value.size() - 1)) {
            out += QStringLiteral("\\s"); // trimmed by readers otherwise
        } else if (ch == u'\\') {
            out += QStringLiteral("\\\\");
        } else if (ch == u'\n') {
            out += QStringLiteral("\\n");
        } else if (ch == u'\t') {
            out += QStringLiteral("\\t");
        } else if (ch == u'\r') {
            out += QStringLiteral("\\r");
        } else if (ch.unicode() < 32) {
            out += QStringLiteral("\\x%1").arg(int(ch.unicode()), 2, 16, QLatin1Char('0'));
        } else {
            out += ch;
        }
    }
    return out;
}

QString unescape(const QString& value)
{
    // On UTF-8 bytes, as KConfig: "\xNN" is a byte, and a character of more
    // than one is several of them.
    const QByteArray in = value.toUtf8();
    QByteArray out;
    out.reserve(in.size());
    const auto hex = [](char c) {
        return c >= '0' && c <= '9' ? c - '0'
            : c >= 'a' && c <= 'f'  ? c - 'a' + 10
            : c >= 'A' && c <= 'F'  ? c - 'A' + 10
                                    : -1;
    };
    for (qsizetype i = 0; i < in.size(); ++i) {
        const char ch = in[i];
        if (ch != '\\' || i + 1 == in.size()) {
            out += ch;
            continue;
        }
        const char next = in[++i];
        if (next == 's') {
            out += ' ';
        } else if (next == 't') {
            out += '\t';
        } else if (next == 'n') {
            out += '\n';
        } else if (next == 'r') {
            out += '\r';
        } else if (next == '\\' || next == ';' || next == ',') {
            out += next;
        } else if (next == 'x' && i + 2 < in.size() && hex(in[i + 1]) >= 0 && hex(in[i + 2]) >= 0) {
            out += char(hex(in[i + 1]) * 16 + hex(in[i + 2]));
            i += 2;
        } else {
            out += '\\'; // unknown: kept, as KConfig keeps it
            out += next;
        }
    }
    return QString::fromUtf8(out);
}

} // namespace vela::kde
