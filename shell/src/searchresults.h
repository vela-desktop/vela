// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QAbstractListModel>
#include <QHash>
#include <QList>
#include <QString>

class AppModel;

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

public:
    enum Role {
        KindRole = Qt::UserRole + 1, // "app" (later "window", "setting", "calculator")
        GroupRole, // the same names, for the view's sections
        ResultIdRole, // an app's desktop id
        TitleRole,
        SubtitleRole,
        IconRole,
    };

    // A group's place among the others.
    enum class Group { Calculator, Apps, Windows, Settings };

    struct Row {
        Group group = Group::Apps;
        QString id;
        QString title;
        QString subtitle;
        QString icon;
        int tier = 0;
    };

    explicit SearchResults(AppModel* apps, QObject* parent = nullptr);

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QString query() const { return m_query; }
    void setQuery(const QString& query);
    int count() const { return static_cast<int>(m_rows.size()); }

    // Does what the row says: launches the app. False if it couldn't.
    Q_INVOKABLE bool activate(int row);

    // The groups in the order §4.3 gives them, for rows already sorted
    // within each group (exposed for tests).
    static QList<Row> ordered(const QList<QList<Row>>& groups);

signals:
    void queryChanged();
    void countChanged();

private:
    void rebuild();
    int keyOf(const Row& row);

    AppModel* m_apps;
    QString m_query;
    QList<Row> m_rows;
    QList<int> m_keys; // a distinct number per row, for listdiff.h
    QHash<QString, int> m_keyIds; // group and id -> its number
    bool m_settingQuery = false;
};
