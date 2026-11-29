// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "searchresults.h"

#include "appmodel.h"
#include "listdiff.h"

#include <algorithm>
#include <limits>

namespace {

QString groupName(SearchResults::Group group)
{
    switch (group) {
    case SearchResults::Group::Calculator: return QStringLiteral("calculator");
    case SearchResults::Group::Apps: return QStringLiteral("app");
    case SearchResults::Group::Windows: return QStringLiteral("window");
    case SearchResults::Group::Settings: return QStringLiteral("setting");
    }
    return {};
}

int bestTier(const QList<SearchResults::Row>& rows)
{
    int best = std::numeric_limits<int>::max();
    for (const SearchResults::Row& row : rows) {
        best = std::min(best, row.tier);
    }
    return best;
}

} // namespace

SearchResults::SearchResults(AppModel* apps, QObject* parent)
    : QAbstractListModel(parent)
    , m_apps(apps)
{
    // The catalogue changing (an app installed while Start is open) or the
    // usage reordering the apps: the apps' rows follow. Not while the query
    // is being set, which rebuilds once at the end.
    const auto follow = [this] {
        if (!m_settingQuery) {
            rebuild();
        }
    };
    connect(m_apps, &QAbstractItemModel::modelReset, this, follow);
    connect(m_apps, &QAbstractItemModel::rowsInserted, this, follow);
    connect(m_apps, &QAbstractItemModel::rowsRemoved, this, follow);
    connect(m_apps, &QAbstractItemModel::rowsMoved, this, follow);
    connect(m_apps, &QAbstractItemModel::dataChanged, this, follow);
}

int SearchResults::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : count();
}

QVariant SearchResults::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_rows.size()) {
        return {};
    }
    const Row& row = m_rows.at(index.row());
    switch (role) {
    case KindRole:
    case GroupRole: return groupName(row.group);
    case ResultIdRole: return row.id;
    case TitleRole:
    case Qt::DisplayRole: return row.title;
    case SubtitleRole: return row.subtitle;
    case IconRole: return row.icon;
    default: return {};
    }
}

QHash<int, QByteArray> SearchResults::roleNames() const
{
    return {
        { KindRole, "kind" },
        { GroupRole, "group" },
        { ResultIdRole, "resultId" },
        { TitleRole, "title" },
        { SubtitleRole, "subtitle" },
        { IconRole, "iconName" },
    };
}

void SearchResults::setQuery(const QString& query)
{
    if (query == m_query) {
        return;
    }
    m_query = query;
    m_settingQuery = true;
    m_apps->setQuery(query);
    m_settingQuery = false;
    rebuild();
    emit queryChanged();
}

bool SearchResults::activate(int row)
{
    if (row < 0 || row >= m_rows.size()) {
        return false;
    }
    const Row& r = m_rows.at(row);
    switch (r.group) {
    case Group::Apps: return m_apps->launchId(r.id);
    default: return false;
    }
}

QList<SearchResults::Row> SearchResults::ordered(const QList<QList<Row>>& groups)
{
    QList<Row> calculator;
    QList<Row> apps; // with the windows after them
    QList<Row> windows;
    QList<Row> settings;
    for (const QList<Row>& group : groups) {
        for (const Row& row : group) {
            switch (row.group) {
            case Group::Calculator: calculator.append(row); break;
            case Group::Apps: apps.append(row); break;
            case Group::Windows: windows.append(row); break;
            case Group::Settings: settings.append(row); break;
            }
        }
    }
    // The apps' block is placed by its apps, by its windows if it has none.
    const int appsTier = apps.isEmpty() ? bestTier(windows) : bestTier(apps);
    apps += windows;
    QList<Row> out = calculator;
    if (bestTier(settings) < appsTier) {
        out += settings;
        out += apps;
    } else {
        out += apps;
        out += settings;
    }
    return out;
}

int SearchResults::keyOf(const Row& row)
{
    const QString name = groupName(row.group) + u'\x1f' + row.id;
    const auto it = m_keyIds.constFind(name);
    if (it != m_keyIds.cend()) {
        return *it;
    }
    const int key = int(m_keyIds.size());
    m_keyIds.insert(name, key);
    return key;
}

void SearchResults::rebuild()
{
    QList<Row> appRows;
    if (!m_query.trimmed().isEmpty()) {
        const int count = m_apps->rowCount();
        appRows.reserve(count);
        for (int r = 0; r < count; ++r) {
            const QModelIndex index = m_apps->index(r);
            appRows.append(
                { Group::Apps, index.data(AppModel::IdRole).toString(), index.data(AppModel::NameRole).toString(),
                    QString(), index.data(AppModel::IconRole).toString(), m_apps->tierAt(r) });
        }
    }
    QList<Row> rows = ordered({ appRows });

    QList<int> keys;
    keys.reserve(rows.size());
    for (const Row& row : std::as_const(rows)) {
        keys.append(keyOf(row));
    }

    const int previousCount = count();
    constexpr int maxSteps = 32; // as AppModel: past it, a reset costs less
    QList<ListDiff::Step> steps;
    if (!ListDiff::plan(m_keys, keys, steps, maxSteps)) {
        beginResetModel();
        m_rows = std::move(rows);
        m_keys = std::move(keys);
        endResetModel();
    } else {
        for (const ListDiff::Step& step : std::as_const(steps)) {
            switch (step.kind) {
            case ListDiff::Step::Remove:
                beginRemoveRows({}, step.first, step.last);
                m_rows.remove(step.first, step.last - step.first + 1);
                m_keys.remove(step.first, step.last - step.first + 1);
                endRemoveRows();
                break;
            case ListDiff::Step::Insert:
                beginInsertRows({}, step.first, step.last);
                m_rows.insert(step.first, step.last - step.first + 1, Row {});
                m_keys.insert(step.first, step.last - step.first + 1, 0);
                std::copy(rows.cbegin() + step.first, rows.cbegin() + step.last + 1, m_rows.begin() + step.first);
                std::copy(keys.cbegin() + step.first, keys.cbegin() + step.last + 1, m_keys.begin() + step.first);
                endInsertRows();
                break;
            case ListDiff::Step::Move:
                beginMoveRows({}, step.first, step.first, {}, step.last);
                m_rows.move(step.first, step.last);
                m_keys.move(step.first, step.last);
                endMoveRows();
                break;
            }
        }
        Q_ASSERT(m_keys == keys);
        // Rows that stayed may have changed (an app renamed): their data now.
        for (int r = 0; r < rows.size(); ++r) {
            const Row& now = rows.at(r);
            Row& was = m_rows[r];
            if (was.title != now.title || was.subtitle != now.subtitle || was.icon != now.icon
                || was.tier != now.tier) {
                was = now;
                emit dataChanged(index(r), index(r));
            }
        }
    }
    if (m_rows.isEmpty()) {
        m_keyIds.clear(); // nothing shown: the numbers can start again
    }
    if (count() != previousCount) {
        emit countChanged();
    }
}
