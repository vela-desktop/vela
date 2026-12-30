// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-FileCopyrightText: 2026 Lowell137
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "themetypes.h"

#include <QByteArray>
#include <QMap>
#include <QVariantList>

class QIODevice;

// Theme files (docs/configuration.md, "Theme files"): the values Theme.qml
// and Styles.qml take over Vela's own, and the blur the compositor draws
// behind the shell's panels. Two kinds, like Windhawk's theme and its three
// stylers:
//
//   theme=<name>                  themes/<name>.conf: a complete look, colors
//                                 and radii of the shell and the apps, and
//                                 any surface's keys
//   taskbar-style=<name>          themes/taskbar/<name>.conf
//   startmenu-style=<name>        themes/startmenu/<name>.conf
//   notifications-style=<name>    themes/notifications/<name>.conf (quick
//                                 settings and the notification center)
//
// A style is the user's own choice for one surface, over the theme: it may
// only set that surface's keys and the blur's (belongsTo()).
//
// `key=value` lines and `#` comments:
//
//   <token>, dark.<token>, light.<token>   a token, for both modes or one;
//                                          a color (#RRGGBB, #AARRGGBB), a
//                                          number or one of Vela's layouts
//                                          (variants()), as the token's type
//                                          says
//   blur-saturation, blur-strength,        the blur behind Vela's acrylic
//   blur-tint                              surfaces, which the compositor
//                                          draws (blurLook()); numbers, for
//                                          both modes
//   inherits=<name>                        the theme (or style of the same
//                                          surface) this one starts from
//   schema-version=1                       the format; another one is not used
//
// The first comment line names the file ("# Window Glass: ...") and a
// "# Original author: <name>" line among the first comments credits it.
// Vela's own look is a theme too, themes/vela.conf ("Vela Official"): it sets
// no token, and it is the one used when theme= names none.
//
// The user's files (~/.config/vela/themes/) win over the installed ones
// (the data directories: a package, or a nested run's XDG_DATA_DIRS).
namespace vela::themes {

struct Token;

const LayerInfo& layerInfo(Layer layer);

// "taskbar" -> Taskbar; "" -> Theme; anything else -> LayerCount.
Layer layerFor(const QString& surface);

// The theme when vela.conf names none: Vela Official.
QString defaultTheme();

// The format this Vela reads; a file asking for another one is not used.
constexpr int schemaVersion = 1;
// The longest inherits= chain: more is a mistake, not a theme.
constexpr int maxChain = 16;
// The largest file read: themes are a few hundred bytes, so anything bigger
// is a mistake, and never read into memory whole.
constexpr qint64 maxFileSize = 64 * 1024;

// A name is a file name without ".conf": nothing that leads elsewhere.
bool validName(const QString& name);

bool isBlurKey(const QString& key);

// The compositor's "blur-look <scope> <saturation> <strength> <tint> <glass>"
// for a theme or a panel ("*", or its layer namespace): its blur-* keys, -1
// (Vela's own) for each it leaves out. glass: the panel has a style of its
// own (glass from 4% alpha). The compositor keeps each value within its range
// (compositor/src/scene/scene.h).
QByteArray blurLook(const QByteArray& scope, const QVariantMap& theme, bool glass = false);

// A token's type, from its property in Theme.qml or Styles.qml; nullptr when
// neither has it.
const Token* token(const QString& name);

// The layouts each variant key may name: Vela's own implementations, never
// code from a theme. Styles.qml lays each of them out.
const QMap<QString, QStringList>& variants();

// Whether a key (without dark./light.) may be set by a file of this layer: a
// theme sets anything, a style its own surface's keys and the blur's.
bool belongsTo(const QString& key, Layer layer);

Choice configured(const QString& velaConf);

// theme= of a vela.conf; Vela Official without one.
QString configuredName(const QString& velaConf);

// The directories a layer's files are looked up in, the user's first: those
// that exist, for the list and the file watchers.
// Where your own themes, or a surface's styles, go: ~/.config/vela/themes/
// and its taskbar/, startmenu/, notifications/ (they may not exist yet).
QString userDirectory(Layer layer = Theme);

QStringList directories(Layer layer = Theme);

// What to watch for a layer's files: its directories (directories()) and,
// while the user's own doesn't exist yet, the nearest directory above it that
// does, so that one created later (~/.config/vela/themes/) is noticed and
// watched in turn.
QStringList watchedDirectories(Layer layer = Theme);

// A color as theme files write it: #RRGGBB or #AARRGGBB, nothing else.
bool validColor(const QString& value);

// The file of a theme or style, or empty when the name is not valid or not
// installed.
QString locate(const QString& name, Layer layer = Theme);

QString kindName(Problem::Kind kind);

// For the log: "theme <file>:<line>: <what>, and what happens".
QString describe(const Problem& p);

// For Settings: { kind, file, line, key, value }.
QVariantMap toVariant(const Problem& p);

// One file: its tokens (a color as QColor, a number as double, a variant as
// its name), what it inherits
// and its format, and what is wrong in it (each also logged).
struct File {
    QVariantMap tokens;
    QString parent;
    int parentLine = 0;
    QString schema; // empty: not given, the current one
    int schemaLine = 0;
    QList<Problem> problems;
};

File read(QIODevice& in, const QString& origin = QString(), Layer layer = Theme);

Resolved resolve(const QString& name, Layer layer = Theme);

// The taskbar's layout in a theme with its styles (merged tokens), in one
// mode: the one rule that Styles.qml and Taskbar.qml draw with, and that
// Start's placement (main.cpp) and Settings (the alignment, the preview)
// read. A floating bar is a pill off the screen's edges; a fitted one is as
// wide as its apps and places them itself, whatever the alignment says:
// centered, or with the tray in a pill of its own at the screen's right edge
// and the apps centered (edge 1) or at the left (edge 2).
struct TaskbarLayout {
    QString variant = QStringLiteral("default"); // taskbar-variant
    int margin = 0; // taskbar-margin, 0 to 24
    int radius = 0; // taskbar-radius, 0 to 48
    bool floating = false; // a margin or a radius
    bool fit = false; // floating and as wide as its apps (taskbar-fit)
    int edge = 0; // taskbar-edge while fitted, else 0

    // The apps, and Start with them, at the screen's left: the alignment's
    // choice, unless the pill places them.
    bool appsAtLeft(const QString& alignment) const { return fit ? edge == 2 : alignment == QLatin1String("left"); }
};

// The keys it reads: declared in common/controls/surface-tokens.txt (checked
// by shell-themefile) alongside the keys Styles.qml reads itself.
TaskbarLayout taskbarLayout(const QVariantMap& tokens, bool light);

// Whether a file's tokens set the taskbar's layout in a mode (any of the keys
// above, for both modes or that one): a taskbar style that does decides it
// over the theme.
bool setsTaskbarLayout(const QVariantMap& tokens, bool light);

Loaded load(const Choice& choice);

Loaded loadConfigured(const QString& velaConf);

// The installed themes ("") or a surface's styles ("taskbar"...), by name:
// { name, text, author }. The text is the name the first line gives
// ("# Window Glass: ..."), else the file name; the author, the "# Original
// author:" line's ("" without one). The user's win over the installed ones
// of the same name; Vela Official comes first.
QVariantList available(const QString& surface = QString());

// The folders the pictures are in, those there are: each themes directory's
// screenshots/ and every folder under it (a theme's own too), for Settings to
// watch, so that a picture added shows at once.
QStringList pictureDirectories();

// The installed themes ("") or a surface's styles, with their pictures:
// { name, text, author, images: [file URLs] }. A theme's picture is the
// desktop in it; a style's, its surface. Those without a picture are listed
// too, with none.
QVariantList gallery(const QString& surface);

// A surface as a theme draws it, without styles: what "From the theme" shows.
// A theme without pictures of its own, your own mostly, shows those of the
// first theme in its inherits= chain that has them: { images: [file URLs],
// from: the name of the theme they show }, empty when none has.
QVariantMap themeSurfacePictures(const QString& theme, const QString& surface);

// What Settings calls a theme ("") or a surface's style: the name its file's
// first line gives (available()), "" when it isn't installed.
QString displayName(const QString& surface, const QString& name);

} // namespace vela::themes
