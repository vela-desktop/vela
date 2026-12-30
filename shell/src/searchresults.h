// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "appsearchfields.h"

#include <QAbstractListModel>
#include <QHash>
#include <QList>
#include <QString>

#include <functional>

class AppModel;

namespace AppSearch {
struct Query;
}

// What Start shows while there is text in its search (docs/start-menu.md
// §4.3): rows in groups, one list for the view and the keyboard. Each group
// has the best tier of its rows; the calculator comes first, then apps and
// Settings by their best tier (apps on equal tiers), with the windows right
// after the apps.
//
// The apps are those AppModel matches for the same query, in its order.
// The list changes by difference, like AppModel (listdiff.h): rows that
// stay keep their delegates.
class SearchResults : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(QString query READ query WRITE setQuery NOTIFY queryChanged)
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    // Settings pages are among the results (Vela's Settings is installed).
    Q_PROPERTY(bool searchesSettings READ searchesSettings NOTIFY sourcesChanged)
    Q_PROPERTY(QStringList matchingWindows READ matchingWindows NOTIFY matchingWindowsChanged)
    Q_PROPERTY(QVariantList sessionActions READ sessionActions WRITE setSessionActions NOTIFY sessionActionsChanged)

public:
    enum Role {
        KindRole = Qt::UserRole + 1, // "app", "window", "setting", "calculator" or "session"
        GroupRole, // the same names, for the view's sections
        ResultIdRole, // an app's desktop id, a Settings page's id
        TitleRole,
        SubtitleRole,
        IconRole,
    };

    // A group's place among the others.
    enum class Group { Calculator, Apps, Windows, Settings, Session };

    struct Row {
        Group group = Group::Apps;
        QString id;
        QString title;
        QString subtitle;
        QString icon;
        int tier = 0;
        QString target; // what activating it opens or copies: a Settings page, a window, a result
    };

    // An open window, as the taskbar knows it (§4.5).
    struct Window {
        QString id; // its identifier, for activating it
        QString title;
        QString appName;
        QString icon;
        QString desktop; // the name of its desktop when it isn't the current one
    };

    // At most this many rows of Settings and of windows (§4.3).
    static constexpr int maxSettings = 5;
    static constexpr int maxWindows = 5;

    explicit SearchResults(AppModel* apps, QObject* parent = nullptr);

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QString query() const { return m_query; }
    void setQuery(const QString& query);
    int count() const { return static_cast<int>(m_rows.size()); }

    // Does what the row says: launches the app, opens the Settings page,
    // brings the window forward, copies the result. False if it couldn't.
    Q_INVOKABLE bool activate(int row);
    // Orbit can raise an existing app or invoke a Power menu entry.
    Q_INVOKABLE QVariantMap actionAt(int row) const;
    QVariantList sessionActions() const { return m_sessionActions; }
    void setSessionActions(const QVariantList& actions);
    QStringList matchingWindows() const { return m_matchingWindows; }
    // The calculator row's menu: "Copy expression".
    Q_INVOKABLE bool copyExpression(int row);

    bool searchesSettings() const { return bool(m_openSettings); }

    // How the calculator's answers go to the clipboard (§4.6).
    void setClipboard(std::function<bool(const QString& text)> copy);

    // Settings pages (§4.4), opened by their id: without it, no Settings
    // rows (Vela's Settings isn't installed).
    void setSettingsOpener(std::function<bool(const QString& page)> open);
    void setHasTouchscreen(bool available);
    // The language changed: the Settings rows are prepared again in it.
    void retranslate();

    // The Settings rows for a query, strongest first (exposed for tests).
    QList<Row> settingsRows(const AppSearch::Query& query);

    // The open windows, and how to bring one forward: without them, no
    // Windows rows.
    void setWindowSource(std::function<QList<Window>()> list, std::function<bool(const QString& id)> activate);
    // A window opened, closed, was renamed or moved to another desktop: the
    // rows follow while there is a query.
    Q_SLOT void windowsChanged();

    QList<Row> windowRows(const AppSearch::Query& query, QStringList* matches = nullptr);

    // The groups in the order §4.3 gives them, for rows already sorted
    // within each group (exposed for tests).
    static QList<Row> ordered(const QList<QList<Row>>& groups);

signals:
    void queryChanged();
    void countChanged();
    void sourcesChanged();
    void matchingWindowsChanged();
    void sessionActionsChanged();

private:
    struct SettingsItem {
        QString id; // the entry's own id, for the view
        QString page;
        QString title;
        QString location;
        QString icon;
        AppSearch::Fields fields;
        bool needsTouchscreen = false;
    };

    // A window's text, folded when it changes, not per key.
    struct PreparedWindow {
        QString title;
        QString appName;
        AppSearch::Fields app;
        QString foldedTitle;
        QStringList titleWords;
    };

    void rebuild();
    int keyOf(const Row& row);
    void prepareSettings();

    AppModel* m_apps;
    QString m_query;
    QVariantList m_sessionActions;
    QStringList m_matchingWindows;
    QList<Row> m_rows;
    QList<int> m_keys; // a distinct number per row, for listdiff.h
    QHash<QString, int> m_keyIds; // group and id -> its number
    bool m_settingQuery = false;
    std::function<bool(const QString&)> m_openSettings;
    QList<SettingsItem> m_settings; // prepared at the first search
    bool m_settingsPrepared = false;
    bool m_hasTouchscreen = false;
    std::function<QList<Window>()> m_windows;
    std::function<bool(const QString&)> m_activateWindow;
    std::function<bool(const QString&)> m_copy;
    QList<Window> m_windowList; // asked again only when the windows change
    bool m_windowsDirty = true;
    QHash<QString, PreparedWindow> m_preparedWindows; // by id
};
