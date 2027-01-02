// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "listdiff.h"

#include <QHash>
#include <QList>
#include <QPointer>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariantMap>
#include <QWindow>

class AppModel;
class Config;
class LauncherEntry;
class Workspaces;
class ForeignToplevel;
class ForeignToplevelManager;

// The taskbar buttons, like Windows 11: pinned apps first (open or not), then
// the other open apps, in the order they were started. Windows of the same app
// are under a single button.
class TaskbarModel : public ListDiff::Model {
    Q_OBJECT
    Q_PROPERTY(QStringList pinnedIds READ pinnedIds WRITE setPinnedIds NOTIFY pinnedIdsChanged)
    // Pinned apps have already been saved (otherwise the defaults are used).
    Q_PROPERTY(bool pinsSaved READ pinsSaved CONSTANT)

public:
    enum Role {
        KeyRole = Qt::UserRole + 1,
        NameRole,
        IconRole,
        IconWindowIdsRole,
        PinnedRole,
        WindowCountRole,
        WindowActiveRole,
        DesktopIdRole,
        WindowIdsRole,
        AttentionRole,
        ActiveWindowIdRole,
        BadgeCountRole,
        ProgressRole,
        HasWindowsRole,
    };

    TaskbarModel(AppModel* apps, ForeignToplevelManager* windows, QObject* parent = nullptr);

    TaskbarModel(TaskbarModel* source, Config* config, Workspaces* workspaces, LauncherEntry* launcherEntry,
        const QString& output, QObject* parent);

    int rowCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : int(m_items.size()); }
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QStringList pinnedIds() const { return m_pinnedIds; }
    void setPinnedIds(const QStringList& ids);
    bool pinsSaved() const { return m_pinsSaved; }
    Q_INVOKABLE bool isPinned(const QString& desktopId) const { return m_pinnedIds.contains(desktopId); }
    Q_INVOKABLE void pin(const QString& desktopId);
    Q_INVOKABLE void unpin(const QString& desktopId);

    // Click on the button: starts the app, or brings its window to the front,
    // or (if it's already the active one) minimizes it.
    Q_INVOKABLE void activate(int row);
    // The app's most recently used window to the front, never minimized nor
    // launched: false when it has none (the screen sharing menu).
    Q_INVOKABLE bool showApp(const QString& desktopId);
    // The button dragged elsewhere: pinned apps stay before the ones only
    // open, and their order is remembered.
    Q_INVOKABLE void move(int from, int to);
    Q_INVOKABLE bool pinDropped(const QUrl& url, int row);
    Q_INVOKABLE bool isLauncherDrop(const QUrl& url) const;
    Q_INVOKABLE void raiseWindow(int row);
    // Middle click: a new window of the app.
    Q_INVOKABLE void launchNew(int row);
    // "Close window" / "Close all windows".
    Q_INVOKABLE void closeWindows(int row);
    // "End task": the compositor kills the processes of its windows.
    Q_INVOKABLE void endTask(int row);
    // The window menu from the button (Shift+right click), on its most recent
    // window: {maximized, minimized}; and its actions (restore, move, resize,
    // minimize, maximize, close).
    Q_INVOKABLE QVariantMap windowState(int row) const;
    Q_INVOKABLE void windowAction(int row, const QString& action);
    // Win+D and "Desktop" in the Win+X menu: minimizes everything, and the
    // next time puts it back.
    Q_INVOKABLE void toggleDesktop();
    // A window activated between two taps on the desktop breaks the pair.
    Q_INVOKABLE quint64 activationCount() const;
    // The app_ids of its open windows (to find them in previews).
    Q_INVOKABLE QStringList appIds(int row) const;
    // The button's position in the taskbar window.
    Q_INVOKABLE void setButtonGeometry(int row, QWindow* panel, const QRectF& rect);
    // Stable key/row lookups for menus whose delegate may move or close while open.
    Q_INVOKABLE QString keyAt(int row) const { return row >= 0 && row < m_items.size() ? m_items[row].key : QString(); }
    Q_INVOKABLE int rowForKey(const QString& key) const;

signals:
    void pinnedIdsChanged();
    void itemsChanged();

private:
    struct Item {
        QString key; // .desktop id, or "app:<app_id>" if unknown
        QString desktopId;
        QString name;
        QString icon;
        bool pinned = false;
        QList<ForeignToplevel*> windows;
        bool attention = false;
        ForeignToplevel* attentionTarget = nullptr;
        bool urgent = false;
        QString badgeGroup = {};
        QString badgeCount = {};
        double progress = -1;

        // Toplevel state changes in place before windowsChanged arrives.
        bool hasWindows = false;
        bool windowActive = false;
        QString activeWindowId = {};
        QStringList windowIds = {};
        QStringList iconWindowIds = {};
        void captureWindowRoles();
        QList<int> changedRoles(const Item& next) const;
    };

    void rebuild();
    QList<Item> buildItems();
    QList<Item> filteredItems() const;
    ForeignToplevel* attentionWindow(const Item& item) const;
    ForeignToplevel* recentWindow(int row) const;
    void updateBadges(const QStringList& groups);
    void readBadge(Item& item) const;
    void scheduleButtonRects();
    void sendButtonRects();

    TaskbarModel* m_source = nullptr;
    Config* m_config = nullptr;
    Workspaces* m_workspaces = nullptr;
    LauncherEntry* m_launcherEntry = nullptr;
    QString m_output;
    AppModel* m_apps;
    ForeignToplevelManager* m_windows;
    QStringList m_pinnedIds;
    QStringList m_unpinnedOrder; // keys of unpinned apps, in order of appearance
    QList<Item> m_items;
    QPointer<QWindow> m_panel;
    QList<QPointer<ForeignToplevel>> m_windowsWithRect;
    QHash<QString, QRect> m_buttonRects; // by app key
    QSet<QString> m_dirtyButtons;
    bool m_membershipChanged = false;
    bool m_rectsScheduled = false;
    bool m_pinsSaved = false;
    QList<QPointer<ForeignToplevel>> m_hiddenByDesktop; // minimized by "Show desktop"
};
