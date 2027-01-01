// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QAbstractListModel>
#include <QHash>
#include <QSortFilterProxyModel>
#include <QtQml/qqmlregistration.h>

// In memory for the lifetime of the program. Each window owns its own
// projection and draft. A submitted write belongs to this shared model.
class Notebook : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(State state READ state NOTIFY stateChanged)
    Q_PROPERTY(int count READ rowCountForQml NOTIFY stateChanged)
    Q_PROPERTY(bool manual MEMBER m_manual NOTIFY manualChanged)
    Q_PROPERTY(int pendingLoad READ pendingLoad NOTIFY stateChanged)
    Q_PROPERTY(int writes READ writes NOTIFY writesChanged)

public:
    using QAbstractListModel::QAbstractListModel;
    enum State { Empty, Loading, Ready, Error };
    Q_ENUM(State)
    enum Result { Saved, Failed, Conflict };
    Q_ENUM(Result)
    enum Role { KeyRole = Qt::UserRole + 1, TitleRole, RevisionRole };
    QHash<int, QByteArray> roleNames() const override;
    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;

    State state() const { return m_state; }
    int rowCountForQml() const { return m_count; }
    int pendingLoad() const { return m_load; }
    int writes() const { return m_writes; }
    Q_INVOKABLE int refresh(int count = 10000, bool fail = false);
    Q_INVOKABLE int retry();
    Q_INVOKABLE int save(int key, int revision, const QString& title, bool fail = false);
    Q_INVOKABLE void finish(int request, bool success);
    Q_INVOKABLE QString title(int key) const;
    Q_INVOKABLE int revision(int key) const;

signals:
    void stateChanged();
    void manualChanged();
    void writesChanged();
    void newWindow();
    void stored(int key);
    void finished(int request, Notebook::Result result);

private:
    struct Edit {
        int key = 0;
        int revision = 0;
        QString title;
    };
    void schedule(int request, bool fail);
    static constexpr int limit = 10000;
    State m_state = Empty;
    int m_count = 0;
    int m_load = 0;
    int m_requested = 0;
    int m_next = 0;
    int m_writes = 0;
    bool m_manual = false;
    QHash<int, Edit> m_pending;
    QHash<int, Edit> m_edits;
};

class NoteList : public QSortFilterProxyModel {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString query READ query WRITE setQuery NOTIFY queryChanged)
    Q_PROPERTY(bool reversed READ reversed WRITE setReversed NOTIFY reversedChanged)

public:
    explicit NoteList(QObject* parent = nullptr);
    const QString& query() const { return m_query; }
    void setQuery(const QString& text);
    bool reversed() const { return sortOrder() == Qt::DescendingOrder; }
    void setReversed(bool descending);
    Q_INVOKABLE int keyAt(int row) const;
    Q_INVOKABLE int rowForKey(int key) const;

signals:
    void queryChanged();
    void reversedChanged();

private:
    QString m_query;
};
