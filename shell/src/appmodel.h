// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "appsearchfields.h"

#include <QAbstractListModel>
#include <QFileSystemWatcher>
#include <QHash>
#include <QMap>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>

class AppUsage;
class KnownApps;

// The list of installed applications, read from the standard .desktop files
// (the same ones KDE, GNOME and the rest of the Linux world use).
class AppModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(QString query READ query WRITE setQuery NOTIFY queryChanged)
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    // Changes even when an installed app is renamed or replaced without changing count.
    Q_PROPERTY(int catalogRevision READ catalogRevision NOTIFY catalogRevisionChanged)
    // The letters of "All apps" (docs/start-menu.md §5.3), for its alphabet:
    // [{letter, isNew}], in the list's order, without a query, whatever
    // letter is chosen.
    Q_PROPERTY(QVariantList letters READ letters NOTIFY lettersChanged)
    // The letter "All apps" is narrowed to (§5.3): only its apps are rows
    // while there is no query; "" for all. A letter without apps isn't
    // taken, and one whose last app goes lets go by itself.
    Q_PROPERTY(QString letter READ letter WRITE setLetter NOTIFY letterChanged)

public:
    enum Role {
        IdRole = Qt::UserRole + 1,
        NameRole,
        IconRole,
        CommentRole,
        LetterRole, // its group in "All apps": "A", "#", "…"
        FirstOfLetterRole, // the first row of its letter: the letter is shown
        SecondLineRole, // what tells it from another app of the same name (§5.5)
        NewRole, // labelled "New" (§5.6)
    };

    // An action declared by the app ([Desktop Action ...]): "New window"...
    struct Action {
        QString id;
        QString name;
        QString icon;
        QString exec; // with the field codes
    };

    enum class OrbitGroup : quint8 { None, Media, Work, System };

    struct Entry {
        QString id; // such as org.kde.dolphin.desktop
        QString path; // the .desktop file
        QString rawExec; // with the field codes (%f, %u...)
        QList<Action> actions;
        QStringList mimeTypes; // the file types it can open
        QString name;
        QString genericName;
        QString comment;
        QString keywords;
        QString icon;
        QString exec; // without field codes: for searching
        QString program; // the program name (such as "kate"), from Exec's first argument
        QString workDir; // Path=: the directory to start it in (empty: home)
        QString wmClass; // StartupWMClass: its windows' app_id, if different from the id
        QString steamApp; // a Steam game's shortcut: its windows' app_id (steamgame.h)
        bool terminal = false; // runs inside a terminal
        bool noDisplay = false; // NoDisplay: opens files, in no menu
        bool terminalEmulator = false; // offers a terminal
        OrbitGroup orbitGroup = OrbitGroup::None;
        int orbitPriority = 0; // the kind of launcher within its ring
        AppSearch::Fields search; // prepared for Start's search
        QString origin; // "Flatpak", "Snap", "AppImage", "Web app"; empty for a system package
        QString letter; // letterOf(name)
        QString secondLine; // set when another visible app has the same name
    };

    explicit AppModel(QObject* parent = nullptr);

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QString query() const { return m_query; }
    void setQuery(const QString& query);
    int count() const { return static_cast<int>(m_visible.size()); }
    // How well the app at `row` matches the query (AppSearch::Tier); 0
    // without a query.
    int tierAt(int row) const { return m_visibleTiers.value(row); }
    int catalogRevision() const { return m_catalogRevision; }
    QStringList applicationIconPaths() const { return m_applicationIconPaths; }

    Q_INVOKABLE void reload();
    // Load the catalogue on first demand when a caller defers startup scanning.
    Q_INVOKABLE void ensureLoaded();
    bool loaded() const { return m_loaded; }
    // "Hide from Start" (§5.4): these apps leave the rows (All apps and the
    // search), not the catalogue (the taskbar, Run).
    void setHidden(const QStringList& ids);
    Q_INVOKABLE bool isHidden(const QString& id) const { return m_hidden.contains(id); }
    // The apps seen before, for the "New" labels (§5.6).
    void setKnownApps(KnownApps* known);
    // Start was opened: a new app is new for a few openings only.
    Q_INVOKABLE void startOpened();
    QVariantList letters() const;
    QString letter() const { return m_letter; }
    void setLetter(const QString& letter);
    // The first row of a letter of the alphabet; -1 if none.
    Q_INVOKABLE int rowForLetter(const QString& letter) const;
    // The group of a name in "All apps": its first letter without accents,
    // in upper case; "#" for a digit or a symbol; "…" for a script without
    // letter case (Chinese, Arabic...).
    static QString letterOf(const QString& name);
    // Where a launcher comes from (§5.5), by its file and its command line.
    static QString originOf(const QString& path, const QStringList& arguments, bool flatpakKey, bool snapKey);
    // Orders matches of the same tier by use (docs/start-menu.md §4.2) and
    // records the launches made through this model. Only the shell sets it.
    void setUsage(AppUsage* usage);
    Q_INVOKABLE bool launch(int row);
    Q_INVOKABLE QString idAt(int row) const { return index(row).data(IdRole).toString(); }
    Q_INVOKABLE bool launchId(const QString& id);
    // A single app's data by id (for the icons pinned to the taskbar).
    Q_INVOKABLE QVariantMap entry(const QString& id) const;
    // At most one ring of visible launchers, favouring different tasks.
    Q_INVOKABLE QVariantList orbitApps(const QString& group) const;
    // The app's actions for the jump list: [{id, name, icon}].
    Q_INVOKABLE QVariantList actions(const QString& id) const;
    Q_INVOKABLE bool launchAction(const QString& id, const QString& actionId);
    // Opens a file (or a URL) with that app.
    Q_INVOKABLE bool launchWithFile(const QString& id, const QString& url);
    Q_INVOKABLE QUrl desktopUrl(const QString& id) const;
    static bool isLauncherUrl(const QUrl& url);
    // A launcher dropped on the taskbar and kept as a copy (vela-taskbar-*).
    static bool isImportedLauncher(const QString& id);
    QString importTaskbarLauncher(const QUrl& url);
    Q_INVOKABLE QString desktopFile(const QString& id) const;
    Q_INVOKABLE QString name(const QString& id) const;
    // The program the app starts (such as "kate"), to recognize it elsewhere.
    QString program(const QString& id) const;
    const Entry* find(const QString& id) const;
    // An app to open files with: one of the catalogue or a NoDisplay one that
    // declares types (such as Wine's loader), which nothing else here lists.
    const Entry* findOpener(const QString& id) const;
    // All of them, by name, the catalogue's first.
    QList<const Entry*> openers() const;
    // "Open with": the apps that can open that file type (and its parents,
    // such as text/plain for C++), the default first and the NoDisplay ones
    // last: [{id, name, icon, isDefault}].
    Q_INVOKABLE QVariantList appsForFile(const QString& path) const;
    // All apps, by name: [{id, name, icon}] ("Choose another app").
    Q_INVOKABLE QVariantList allApps() const;
    // The ids of the apps `text` finds, the strongest match first, as in
    // Start but without its guesses (a typo, letters in order); all of them,
    // by name, for a blank text. The NoDisplay ones that open files are found
    // too, after the others of equal strength: appsForFile() can suggest them.
    Q_INVOKABLE QStringList search(const QString& text) const;
    // A .desktop shortcut outside the menu (such as on the desktop): starts
    // it.
    Q_INVOKABLE bool launchDesktopFile(const QString& path) const;
    // The menu id of a .desktop file found elsewhere (such as steam.desktop on
    // the desktop), if it's the same app; empty otherwise.
    Q_INVOKABLE QString idForDesktopFile(const QString& path) const;
    const QList<Entry>& all() const { return m_all; }
    // The .desktop file of an open window, from its app_id (such as
    // "org.kde.konsole" -> "org.kde.konsole.desktop"). Empty if unknown.
    QString findDesktopId(const QString& appId) const;
    Q_INVOKABLE QString relayTarget(const QString& appId, bool files) const;
    // The icon of an open window, from its app_id.
    Q_INVOKABLE QString iconForAppId(const QString& appId) const;

signals:
    void launchStarted(const QString& name);
    void queryChanged();
    void countChanged();
    void catalogRevisionChanged();
    void applicationIconPathsChanged(const QStringList& paths);
    void lettersChanged();
    void letterChanged();

private:
    // The apps matching the query, in order; `tiers` gets each one's tier
    // (AppSearch::Tier), in the same order.
    QList<int> filteredIndices(QList<int>* tiers = nullptr) const;
    // m_rank from m_usage, for the apps in m_all.
    void updateRanks();
    // A launch of an app of the catalogue, for m_usage and m_known.
    void noteLaunch(const QString& id) const;
    // `catalogue`: what "All apps" holds may have changed, not only the
    // letter chosen; its letters follow.
    void applyFilter(bool catalogue = true);
    // An app of that letter is in "All apps" (not hidden).
    bool hasLetter(const QString& letter) const;
    // The letter chosen has no apps left: all apps again. True if it went;
    // letterChanged is the caller's, once the rows are right.
    bool dropVanishedLetter();
    // Entry::secondLine for the apps that aren't hidden (§5.5).
    void updateSecondLines();
    // Rows whose letter, second line or label may have changed.
    void refreshRows(const QList<int>& roles);
    // Keep file and directory watches in sync after installs, removals and
    // atomic replacements. Missing XDG directories are watched via their
    // nearest existing parent until the directory is created.
    using WatchPaths = QHash<QString, QPair<quint64, quint64>>; // path -> device, inode
    void addDirectoryWatch(const QString& path);
    bool watchedChildChanged(const QSet<QString>& children) const;
    void updateWatchPaths(const QStringList& directories, WatchPaths wanted, const QStringList& iconThemes);
    // Starts the app with the given files (possibly none), as Exec says
    // (desktopexec.h): the program with its arguments, without going through
    // the shell.
    bool launchEntry(const Entry& entry, const QList<QUrl>& files = {}) const;

    void loadTaskbarLaunchers();
    // By id: the same launcher wins on every run when two match a window.
    QMap<QString, Entry> m_taskbarLaunchers;
    QList<Entry> m_all; // sorted by name
    QList<Entry> m_noDisplayOpeners; // sorted by name; see findOpener()
    QList<int> m_visible; // indexes in m_all matching the search
    QList<int> m_visibleTiers; // their tiers, row by row
    AppUsage* m_usage = nullptr;
    KnownApps* m_known = nullptr;
    QSet<QString> m_hidden;
    QList<double> m_rank; // AppUsage::rank() of each app in m_all; empty without m_usage
    QString m_query;
    QString m_letter;
    QFileSystemWatcher m_watcher;
    QTimer m_reloadTimer;
    // Retry failed watch registrations at most once per 10 seconds.
    QTimer m_watchRetryTimer;
    QSet<QString> m_failedWatchPaths;
    // On busy ancestors only these children appearing, disappearing or
    // changing identity should trigger a catalogue scan.
    QHash<QString, QSet<QString>> m_watchedChildren;
    QStringList m_applicationIconPaths;
    bool m_iconThemeChanged = false;
    // inotify follows a link to its inode. Reattach after a deployment or
    // directory swap even when the path is unchanged and the old tree lives on.
    WatchPaths m_watchIds;
    int m_catalogRevision = 0;
    bool m_loaded = false;
};

// The default app for a MIME type (.desktop id), from mimeapps.list.
QString defaultAppFor(const QString& mime);
