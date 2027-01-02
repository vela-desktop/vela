// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-FileCopyrightText: 2026 Lowell137
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QList>
#include <QString>
#include <QStringList>
#include <QVariantMap>

#include <array>

namespace vela::themes {

// The layers, in the order they apply: the theme, then each surface's style.
enum Layer { Theme, Taskbar, StartMenu, Notifications, LayerCount };

struct LayerInfo {
    const char* key; // in vela.conf
    const char* directory; // under themes/, "" for the theme
};

// The theme when vela.conf names none: Vela Official.
QString defaultTheme();

// The chosen names in a vela.conf, by layer: "" where none, but the theme
// (defaultTheme()); the last line wins if a key is there twice (like the
// compositor).
using Choice = std::array<QString, LayerCount>;

// What is wrong in a theme or style, where. Settings lists them
// (Personalization > Themes) and the log has them in English (describe()).
struct Problem {
    enum Kind {
        NotKeyValue, // a line without key=value
        UnknownToken, // a key no token is for
        ExpectsColor, // a color token with something else
        ExpectsNumber, // a number token with something else
        UnknownVariant, // a variant key naming no layout of Vela's
        OtherSurface, // a style setting another surface's key
        InvalidParent, // inherits= with a name that can't be a theme
        MissingParent, // inherits= a theme that isn't installed
        InheritanceCycle, // inherits= back into the chain
        ChainTooLong, // more than maxChain themes
        UnsupportedSchema, // schema-version= other than schemaVersion
        TooLarge, // a file over maxFileSize
    };
    Kind kind {};
    QString file;
    int line = 0;
    QString key;
    QString value;

    bool operator==(const Problem&) const = default;
};

// A theme or style as Theme.qml takes it: its tokens over its parents', the
// files it was made of (its own first) and everything wrong on the way. One
// that isn't installed has no files: Vela's own look.
struct Resolved {
    QVariantMap tokens;
    QStringList files;
    QList<Problem> problems;

    // Keep an unreadable parent separate from the files that contributed
    // tokens. A live consumer must be able to follow its repair too.
    QString unreadable;

    bool complete() const;
    bool operator==(const Resolved&) const = default;
};

// A token's value as Theme.qml's themed() finds it: "dark.<key>" or
// "light.<key>" for the mode, else "<key>"; invalid when the theme lacks it.
inline QVariant themed(const QVariantMap& theme, const QString& key, bool light)
{
    const QString modeKey = (light ? QStringLiteral("light.") : QStringLiteral("dark.")) + key;
    return theme.contains(modeKey) ? theme.value(modeKey) : theme.value(key);
}

// The chosen theme and styles of a vela.conf, each resolved on its own (a
// panel's blur look comes from the theme and its own style only), and merged
// (what Theme.qml and Styles.qml take: a style's keys over the theme's).
struct Loaded {
    std::array<Resolved, LayerCount> layers;

    QVariantMap merged() const
    {
        QVariantMap map;
        for (const Resolved& layer : layers) {
            map.insert(layer.tokens);
        }
        return map;
    }
    // The theme with just one surface's style.
    QVariantMap withStyle(Layer layer) const
    {
        QVariantMap map = layers[Theme].tokens;
        if (layer != Theme && layer < LayerCount) {
            map.insert(layers[layer].tokens);
        }
        return map;
    }
    // Whether a surface has a look of its own: a style chosen for it and
    // installed, or the theme's keys for it (a complete look, Window Glass's
    // pill taskbar). Its blur is then rounded like it, glass from 4% alpha.
    // Colors Theme.qml shares (taskbar) and the blur's keys don't count.
    bool styled(Layer layer) const;
    // Every file read, for the watchers.
    QStringList files() const
    {
        QStringList all;
        for (const Resolved& layer : layers) {
            all += layer.files;
        }
        return all;
    }
    // A configured package must be present in full. Vela Official also
    // works from the controls' built-in defaults in a standalone build.
    bool complete(const Choice& choice) const;
    QStringList watchedFiles() const;
    bool operator==(const Loaded&) const = default;
};

} // namespace vela::themes
