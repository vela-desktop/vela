// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QColor>
#include <QFileSystemWatcher>
#include <QObject>
#include <QStringList>
#include <QTimer>
#include <QVariantMap>

#include "accentsource.h"
#include "themefile.h"

// The look of Vela's interfaces (Vela.Controls' Style): the apps' light or
// dark mode ("Choose your mode"), accent color (from the wallpaper too:
// accentsource.h), its tonal palette and Mica (see mica.h). System
// UI (the shell, the polkit dialog) follows the shell's mode instead
// (Mode::Shell). Also whether things move (animation-effects in vela.conf,
// which Theme reads: docs/visual-coherence.md §6.5).
// Updates itself when Settings change something or the wallpaper changes.
// Icons follow the mode (applyIconTheme).
class Appearance : public QObject {
    Q_OBJECT
    Q_PROPERTY(quint64 generation READ generation NOTIFY changed)
    Q_PROPERTY(bool light READ light NOTIFY changed)
    Q_PROPERTY(bool shellLight READ shellLight NOTIFY shellModeChanged)
    // The user's accent: the chosen one, or the wallpaper's when the user or
    // the theme asks (accentsource.h, steps 2-3). Theme.qml puts a theme's
    // own accent over it.
    Q_PROPERTY(QColor accent READ accent NOTIFY changed)
    // Material's Tonal Spot roles (vela::color::Roles, keys as its names:
    // primary, onPrimary, ..., surfaceContainerHighest, inversePrimary) in
    // this mode, from the theme's primary or the effective accent, as
    // QColor. Theme.qml's tonal roles fall back to them.
    Q_PROPERTY(QVariantMap tonal READ tonal NOTIFY changed)
    // The wallpaper's source color (mica.h's cachedWallpaperColor()), what
    // the accent takes from the wallpaper; invalid while the shell hasn't
    // found one or the wallpaper has none. Settings > Colors shows it.
    Q_PROPERTY(QColor wallpaperColor READ wallpaperColor NOTIFY changed)
    Q_PROPERTY(QColor mica READ mica NOTIFY changed)
    Q_PROPERTY(QColor background READ background NOTIFY changed)
    Q_PROPERTY(QColor backgroundInactive READ backgroundInactive NOTIFY changed)
    Q_PROPERTY(QColor micaInactive READ micaInactive NOTIFY changed)
    // The chosen theme's and styles' values, merged (theme=, taskbar-style=,
    // startmenu-style=, notifications-style= of vela.conf; themefile.h):
    // colors as QColor, numbers as double, pictures as URLs, layouts as
    // names. Theme.qml and Styles.qml fall back to their own for what they
    // leave out.
    Q_PROPERTY(QVariantMap theme READ theme NOTIFY changed)
    Q_PROPERTY(QString appliedTheme READ appliedTheme NOTIFY changed)
    Q_PROPERTY(QVariantMap appliedStyles READ appliedStyles NOTIFY changed)
    // The surfaces with a look of their own, a style or the theme's keys for
    // them: "taskbar", "startmenu", "notifications" (Styles.qml: their blur
    // is rounded, glass from 4%).
    Q_PROPERTY(QStringList chosenStyles READ chosenStyles NOTIFY changed)
    Q_PROPERTY(bool animationEffects READ animationEffects NOTIFY changed)
    // The same file watcher serves the native controls' tap settings.
    // Zero disables the press-and-hold shortcut, not taps.
    Q_PROPERTY(int touchHoldTime READ touchHoldTime NOTIFY touchChanged)
    Q_PROPERTY(int touchDoubleTapTime READ touchDoubleTapTime NOTIFY touchChanged)
    Q_PROPERTY(int touchTolerance READ touchTolerance NOTIFY touchChanged)
    // animation-duration in vela.conf as a factor: 1 is Vela's durations.
    Q_PROPERTY(qreal animationDuration READ animationDuration NOTIFY changed)
    Q_PROPERTY(int iconRevision READ iconRevision NOTIFY iconRevisionChanged)
    // "l/" or "d/" for image://icon: changes a moment after the mode, once the
    // icon caches are emptied (applyIconTheme).
    Q_PROPERTY(QString iconMode READ iconMode NOTIFY iconModeChanged)
    // The context menu entries the user hid (menus/hidden in vela-shell.conf,
    // Settings > Personalization > Context menu): the entries' keys, which
    // MenuPanel leaves out (menufilter.js, docs/renderer.md §14.12).
    Q_PROPERTY(QStringList hiddenMenuEntries READ hiddenMenuEntries NOTIFY hiddenMenuEntriesChanged)

public:
    enum class Mode { Apps, Shell };
    explicit Appearance(QObject* parent = nullptr, Mode mode = Mode::Apps);

    quint64 generation() const { return m_generation; }
    bool light() const { return m_current.light; }
    bool shellLight() const { return m_shellLight; }
    QColor accent() const { return m_current.accent; }
    QVariantMap tonal() const { return m_current.tonal; }
    QColor wallpaperColor() const { return m_current.wallpaperColor; }
    // The roles of another source color or mode, as tonal (Settings'
    // previews, the title bars in the apps' mode).
    Q_INVOKABLE QVariantMap tonalOf(const QColor& source, bool light) const;
    // The palette's source color in a mode (accentsource.h's schemeSource()).
    QColor schemeSource(bool light) const;
    QColor mica() const { return m_current.mica; }
    QColor background() const { return m_current.background; }
    QColor backgroundInactive() const { return m_current.backgroundInactive; }
    // Inputs a new process will see, including the fallback when the
    // running app is holding on to an earlier, complete theme.
    struct ConfiguredColors {
        QVariantMap theme;
        vela::accent::Source source = vela::accent::Source::Theme;
        QColor chosen;
        QColor wallpaper;
    };
    ConfiguredColors configuredColors() const
    {
        return { m_configuredTheme, m_current.accentSource, m_current.chosenAccent, m_current.wallpaperColor };
    }
    struct TitleBars {
        QColor active;
        QColor inactive;
    };
    TitleBars titleBars(const QColor& tint, bool appsLight) const;
    QColor micaInactive() const { return m_current.micaInactive; }
    bool animationEffects() const { return m_current.animationEffects; }
    qreal animationDuration() const { return m_current.animationDuration; }
    int touchHoldTime() const { return m_touchHoldTime; }
    int touchDoubleTapTime() const { return m_touchDoubleTapTime; }
    int touchTolerance() const { return m_touchTolerance; }
    int iconRevision() const { return m_iconRevision; }
    // Called when the exported icon directories or their contents change.
    void setApplicationIconPaths(const QStringList& paths);
    QString iconMode() const { return m_iconMode; }
    QStringList hiddenMenuEntries() const { return m_hiddenMenuEntries; }
    QVariantMap theme() const { return m_current.theme; }
    QString appliedTheme() const { return m_current.choice[vela::themes::Theme]; }
    QVariantMap appliedStyles() const;
    Q_INVOKABLE bool styledLayout(bool light) const
    {
        return vela::themes::setsTaskbarLayout(m_current.loaded.layers[vela::themes::Taskbar].tokens, light);
    }
    // The theme with only one surface's style (its blur look, main.cpp).
    QVariantMap themeFor(vela::themes::Layer layer) const { return m_current.loaded.withStyle(layer); }
    // Whether a surface has a look of its own (themefile.h's Loaded::styled()).
    bool styleChosen(vela::themes::Layer layer) const { return m_current.loaded.styled(layer); }
    QStringList chosenStyles() const;

    // The taskbar's layout in these tokens (theme above, or a theme's that
    // Settings resolves) and mode, as themefile.h's taskbarLayout() takes it:
    // { variant, margin, radius, floating, fit, edge, appsAtLeft }, the last
    // for the alignment given ("left" or "center"). Styles.qml draws with it,
    // Settings explains and previews with it.
    Q_INVOKABLE QVariantMap taskbarLayout(
        const QVariantMap& tokens, bool light, const QString& alignment = QString()) const;

    // Starts watching the files.
    void watch();
    // The same after the first frame, so that startup stays fast: what
    // changed since the constructor read them is read now.
    void watchAndReload();

signals:
    void changed();
    void touchChanged();
    // Text painted into images needs a repaint after the family is applied.
    void systemFontChanged();
    // Shell previews in apps also follow edits made outside Settings.
    void shellModeChanged();
    // Only the theme the lock would load changed. The app snapshot is unchanged.
    void previewThemeChanged();
    void iconModeChanged();
    void iconRevisionChanged();
    void hiddenMenuEntriesChanged();

private:
    void reload();
    // The system font from kdeglobals for this app, its open windows too.
    void applySystemFont();

    Mode m_mode;
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    bool m_watching = false;
    bool m_shellLight = false;
    QVariantMap m_configuredTheme;
    struct Snapshot {
        bool light = false;
        QColor accent;
        // What the accent rule read (accentsource.h).
        vela::accent::Source accentSource = vela::accent::Source::Theme;
        QColor chosenAccent;
        QColor wallpaperColor;
        QVariantMap tonal;
        QColor tonalSource; // the palette is computed again only when it or the mode change
        QColor otherTonalSource; // the other mode's: the apps' title bars may use it (the shell's sendLook)
        QColor mica;
        QColor micaInactive;
        QColor background;
        QColor backgroundInactive;
        QVariantMap theme;
        vela::themes::Choice choice { vela::themes::defaultTheme() };
        vela::themes::Loaded loaded; // the chosen theme and styles; their files are watched
        bool animationEffects = true;
        qreal animationDuration = 1.0;
        QString iconTheme;

        QColor schemeSource(bool mode) const;
        bool operator==(const Snapshot&) const = default;
    };
    Snapshot m_current;
    quint64 m_generation = 0;
    QStringList m_watchedThemes;
    QTimer m_iconRefresh;
    int m_touchHoldTime = 0;
    int m_touchDoubleTapTime = 0;
    int m_touchTolerance = 0;
    QString m_iconMode = QStringLiteral("d/");
    QString m_publishedIconTheme;
    QStringList m_addedIconPaths;
    int m_iconRevision = 0;
    QString m_systemFont; // kdeglobals' [General] font, as last applied ("": none)
    QString m_textFamily; // the family the open windows' texts are in
    QStringList m_hiddenMenuEntries;
};
