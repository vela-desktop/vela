// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// The popups on screen: the notification server's rows, plus those that have
// just gone and are still leaving. For the server (and the apps) a
// notification closes at once; its tile stays here, with the values it had,
// until QML has shown it out and releases it.

#include <QAbstractListModel>
#include <QHash>
#include <QVariant>

#include <vector>

class NotificationServer;

class NotificationStack : public QAbstractListModel {
    Q_OBJECT
    // Leaving ones included: the popups' window stays until the last is out.
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    // Whether some are leaving.
    Q_PROPERTY(bool leaving READ leaving NOTIFY leavingChanged)

public:
    enum Role {
        KeyRole = Qt::UserRole + 100, // for release(): an id can come back while its old tile leaves
        LeavingRole,
    };

    explicit NotificationStack(NotificationServer* server, QObject* parent = nullptr);

    int count() const { return int(m_rows.size()); }
    bool leaving() const;
    int rowCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : count(); }
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    // From QML: that tile is out.
    Q_INVOKABLE void release(int key);

Q_SIGNALS:
    void countChanged();
    void leavingChanged();

private:
    struct Row {
        int key = 0;
        bool gone = false; // from the server: `values` are its last ones
        QHash<int, QVariant> values;
    };
    // The row showing the server's `serverRow`, and back.
    int rowOf(int serverRow) const;
    int serverRowOf(int row) const;
    void erase(int row);

    void inserted(int first, int last);
    void freeze(int first, int last);
    void removed();
    // The oldest leaving tiles go at once while there are more than `most`.
    void dropLeaving(int most);
    void changed(int first, int last);

    NotificationServer* m_server;
    std::vector<Row> m_rows;
    int m_nextKey = 1;
};
