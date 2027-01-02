// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIcon>
#include <QPalette>
#include <QPainter>
#include <QPixmap>
#include <QPixmapCache>
#include <QQuickImageProvider>
#include <QStandardPaths>
#include <QUrl>

#include <algorithm>

#include "breezeicons.h"
#include "kdeconfig.h"

namespace vela::icons {

// The theme applyIconTheme() last gave QIcon (null: none yet).
inline QString& themeSetByVela()
{
    static QString theme;
    return theme;
}

// The platform's icon theme, as it was before Vela set its own: once
// applyIconTheme() has set one, QIcon::themeName() is Vela's (the mode's
// variant), which must not count as the platform's choice. A theme set by
// someone else since counts.
inline QString platformTheme()
{
    static QString platform;
    const QString current = QIcon::themeName();
    if (themeSetByVela().isNull() || current != themeSetByVela()) {
        platform = current;
    }
    return platform;
}

} // namespace vela::icons

// The icon theme chosen for Vela and KDE apps: [Icons] Theme in kdeglobals
// (Settings writes it, hicolor too when that is the choice; a Global
// Theme's or the system's counts), else that of the platform theme asked for
// with QT_QPA_PLATFORMTHEME, else VELA_ICON_THEME or Breeze Dark. Read again
// at every call: a choice made in Settings applies without a restart.
namespace vela::icons {

// With no theme in kdeglobals: the platform's, else VELA_ICON_THEME or
// Breeze Dark. Without QT_QPA_PLATFORMTHEME, Qt picks the platform theme from
// XDG_CURRENT_DESKTOP, which in a Vela session only says which password
// manager is used: Vela:GNOME would give GNOME's Adwaita, without many of the
// icons Vela names (issue #431).
inline QString fallbackTheme()
{
    const QString platform = platformTheme();
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORMTHEME") || platform.isEmpty()
        || platform == QLatin1String("hicolor")) {
        return qEnvironmentVariable("VELA_ICON_THEME", QStringLiteral("breeze-dark"));
    }
    return platform;
}

} // namespace vela::icons

inline QString configuredIconTheme()
{
    const std::optional<QString> configured =
        vela::kde::readConfig(QStringLiteral("kdeglobals"), QStringLiteral("Icons"), QStringLiteral("Theme"));
    if (configured && !configured->isEmpty()) {
        return *configured;
    }
    return vela::icons::fallbackTheme();
}

// The theme without the user's own choice ("System default" in Settings): a
// Global Theme's or the system's kdeglobals, else the fallback.
inline QString defaultIconTheme()
{
    QStringList below = vela::kde::configFiles(QStringLiteral("kdeglobals"));
    below.removeFirst();
    const std::optional<QString> configured = vela::kde::read(below, QStringLiteral("Icons"), QStringLiteral("Theme"));
    if (configured && !configured->isEmpty()) {
        return *configured;
    }
    return vela::icons::fallbackTheme();
}

// The icon theme matching the light or dark mode: the "-dark" variant
// (breeze-dark) on dark, the normal one (breeze) on light, starting from the
// configured theme (which stays as it is: only Vela's apps take the variant).
// Call at startup, when the mode changes and when the theme does. With KDE's
// platform the icons come from KIconLoader, which colors the monochrome ones
// with the app's palette: that follows the mode too.
inline void applyIconTheme(bool light, const QString& base = configuredIconTheme())
{
    // Qt's generic platform theme can advertise only :/icons (for example
    // on a standalone Wayland desktop without the KDE platform plugin).
    // Preserve platform/custom paths and also discover installed XDG themes.
    QStringList paths = QIcon::themeSearchPaths();
    const QStringList wanted = vela::icons::themeDirectories();
    for (const QString& icons : wanted) {
        if (!paths.contains(icons)) {
            paths.append(icons);
        }
    }
    if (paths != QIcon::themeSearchPaths()) {
        QIcon::setThemeSearchPaths(paths);
    }
    QPalette palette = QGuiApplication::palette();
    const QColor text = light ? QColor(0x1b, 0x1b, 0x1b) : QColor(0xf3, 0xf3, 0xf6);
    const QColor background = light ? QColor(0xf3, 0xf3, 0xf3) : QColor(0x20, 0x20, 0x20);
    for (const QPalette::ColorGroup group : { QPalette::Active, QPalette::Inactive, QPalette::Disabled }) {
        palette.setColor(group, QPalette::WindowText, text);
        palette.setColor(group, QPalette::Text, text);
        palette.setColor(group, QPalette::ButtonText, text);
        palette.setColor(group, QPalette::Window, background);
        palette.setColor(group, QPalette::Base, background);
        palette.setColor(group, QPalette::Button, background);
    }
    const bool changed = palette != QGuiApplication::palette();
    if (changed) {
        QGuiApplication::setPalette(palette);
    }

    // The platform's theme, remembered before QIcon gets Vela's: "System
    // default" falls back to it later, even when a choice was saved.
    vela::icons::platformTheme();
    auto exists = [](const QString& name) {
        const QStringList paths = QIcon::themeSearchPaths();
        return std::any_of(paths.begin(), paths.end(),
            [&](const QString& dir) { return QFileInfo::exists(dir + u'/' + name + QStringLiteral("/index.theme")); });
    };
    QString plain = base;
    if (plain.endsWith(QLatin1String("-dark"))) {
        plain.chop(5);
    }
    const QString dark = plain + QStringLiteral("-dark");
    QString chosen = base;
    if (light && plain != base && exists(plain)) {
        chosen = plain;
    } else if (!light && dark != base && exists(dark)) {
        chosen = dark;
    }
    // Set again on a new palette too: Qt redraws the theme's icons.
    const bool themeChanged = QIcon::themeName() != chosen;
    if (changed || themeChanged) {
        QIcon::setThemeName(chosen);
        vela::icons::themeSetByVela() = chosen;
        // Already loaded icons have the old colors or theme: they're
        // reloaded. KIconLoader (KDE's platform) empties its cache when it
        // gets the signal KDE's icon module sends.
        QPixmapCache::clear();
        vela::kde::iconLoaderChanged();
    }
}

// "a|b|c": the first of these names that the icon theme has itself, else the
// last. Themes name some icons in their own way (batteryicon.h); exact names
// only, because QIcon::fromTheme would also take a shorter one ("battery-020"
// would be Adwaita's plain "battery").
inline QString firstThemeIcon(const QString& names)
{
    const QStringList list = names.split(u'|', Qt::SkipEmptyParts);
    for (const QString& name : list) {
        if (QIcon::hasThemeIcon(name)) {
            return name;
        }
    }
    return list.isEmpty() ? QString() : list.constLast();
}

// Makes the system theme's icons available to QML:
//   Image { source: "image://icon/" + encodeURIComponent("org.kde.dolphin")
//           sourceSize: Qt.size(width, height) }
// Accepts theme icon names, lists of them ("a|b|c", firstThemeIcon()) and
// absolute paths. What the theme lacks comes from Breeze (breezeicons.h), else
// it's the theme's generic application-x-executable. The sourceSize is the
// logical size it's shown at: Qt multiplies it by the output scale and here it's
// drawn at exactly those pixels.
//
// Two modes: "icon" uses the theme's drawing for that size (command icons,
// monochrome and crisp when small); "fileicon" always uses the colored
// drawing of at least `designSize` pixels, carefully scaled down (files,
// folders and places, colored even when small, like in Windows).
//
// A prefix before the name: "v<n>/" the icon theme's revision (a new theme
// changes the address), then "l/" and "d/" say for which mode (light or dark)
// the icon is asked, so changing mode changes the address and QML reloads
// it; "w/" wants it white (on the accent); "t<rrggbb>/" wants it in that
// color (on a tonal fill, whose content may be dark in the dark mode, where
// the theme's drawings are light).
class IconProvider : public QQuickImageProvider {
public:
    explicit IconProvider(int designSize = 0)
        : QQuickImageProvider(QQuickImageProvider::Pixmap)
        , m_designSize(designSize)
    {
    }

    QPixmap requestPixmap(const QString& id, QSize* size, const QSize& requestedSize) override
    {
        const int extent =
            requestedSize.isValid() ? std::max({ requestedSize.width(), requestedSize.height(), 8 }) : 64;
        // "v<n>/" first: the icon theme's revision (Theme.iconRevision), only
        // there so that a new theme changes the address and QML asks again.
        QString key = id;
        const qsizetype revision = key.indexOf(u'/');
        if (revision > 1 && key[0] == u'v'
            && std::all_of(key.cbegin() + 1, key.cbegin() + revision, [](QChar ch) { return ch.isDigit(); })) {
            key = key.mid(revision + 1);
        }
        QString name = QUrl::fromPercentEncoding(key.toUtf8());
        QColor tint;
        if (key.size() > 2 && key[1] == u'/' && (key[0] == u'l' || key[0] == u'd' || key[0] == u'w')) {
            if (key[0] == u'w') {
                tint = Qt::white;
            }
            // A symbolic icon keeps its mode and revision in the cache
            // key even when the ink is the same in both themes.
            int offset = 2;
            if (key[0] != u'w' && key.size() > 10 && key[2] == u't' && key[9] == u'/') {
                const QColor asked = QColor::fromString(u'#' + key.mid(3, 6));
                if (asked.isValid()) {
                    tint = asked;
                    offset = 10;
                }
            }
            name = QUrl::fromPercentEncoding(key.mid(offset).toUtf8());
        } else if (key.size() > 8 && key[0] == u't' && key[7] == u'/') {
            const QColor asked = QColor::fromString(u'#' + key.mid(1, 6));
            if (asked.isValid()) {
                tint = asked;
                name = QUrl::fromPercentEncoding(key.mid(8).toUtf8());
            }
        }

        QPixmap pixmap = draw(name, extent, key.startsWith(QLatin1String("l/")), true);
        if (tint.isValid() && !pixmap.isNull()) {
            QPainter painter(&pixmap);
            painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
            painter.fillRect(pixmap.rect(), tint);
        }
        if (size) {
            *size = pixmap.size();
        }
        return pixmap;
    }

protected:
    // The shell can try a window's own drawing before the generic icon.
    QPixmap draw(QString name, int extent, bool light, bool generic) const
    {
        const QStringList names = name.startsWith(u'/') ? QStringList() : name.split(u'|', Qt::SkipEmptyParts);
        if (!name.startsWith(u'/') && name.contains(u'|')) {
            name = firstThemeIcon(name);
        }
        // A shortened theme name must not hide a window's own pixels.
        // Keep Qt's normal fallback behavior for the generic provider.
        QIcon icon;
        if (name.startsWith(u'/')) {
            icon = QIcon(name);
        } else if (generic || QIcon::hasThemeIcon(name)) {
            icon = QIcon::fromTheme(name);
        }
        if (icon.isNull() && !names.isEmpty()) {
            // The mode from the address, not from a variable of the GUI's
            // thread. A tinted icon has one color in both variants.
            const QString breeze =
                vela::icons::breezeIcon(names, std::max(extent, m_designSize), light, m_designSize > 0);
            if (!breeze.isEmpty()) {
                icon = QIcon(breeze);
            }
        }
        if (generic && icon.isNull()) {
            icon = QIcon::fromTheme(QStringLiteral("application-x-executable"));
        }
        // Exactly at the requested pixels: Qt has already multiplied the
        // sourceSize (the icon's logical size) by the output scale. Without
        // ratio 1, QIcon would multiply again by the output's integer scale
        // and the icon, shrunk on screen, would get blurry (especially at
        // fractional scales such as 125%).
        const int drawn = m_designSize > 0 ? drawingSize(icon, std::max(extent, m_designSize)) : extent;
        QPixmap pixmap = icon.pixmap(QSize(drawn, drawn), 1.0);
        if (pixmap.width() > extent || pixmap.height() > extent) {
            pixmap = pixmap.scaled(extent, extent, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }
        return pixmap;
    }

private:
    // The size a "fileicon" is drawn at before it's scaled down to `extent`:
    // `extent` itself when the theme has a drawing of that size, else the
    // smallest one larger than it (issue #336). Without an exact size, QIcon
    // takes the nearest drawing counted in pixels, size times scale, and the
    // HiDPI copies of the small sizes are the nearest ones between 32 and 64:
    // Breeze's 22@2x is 44 pixels, so a folder asked at 40 (32 at 125%) came
    // monochrome instead of from the colored 48.
    static int drawingSize(const QIcon& icon, int extent)
    {
        int larger = 0;
        const QList<QSize> sizes = icon.availableSizes();
        for (const QSize& available : sizes) {
            const int side = std::max(available.width(), available.height());
            if (side == extent) {
                return extent;
            }
            if (side > extent && (larger == 0 || side < larger)) {
                larger = side;
            }
        }
        return larger > 0 ? larger : extent;
    }

    int m_designSize;
};
