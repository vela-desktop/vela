// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "appearance.h"

#include "defaults.h"
#include "iconprovider.h"
#include "dates.h"
#include "language.h"
#include "mica.h"
#include "scheme.h"
#include "systemfont.h"
#include "themefile.h"
#include "touch_config.h"
#include "velaconf.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QGuiApplication>
#include <QPixmapCache>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSet>
#include <QSettings>

namespace {

// Every text in `from`, the old system font, now in `to`: a Qt Quick text
// keeps the font it was made with, so a new application font alone shows
// only in what is made afterwards. Only the family changes (the size each
// text binds stays its own), and a text with another family (a monospace
// one) keeps it.
void refamily(QObject* object, const QString& from, const QString& to)
{
    const QVariant value = object->property("font");
    if (value.typeId() != QMetaType::QFont) {
        return;
    }
    QFont font = value.value<QFont>();
    if (font.family() == from) {
        font.setFamily(to);
        object->setProperty("font", font);
    }
}

void refamilyWindows(const QString& from, const QString& to)
{
    QSet<QObject*> done;
    const QWindowList windows = QGuiApplication::allWindows();
    for (QWindow* window : windows) {
        auto* quick = qobject_cast<QQuickWindow*>(window);
        if (!quick) {
            continue;
        }
        // What is shown (the visual tree), and what is made but not shown
        // now (a closed popup's items, owned by the window).
        QList<QQuickItem*> pending { quick->contentItem() };
        pending += quick->findChildren<QQuickItem*>();
        while (!pending.isEmpty()) {
            QQuickItem* item = pending.takeLast();
            if (!item || done.contains(item)) {
                continue;
            }
            done.insert(item);
            refamily(item, from, to);
            pending += item->childItems();
        }
        const QList<QObject*> objects = quick->findChildren<QObject*>();
        for (QObject* object : objects) {
            if (!done.contains(object) && !qobject_cast<QQuickItem*>(object)) {
                done.insert(object);
                refamily(object, from, to); // a Popup's own font
            }
        }
    }
}

} // namespace

Appearance::Appearance(QObject* parent, Mode mode)
    : QObject(parent)
    , m_mode(mode)
{
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(100);
    connect(&m_debounce, &QTimer::timeout, this, &Appearance::watchAndReload);
    reload();
}

void Appearance::setApplicationIconPaths(const QStringList& paths)
{
    QStringList search = QIcon::themeSearchPaths();
    for (const QString& path : std::as_const(m_addedIconPaths)) {
        search.removeAll(path);
    }
    m_addedIconPaths.clear();
    for (const QString& path : paths) {
        if (!search.contains(path)) {
            search.append(path);
            m_addedIconPaths.append(path);
        }
    }
    // A replacement icon can have the same path, size and timestamp (Flatpak
    // normalizes mtimes). Qt can reuse its pixmap even after reindexing the
    // theme. Drop it before Qt and QML retry their lookups.
    QPixmapCache::clear();
    QIcon::setThemeSearchPaths(search);
    ++m_iconRevision;
    emit iconRevisionChanged();
}

void Appearance::watch()
{
    // Whoever writes the files replaces them: the directories are watched too.
    const QString shellConfig = QSettings(QStringLiteral("Vela"), QStringLiteral("vela-shell")).fileName();
    // The chosen theme and styles and what they inherit too: editing one shows
    // at once.
    QStringList paths { shellConfig, wallpaperTintCachePath(), wallpaperColorCachePath(),
        vela::language::configPath() };
    // KDE's icon theme and font, in kdeglobals or a Global Theme's defaults.
    paths += vela::kde::configFiles(QStringLiteral("kdeglobals"));
    paths += m_loaded.files();
    for (const QString& path : std::as_const(paths)) {
        if (path.isEmpty()) {
            continue;
        }
        const QFileInfo info(path);
        if (info.exists() && !m_watcher.files().contains(path)) {
            m_watcher.addPath(path);
        }
        if (info.dir().exists() && !m_watcher.directories().contains(info.absolutePath())) {
            m_watcher.addPath(info.absolutePath());
        }
    }
    // The themes' and styles' directories: a file added, removed or replaced
    // there (the chosen one may be missing yet) shows at once too.
    for (int i = 0; i < vela::themes::LayerCount; ++i) {
        for (const QString& dir : vela::themes::watchedDirectories(vela::themes::Layer(i))) {
            if (!m_watcher.directories().contains(dir)) {
                m_watcher.addPath(dir);
            }
        }
    }
    if (!m_watching) {
        m_watching = true;
        connect(&m_watcher, &QFileSystemWatcher::fileChanged, &m_debounce, qOverload<>(&QTimer::start));
        connect(&m_watcher, &QFileSystemWatcher::directoryChanged, &m_debounce, qOverload<>(&QTimer::start));
    }
}

void Appearance::watchAndReload()
{
    // In this order: a change between the two is read or announced.
    watch();
    reload();
}

QStringList Appearance::chosenStyles() const
{
    QStringList chosen;
    for (int i = vela::themes::Taskbar; i < vela::themes::LayerCount; ++i) {
        if (styleChosen(vela::themes::Layer(i))) {
            chosen.append(QLatin1String(vela::themes::layerInfo(vela::themes::Layer(i)).directory));
        }
    }
    return chosen;
}

QVariantMap Appearance::taskbarLayout(const QVariantMap& tokens, bool light, const QString& alignment) const
{
    const vela::themes::TaskbarLayout layout = vela::themes::taskbarLayout(tokens, light);
    return {
        { QStringLiteral("variant"), layout.variant },
        { QStringLiteral("margin"), layout.margin },
        { QStringLiteral("radius"), layout.radius },
        { QStringLiteral("floating"), layout.floating },
        { QStringLiteral("fit"), layout.fit },
        { QStringLiteral("edge"), layout.edge },
        { QStringLiteral("appsAtLeft"), layout.appsAtLeft(alignment) },
    };
}

QVariantMap Appearance::tonalOf(const QColor& source, bool light) const
{
    const vela::color::Roles roles = vela::color::tonalSpot(source.rgb(), !light);
    QVariantMap tonal;
    for (const vela::color::RoleName& role : vela::color::roleNames) {
        tonal.insert(QLatin1String(role.name), QColor::fromRgb(roles.*role.member));
    }
    return tonal;
}

QColor Appearance::schemeSource(bool light) const
{
    return vela::accent::schemeSource(m_theme, light, m_accentSource, m_chosenAccent, m_wallpaperColor);
}

void Appearance::applySystemFont()
{
    // What the platform gave, before Vela makes the font its own: the
    // fallback (vela::fonts::defaultFamily()) and the family the open texts
    // start in.
    if (vela::fonts::platformFamily().isEmpty()) {
        vela::fonts::platformFamily() = QGuiApplication::font().family();
    }
    if (m_textFamily.isEmpty()) {
        m_textFamily = QGuiApplication::font().family();
    }
    // [General] font in kdeglobals (Settings', KDE's, a Global Theme's):
    // Vela's apps take it as KDE's platform plugin would, also without it
    // (docs/system-appearance.md §4). Without one, the platform's stays, or
    // comes back once the choice is removed.
    const std::optional<QString> value =
        vela::kde::readConfig(QStringLiteral("kdeglobals"), QStringLiteral("General"), QStringLiteral("font"));
    QString family;
    if (value) {
        QFont font;
        if (*value == m_systemFont || !font.fromString(*value)) {
            return;
        }
        m_systemFont = *value;
        family = font.family();
    } else {
        if (m_systemFont.isEmpty()) {
            return;
        }
        m_systemFont.clear();
        family = vela::fonts::defaultFamily();
    }
    // The family only: Vela's sizes are its theme's.
    QFont application = QGuiApplication::font();
    application.setFamily(family);
    application.setStyleName(QString());
    QGuiApplication::setFont(application);
    // From the family the texts really have: KDE's platform plugin may have
    // changed the application's already (refreshFonts), not theirs.
    if (m_textFamily != family) {
        refamilyWindows(m_textFamily, family);
        m_textFamily = family;
        emit systemFontChanged();
    }
}

void Appearance::reload()
{
    applySystemFont();
    QSettings shell(QStringLiteral("Vela"), QStringLiteral("vela-shell"));
    shell.sync();
    // Dates follow the same file and the language, in vela.conf.
    vela::dates::Dates::instance()->refresh(shell);
    // Apart from the look: it changes nothing else.
    QStringList hidden = shell.value(QStringLiteral("menus/hidden")).toStringList();
    hidden.removeAll(QString());
    if (hidden != m_hiddenMenuEntries) {
        m_hiddenMenuEntries = hidden;
        emit hiddenMenuEntriesChanged();
    }
    const bool shellLight = shell.value(QStringLiteral("appearance/shellTheme")).toString() == QLatin1String("light");
    if (m_shellLight != shellLight) {
        m_shellLight = shellLight;
        emit shellModeChanged();
    }
    const bool light = m_mode == Mode::Shell
        ? shellLight
        : shell.value(QStringLiteral("appearance/appTheme")).toString() == QLatin1String("light");
    QColor chosen(shell.value(QStringLiteral("appearance/accent")).toString());
    if (!chosen.isValid()) {
        chosen = vela::defaults::accent();
    }
    const vela::accent::Source source =
        vela::accent::sourceFromString(shell.value(QStringLiteral("appearance/accentSource")).toString());
    const QColor wallpaper = cachedWallpaperColor();
    const QColor tint = cachedWallpaperTint();
    const QColor mica = micaFromTint(tint, true, light);
    const QColor micaInactive = micaFromTint(tint, false, light);
    const auto config = vela::conf::read(vela::language::configPath());
    const vela::conf::Motion motion = vela::conf::motion(config);
    const int holdTime = vela::conf::flag(config, QStringLiteral("touch-hold"), true)
        ? vela_touch_hold_time(config.value(QStringLiteral("touch-hold-time")).toUtf8().constData())
        : 0;
    const int doubleTapTime =
        vela_touch_double_tap_time(config.value(QStringLiteral("touch-double-tap-time")).toUtf8().constData());
    const int tolerance = vela_touch_tolerance(config.value(QStringLiteral("touch-tolerance")).toUtf8().constData());
    if (holdTime != m_touchHoldTime || doubleTapTime != m_touchDoubleTapTime || tolerance != m_touchTolerance) {
        m_touchHoldTime = holdTime;
        m_touchDoubleTapTime = doubleTapTime;
        m_touchTolerance = tolerance;
        emit touchChanged();
    }
    // The icon theme chosen in Settings (or in KDE): a new one reloads the
    // icons as a new mode does.
    const QString iconTheme = configuredIconTheme();
    const bool iconThemeChanged = iconTheme != m_iconTheme;
    vela::themes::Loaded loaded = vela::themes::loadConfigured(vela::language::configPath());
    const QStringList files = loaded.files();
    const bool filesChanged = files != m_loaded.files();
    if (filesChanged) {
        for (const QString& file : m_loaded.files()) {
            if (!files.contains(file)) {
                m_watcher.removePath(file);
            }
        }
    }
    const QVariantMap theme = loaded.merged();
    // A style chosen or dropped changes the blur look even with the same keys.
    const bool themeChanged = theme != m_theme || loaded.layers != m_loaded.layers;
    m_loaded = std::move(loaded);
    m_theme = theme;
    if (filesChanged && m_watching) {
        watch();
    }
    // The accent after the theme: it may ask for the wallpaper's.
    m_accentSource = source;
    m_chosenAccent = chosen;
    const bool wallpaperChanged = wallpaper != m_wallpaperColor;
    m_wallpaperColor = wallpaper;
    const QColor accent = vela::accent::userAccent(theme, light, source, chosen, wallpaper).color;
    // The palette only when its source or the mode changed: the quantized
    // wallpaper is cached, but a scheme is still some HCT solving.
    const QColor tonalSource = schemeSource(light);
    const bool tonalChanged = m_tonal.isEmpty() || tonalSource != m_tonalSource || light != m_light;
    if (tonalChanged) {
        m_tonalSource = tonalSource;
        m_tonal = tonalOf(tonalSource, light);
    }
    // The other mode's palette too: with the shell dark and the apps light,
    // the title bars take the light palette's surface, whose source may
    // change (the chosen accent) while this mode's stays (the wallpaper's).
    const QColor otherSource = schemeSource(!light);
    const bool otherChanged = otherSource != m_otherTonalSource;
    m_otherTonalSource = otherSource;
    if (light == m_light && accent == m_accent && mica == m_mica && micaInactive == m_micaInactive
        && !iconThemeChanged) {
        // Only the theme, the palette, the wallpaper's color (Settings shows
        // it) or the motion: the icons stay as they are.
        if (themeChanged || tonalChanged || otherChanged || wallpaperChanged || motion.effects != m_animationEffects
            || motion.duration != m_animationDuration) {
            m_animationEffects = motion.effects;
            m_animationDuration = motion.duration;
            emit changed();
        }
        return;
    }
    m_animationEffects = motion.effects;
    m_animationDuration = motion.duration;
    const bool first = !m_accent.isValid();
    m_light = light;
    m_accent = accent;
    m_mica = mica;
    m_micaInactive = micaInactive;
    m_iconTheme = iconTheme;
    applyIconTheme(light); // before QML asks for the icons
    const QString mode = light ? QStringLiteral("l/") : QStringLiteral("d/");
    if (first) {
        m_iconMode = mode;
        return;
    }
    emit changed();
    // The image://icon prefix a moment later, when the icon caches
    // (KIconLoader's too, which gets the D-Bus signal) are empty: only then
    // QML asks for the icons again.
    QTimer::singleShot(300, this, [this, mode, iconThemeChanged] {
        if (mode != m_iconMode) {
            m_iconMode = mode;
            emit iconModeChanged();
        }
        if (iconThemeChanged) {
            ++m_iconRevision;
            emit iconRevisionChanged();
        }
    });
}
