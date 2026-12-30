// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "notificationstack.h"

#include "notifications.h"

#include <algorithm>

namespace {

// The popups and one on its way out. A client that sends many at once pushes
// out one with each: they would pile up over the whole screen.
constexpr int mostTiles = NotificationServer::maxVisible + 1;

} // namespace

NotificationStack::NotificationStack(NotificationServer* server, QObject* parent)
    : QAbstractListModel(parent)
    , m_server(server)
{
    connect(server, &QAbstractItemModel::rowsInserted, this,
        [this](const QModelIndex&, int first, int last) { inserted(first, last); });
    connect(server, &QAbstractItemModel::rowsAboutToBeRemoved, this,
        [this](const QModelIndex&, int first, int last) { freeze(first, last); });
    connect(server, &QAbstractItemModel::rowsRemoved, this, &NotificationStack::removed);
    connect(server, &QAbstractItemModel::dataChanged, this,
        [this](const QModelIndex& first, const QModelIndex& last) { changed(first.row(), last.row()); });
    connect(server, &NotificationServer::popupsVanish, this, [this] { dropLeaving(0); });
    if (server->count() > 0) {
        inserted(0, server->count() - 1);
    }
}

bool NotificationStack::leaving() const
{
    return std::any_of(m_rows.begin(), m_rows.end(), [](const Row& row) { return row.gone; });
}

int NotificationStack::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : count();
}

QHash<int, QByteArray> NotificationStack::roleNames() const
{
    QHash<int, QByteArray> names = m_server->roleNames();
    names.insert(KeyRole, "stackKey");
    names.insert(LeavingRole, "leaving");
    return names;
}

QVariant NotificationStack::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() >= count()) {
        return {};
    }
    const Row& row = m_rows[size_t(index.row())];
    switch (role) {
    case KeyRole: return row.key;
    case LeavingRole: return row.gone;
    }
    return row.gone ? row.values.value(role) : m_server->index(serverRowOf(index.row())).data(role);
}

int NotificationStack::rowOf(int serverRow) const
{
    for (int i = 0; i < count(); ++i) {
        if (m_rows[size_t(i)].gone) {
            continue;
        }
        if (serverRow == 0) {
            return i;
        }
        --serverRow;
    }
    return count();
}

int NotificationStack::serverRowOf(int row) const
{
    return int(std::count_if(m_rows.begin(), m_rows.begin() + row, [](const Row& r) { return !r.gone; }));
}

void NotificationStack::inserted(int first, int last)
{
    for (int i = first; i <= last; ++i) {
        const int row = rowOf(i);
        beginInsertRows({}, row, row);
        m_rows.insert(m_rows.begin() + row, Row { m_nextKey++, false, {} });
        endInsertRows();
    }
    Q_EMIT countChanged();
    dropLeaving(mostTiles);
}

// The server still has the rows: their values are kept for the way out.
void NotificationStack::freeze(int first, int last)
{
    std::vector<int> rows;
    for (int i = first; i <= last; ++i) {
        rows.push_back(rowOf(i));
    }
    const QList<int> roles = m_server->roleNames().keys();
    for (const int row : rows) {
        for (const int role : roles) {
            m_rows[size_t(row)].values.insert(role, data(index(row), role));
        }
    }
    for (const int row : rows) {
        m_rows[size_t(row)].gone = true;
    }
}

void NotificationStack::removed()
{
    Q_EMIT dataChanged(index(0), index(count() - 1), { LeavingRole });
    Q_EMIT leavingChanged();
    dropLeaving(mostTiles);
}

void NotificationStack::dropLeaving(int most)
{
    bool dropped = false;
    for (int i = 0; i < count() && count() > most;) {
        if (m_rows[size_t(i)].gone) {
            erase(i);
            dropped = true;
        } else {
            ++i;
        }
    }
    if (dropped) {
        Q_EMIT leavingChanged();
        Q_EMIT countChanged();
    }
}

void NotificationStack::changed(int first, int last)
{
    for (int i = first; i <= last; ++i) {
        const QModelIndex at = index(rowOf(i));
        Q_EMIT dataChanged(at, at);
    }
}

void NotificationStack::erase(int row)
{
    beginRemoveRows({}, row, row);
    m_rows.erase(m_rows.begin() + row);
    endRemoveRows();
}

void NotificationStack::release(int key)
{
    const auto it =
        std::find_if(m_rows.begin(), m_rows.end(), [key](const Row& row) { return row.key == key && row.gone; });
    if (it == m_rows.end()) {
        return;
    }
    erase(int(it - m_rows.begin()));
    Q_EMIT leavingChanged();
    Q_EMIT countChanged();
}

#include "moc_notificationstack.cpp"
