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
#include "windowmaterial.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QGuiApplication>
#include <QPixmapCache>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScopeGuard>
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
    // Coalesce cache invalidation. In particular A -> B -> A cannot
    // publish a late B to QML once A is current again.
    m_iconRefresh.setSingleShot(true);
    m_iconRefresh.setInterval(300);
    connect(&m_iconRefresh, &QTimer::timeout, this, [this] {
        const QString mode = light() ? QStringLiteral("l/") : QStringLiteral("d/");
        const bool modeChanged = mode != m_iconMode;
        const bool revised = m_current.iconTheme != m_publishedIconTheme;
        m_iconMode = mode;
        m_publishedIconTheme = m_current.iconTheme;
        if (revised) {
            ++m_iconRevision;
            emit iconRevisionChanged();
        }
        if (modeChanged) {
            emit iconModeChanged();
        }
    });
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
    paths += m_watchedThemes;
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

QVariantMap Appearance::appliedStyles() const
{
    QVariantMap styles;
    for (int i = vela::themes::Taskbar; i < vela::themes::LayerCount; ++i) {
        styles.insert(QLatin1String(vela::themes::layerInfo(vela::themes::Layer(i)).directory), m_current.choice[i]);
    }
    return styles;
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
    return m_current.schemeSource(light);
}

QColor Appearance::Snapshot::schemeSource(bool mode) const
{
    return vela::accent::schemeSource(theme, mode, accentSource, chosenAccent, wallpaperColor);
}

Appearance::TitleBars Appearance::titleBars(const QColor& tint, bool appsLight) const
{
    const QColor mica = micaFromTint(tint, true, appsLight);
    const QColor inactive = micaFromTint(tint, false, appsLight);
    const auto& theme = m_current.theme;
    if (!vela::material::customized(theme, appsLight)) {
        return { mica, inactive };
    }
    const auto palette = appsLight == light() ? m_current.tonal : tonalOf(schemeSource(appsLight), appsLight);
    const QColor tonal = palette.value(QStringLiteral("surface")).value<QColor>();
    const QColor fill = vela::material::windowFill(theme, appsLight, tonal);
    return { vela::material::titleBar(fill, mica, tonal, appsLight, true),
        vela::material::titleBar(fill, inactive, tonal, appsLight, false) };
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
    Snapshot next;
    next.light = m_mode == Mode::Shell
        ? shellLight
        : shell.value(QStringLiteral("appearance/appTheme")).toString() == QLatin1String("light");
    next.chosenAccent = QColor(shell.value(QStringLiteral("appearance/accent")).toString());
    if (!next.chosenAccent.isValid()) {
        next.chosenAccent = vela::defaults::accent();
    }
    next.accentSource =
        vela::accent::sourceFromString(shell.value(QStringLiteral("appearance/accentSource")).toString());
    next.wallpaperColor = cachedWallpaperColor();
    const QColor tint = cachedWallpaperTint();
    next.mica = micaFromTint(tint, true, next.light);
    next.micaInactive = micaFromTint(tint, false, next.light);
    const QString path = vela::language::configPath();
    const auto config = vela::conf::read(path);
    const vela::conf::Motion motion = vela::conf::motion(config);
    const int holdTime = vela::conf::flag(config, QStringLiteral("touch-hold"), true)
        ? vela_touch_hold_time(config.value(QStringLiteral("touch-hold-time")).toUtf8().constData())
        : 0;
    const int doubleTapTime =
        vela_touch_double_tap_time(config.value(QStringLiteral("touch-double-tap-time")).toUtf8().constData());
    const int tolerance = vela_touch_tolerance(config.value(QStringLiteral("touch-tolerance")).toUtf8().constData());
    const bool inputChanged =
        holdTime != m_touchHoldTime || doubleTapTime != m_touchDoubleTapTime || tolerance != m_touchTolerance;
    m_touchHoldTime = holdTime;
    m_touchDoubleTapTime = doubleTapTime;
    m_touchTolerance = tolerance;
    // Touch settings do not invalidate the palette. Notify after publishing
    // both, unless a synchronous reload has already superseded these values.
    const auto notifyTouch =
        qScopeGuard([guard = QPointer<Appearance>(this), inputChanged, holdTime, doubleTapTime, tolerance] {
            if (inputChanged && guard && guard->touchHoldTime() == holdTime
                && guard->touchDoubleTapTime() == doubleTapTime && guard->touchTolerance() == tolerance) {
                emit guard->touchChanged();
            }
        });
    next.animationEffects = motion.effects;
    next.animationDuration = motion.duration;
    next.iconTheme = configuredIconTheme();

    const auto choice = vela::themes::configured(path);
    next.loaded = vela::themes::load(choice);
    const QStringList files = next.loaded.watchedFiles();
    if (files != m_watchedThemes) {
        for (const QString& file : std::as_const(m_watchedThemes)) {
            if (!files.contains(file)) {
                m_watcher.removePath(file);
            }
        }
        m_watchedThemes = files;
        if (m_watching) {
            watch();
        }
    }
    // Reject the package as a unit, retaining the last good layers (or
    // built-in defaults on startup). Keep following the rejected files
    // and honor independent changes such as disabling animation.
    const QVariantMap configuredTheme = next.loaded.merged();
    if (next.loaded.complete(choice)) {
        next.choice = choice;
        next.theme = configuredTheme;
    } else {
        next.theme = m_current.theme;
        next.loaded = m_current.loaded;
        next.choice = m_current.choice;
    }
    next.accent =
        vela::accent::userAccent(next.theme, next.light, next.accentSource, next.chosenAccent, next.wallpaperColor)
            .color;
    next.tonalSource = next.schemeSource(next.light);
    next.otherTonalSource = next.schemeSource(!next.light);
    // HCT solving is only necessary for a new source or mode.
    next.tonal =
        next.tonalSource == m_current.tonalSource && next.light == m_current.light && !m_current.tonal.isEmpty()
        ? m_current.tonal
        : tonalOf(next.tonalSource, next.light);
    const QColor fill =
        vela::material::windowFill(next.theme, next.light, next.tonal.value(QStringLiteral("surface")).value<QColor>());
    next.background = fill.isValid() ? fill : next.mica;
    next.backgroundInactive = fill.isValid() ? fill : next.micaInactive;
    // A shell-only edit updates the lock preview without invalidating the
    // app palette. Publish both modes before notifying either observer.
    const bool previewChanged = m_shellLight != shellLight;
    const bool fileChanged = m_configuredTheme != configuredTheme;
    m_configuredTheme = configuredTheme;
    m_shellLight = shellLight;
    if (next == m_current) {
        if (previewChanged) {
            emit shellModeChanged();
        } else if (fileChanged) {
            // The lock reads the files afresh, even when the running app
            // keeps the last good package. Repair can restore that exact one.
            emit previewThemeChanged();
        }
        return;
    }
    const bool first = !m_generation;
    const bool icons = first || next.light != light() || next.iconTheme != m_current.iconTheme;
    m_current = std::move(next);
    ++m_generation;
    if (icons) {
        applyIconTheme(light(), m_current.iconTheme);
        if (first) {
            m_iconMode = light() ? QStringLiteral("l/") : QStringLiteral("d/");
            m_publishedIconTheme = m_current.iconTheme;
        } else {
            // KIconLoader empties its own cache on receipt of a D-Bus signal.
            m_iconRefresh.start();
        }
    }
    if (!first) {
        if (previewChanged) {
            const QPointer<Appearance> guard(this);
            const auto published = m_generation;
            emit shellModeChanged();
            if (!guard || m_generation != published) {
                return; // A synchronous reload already published the newer generation.
            }
        }
        emit changed();
    }
}
