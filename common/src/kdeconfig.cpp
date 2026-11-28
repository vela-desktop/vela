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

#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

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
    if (eq < 0) {
        // KConfig writes a deleted key as "key[$d]", with no '='.
        const qsizetype bracket = text.indexOf(u'[');
        const std::optional<QString> flags =
            bracket > 0 ? flagsOf(QStringView(text).mid(bracket)) : std::optional<QString>();
        if (flags && flags->contains(u'd')) {
            line.kind = Line::Key;
            line.name = text.left(bracket).trimmed();
            line.flags = flags;
            return line;
        }
    }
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

// Opens `path` for reading only when it is a regular file, without ever
// waiting: a FIFO at the path would block a plain open until a writer
// comes (the compositor's reader refuses such files the same way).
// *missing: there is no file at all.
bool openRegular(QFile& file, const QString& path, bool* missing = nullptr)
{
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (missing) {
        *missing = fd < 0 && errno == ENOENT;
    }
    if (fd < 0) {
        return false;
    }
    struct stat status = {};
    if (::fstat(fd, &status) != 0 || !S_ISREG(status.st_mode)
        || !file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
        ::close(fd);
        return false;
    }
    return true;
}

bool readAll(const QString& path, QByteArray* data)
{
    QFile file;
    bool missing = false;
    if (!openRegular(file, path, &missing)) {
        data->clear();
        return missing;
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
};

// The keys of `group` in one pass through the file, so that they come from
// the same version of it.
QList<Scan> scan(const QString& path, const QString& group, const QStringList& keys)
{
    QList<Scan> results(keys.size());
    QFile file;
    if (!openRegular(file, path)) {
        return results; // missing, unreadable or not a file: as if empty
    }
    bool inside = false;
    bool groupLocked = false; // this section of the group is immutable
    bool seenGroup = false;
    bool fileLocked = false;
    QList<bool> frozen(keys.size(), false); // set by an immutable line: later ones don't count
    while (!file.atEnd()) {
        const Line line = parse(QString::fromUtf8(file.readLine()));
        if (line.kind == Line::Group) {
            // "[$i]" alone at the top: the whole file.
            if (!seenGroup && line.name == QLatin1String("$i") && line.flags && line.flags->isEmpty()) {
                fileLocked = true;
                continue;
            }
            seenGroup = true;
            inside = line.flags && line.name == group;
            groupLocked = inside && line.flags->contains(u'i');
            if (groupLocked) {
                for (Scan& result : results) {
                    result.locked = true;
                }
            }
            continue;
        }
        if (!inside || line.kind != Line::Key || !line.flags) {
            continue;
        }
        const qsizetype k = keys.indexOf(line.name);
        if (k < 0 || frozen[k]) {
            continue;
        }
        Scan& result = results[k];
        result.set = true;
        // "[$d]": KDE's mark for a key deleted over the files below.
        result.value = line.flags->contains(u'd') ? std::nullopt : std::optional(unescape(line.value));
        // As KConfig: an immutable entry keeps its value over the same key
        // later in the file, and over every file above.
        if (line.flags->contains(u'i') || groupLocked || fileLocked) {
            frozen[k] = true;
            result.locked = true;
        }
    }
    const bool ok = file.error() == QFileDevice::NoError;
    for (Scan& result : results) {
        result.ok = ok;
        result.locked = result.locked || fileLocked;
    }
    return results;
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

QList<std::optional<QString>> read(const QStringList& files, const QString& group, const QStringList& keys)
{
    QList<std::optional<QString>> values(keys.size());
    QList<bool> locked(keys.size(), false);
    // From the least important up: each overrides what is below, but what
    // below is immutable. Each key on its own.
    for (qsizetype i = files.size() - 1; i >= 0; --i) {
        const QList<Scan> file = scan(files[i], group, keys);
        for (qsizetype k = 0; k < keys.size(); ++k) {
            if (!file[k].ok) {
                return QList<std::optional<QString>>(keys.size()); // read in part: nothing rather than a mix
            }
            if (locked[k]) {
                continue;
            }
            if (file[k].set) {
                values[k] = file[k].value;
            }
            locked[k] = file[k].locked;
        }
    }
    return values;
}

std::optional<QString> read(const QStringList& files, const QString& group, const QString& key)
{
    return read(files, group, QStringList { key }).constFirst();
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

std::optional<int> cursorSizeOf(const QString& text)
{
    // Digits only (an optional sign), as the compositor's strtol() with its
    // end check takes them: no space around them, decoded or not.
    if (text.isEmpty() || text.trimmed() != text) {
        return std::nullopt;
    }
    bool ok = false;
    const int size = text.toInt(&ok, 10);
    if (!ok || size < VELA_CURSOR_SIZE_MIN || size > VELA_CURSOR_SIZE_MAX) {
        return std::nullopt;
    }
    return size;
}

ConfiguredCursor configuredCursor()
{
    ConfiguredCursor cursor;
    // Both in one pass through each file: a theme and a size of the same
    // version of it.
    const QList<std::optional<QString>> values = read(configFiles(QStringLiteral("kcminputrc")),
        QStringLiteral("Mouse"), { QStringLiteral("cursorTheme"), QStringLiteral("cursorSize") });
    if (values[0] && usableCursorTheme(*values[0])) {
        cursor.theme = values[0];
    }
    if (const std::optional<int> size = cursorSizeOf(values[1].value_or(QString()))) {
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
    const QByteArrayList before = lines;
    for (const Entry& entry : entries) {
        if (!apply(lines, entry)) {
            return false;
        }
    }
    if (lines == before) {
        return true; // nothing new: the file as it is, its last line too
    }
    // The last line keeps the newline it had (none, if it is untouched and
    // had none); a new or rewritten last line ends with one.
    const bool newline = original.isEmpty() || original.endsWith('\n') || before.isEmpty() || lines.isEmpty()
        || lines.constLast() != before.constLast();
    const QByteArray data = lines.isEmpty() ? QByteArray() : lines.join('\n') + (newline ? "\n" : "");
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
            // Locked, or read only in part (its lock may be past where the
            // read stopped): what is written would not count.
            const Scan lower = scan(files[i], entry.group, QStringList { entry.key }).constFirst();
            if (!lower.ok || lower.locked) {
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
