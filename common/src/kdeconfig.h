// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// KDE's configuration files (kdeglobals, kcminputrc), read and written as
// KConfig does, without KDE: Vela shares the system font, the icon theme and
// the cursor theme with KDE and Qt apps through them, and works the same
// whether Plasma (or kwriteconfig6) is installed or not
// (docs/system-appearance.md). The compositor reads them with the same rules
// (compositor/src/kde_config.h).
//
// QSettings is not a KConfig reader: it maps [General] to its own top-level
// keys, reads "Noto Sans,10,-1,5,400" as a list and writes values with commas
// in quotes that KDE then keeps. These functions edit the file line by line
// and leave every other line as it was, byte for byte.

#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

namespace vela::kde {

// $XDG_CONFIG_HOME/<file> (~/.config/<file>): the user's file, the one
// written.
QString configPath(const QString& file);

// The files KConfig reads for <file>, most important first: the user's,
// Plasma's Global Theme defaults (kdedefaults/<file> beside it), then
// <file> in each XDG_CONFIG_DIRS directory (/etc/xdg).
QStringList configFiles(const QString& file);

// The value of `key` in `[group]` across `files` (most important first), as
// KConfig reads it: a more important file overrides the others key by key,
// unless a less important one marks the file ("[$i]" at its top), the group
// or the key immutable; escapes (\s, \t, \n, \\, \xNN) resolved, the last
// line of the key in a file winning, keys with a locale ("key[it]") left
// out, "key[$d]" deleting it. nullopt when no file sets it.
std::optional<QString> read(const QStringList& files, const QString& group, const QString& key);
// Several keys of the group in one pass through each file: values of the
// same version of each (an empty list's entry when not set).
QList<std::optional<QString>> read(const QStringList& files, const QString& group, const QStringList& keys);
// One file (an index.theme, a test's).
std::optional<QString> read(const QString& path, const QString& group, const QString& key);
// <file>'s cascade (configFiles()).
std::optional<QString> readConfig(const QString& file, const QString& group, const QString& key);

// The pointer chosen in KDE's kcminputrc ([Mouse] cursorTheme and
// cursorSize, its cascade), each only when it is set and the compositor
// would take it (compositor/src/cursor_config.c): a name that can only name
// a theme, a whole size from 8 to 256.
struct ConfiguredCursor {
    std::optional<QString> theme;
    std::optional<int> size;
};
ConfiguredCursor configuredCursor();
// A cursor size as the compositor takes it: digits with no space around
// them, from 8 to 256.
std::optional<int> cursorSizeOf(const QString& text);
// A name that can only name a theme: not empty, not "." or "..", no '/' and
// no control characters (as vela_cursor_theme_valid()).
bool usableCursorTheme(const QString& theme);

struct Entry {
    QString group;
    QString key;
    std::optional<QString> value; // nullopt: the key removed, the files below decide
};

// Sets every entry in one atomic replacement of the file (created when
// missing), under KConfig's own lock (<file>.lock). Existing lines of a key
// are rewritten in place (removed for a nullopt value), a missing key goes
// at the end of its group, a missing group at the end of the file. false,
// with the file untouched, when it can't be read or written, or when the
// file marks a group or key immutable ([$i]).
bool write(const QString& path, const QList<Entry>& entries);
// The user's <file>, also refused when a file below it in the cascade makes
// one of the keys immutable: KDE would ignore what is written.
bool writeConfig(const QString& file, const QList<Entry>& entries);

// What `kwriteconfig6 --notify` sends after writing: KConfigWatcher's
// org.kde.kconfig.notify.ConfigChanged for those keys of that file, on the
// session bus.
void notifyChanged(const QString& path, const QList<Entry>& entries);

// KDE's session-wide change messages, for running KDE/Qt apps:
// KGlobalSettings.notifyChange (KDE's platform plugin rereads the icon theme
// on IconChanged), KDEPlatformTheme.refreshFonts (it rereads the fonts) and
// KIconLoader.iconChanged (KIconLoader empties its cache).
enum class GlobalChange {
    Font = 1,
    Icon = 4,
    Cursor = 5,
};
void notifyGlobalChange(GlobalChange change);
void refreshFonts();
void iconLoaderChanged();

// A value as KConfig writes it (the reverse of what read() resolves).
QString escape(const QString& value);
QString unescape(const QString& value);

} // namespace vela::kde
