// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "notebook.h"

#include <QTimer>

#include <algorithm>
#include <array>

QHash<int, QByteArray> Notebook::roleNames() const
{
    return { { KeyRole, "noteKey" }, { TitleRole, "noteTitle" }, { RevisionRole, "revision" } };
}

int Notebook::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : m_count;
}

QVariant Notebook::data(const QModelIndex& index, int role) const
{
    if (!checkIndex(index, CheckIndexOption::IndexIsValid | CheckIndexOption::ParentIsInvalid)) {
        return {};
    }
    const int key = index.row() + 1;
    switch (role) {
    case KeyRole: return key;
    case TitleRole:
    case Qt::DisplayRole: return title(key);
    case RevisionRole: return revision(key);
    default: return {};
    }
}

QString Notebook::title(int key) const
{
    if (key < 1 || key > limit) {
        return {};
    }
    const auto it = m_edits.constFind(key);
    if (it != m_edits.cend()) {
        return it->title;
    }
    // Place names are sample data. The interface around them is translated.
    static const std::array names { QStringLiteral("Vernazza"), QStringLiteral("Porto"), QStringLiteral("Kyōto"),
        QStringLiteral("İzmir"), QStringLiteral("Bergen"), QStringLiteral("Palermo"), QStringLiteral("مراكش"),
        QStringLiteral("Oaxaca"), QStringLiteral("Reykjavík"), QStringLiteral("Valparaíso") };
    return QStringLiteral("%1 · %2").arg(names[(key - 1) % names.size()]).arg(key, 4, 10, QLatin1Char('0'));
}

int Notebook::revision(int key) const
{
    const auto it = m_edits.constFind(key);
    return it != m_edits.cend() ? it->revision : 0;
}

void Notebook::schedule(int request, bool fail)
{
    if (!m_manual) {
        QTimer::singleShot(240, this, [this, request, fail] { finish(request, !fail); });
    }
}

int Notebook::refresh(int count, bool fail)
{
    const int request = ++m_next;
    m_load = request;
    m_requested = std::clamp(count, 0, limit);
    m_state = Loading;
    schedule(request, fail);
    emit stateChanged();
    return request;
}

int Notebook::retry()
{
    return refresh(m_requested);
}

int Notebook::save(int key, int revision, const QString& title, bool fail)
{
    if (key < 1 || key > limit || title.trimmed().isEmpty()) {
        return 0;
    }
    const int request = ++m_next;
    m_pending.insert(request, { key, revision, title.trimmed() });
    schedule(request, fail);
    return request;
}

void Notebook::finish(int request, bool success)
{
    if (!request) {
        return;
    }
    if (request == m_load) {
        m_load = 0;
        // The keys in the shared prefix remain valid in every projection.
        if (success && m_count < m_requested) {
            beginInsertRows({}, m_count, m_requested - 1);
            m_count = m_requested;
            endInsertRows();
        } else if (success && m_count > m_requested) {
            beginRemoveRows({}, m_requested, m_count - 1);
            m_count = m_requested;
            endRemoveRows();
        }
        m_state = !success ? Error : m_count ? Ready : Empty;
        emit stateChanged();
        return;
    }
    const auto it = m_pending.find(request);
    if (it == m_pending.end()) {
        return; // a superseded load or a duplicate reply
    }
    auto edit = it.value();
    m_pending.erase(it);
    if (!success || revision(edit.key) != edit.revision) {
        emit finished(request, success ? Conflict : Failed);
        return;
    }
    ++edit.revision;
    m_edits.insert(edit.key, edit);
    ++m_writes;
    if (edit.key <= m_count) {
        const QModelIndex row = index(edit.key - 1);
        emit dataChanged(row, row, { TitleRole, RevisionRole, Qt::DisplayRole });
    }
    emit writesChanged();
    emit stored(edit.key);
    emit finished(request, Saved);
}

NoteList::NoteList(QObject* parent)
    : QSortFilterProxyModel(parent)
{
    setSortRole(Notebook::KeyRole);
    setFilterRole(Notebook::TitleRole);
    setFilterCaseSensitivity(Qt::CaseInsensitive);
    sort(0);
}

void NoteList::setQuery(const QString& text)
{
    if (m_query != text) {
        m_query = text;
        setFilterFixedString(text.trimmed());
        emit queryChanged();
    }
}

void NoteList::setReversed(bool descending)
{
    if (reversed() != descending) {
        sort(0, descending ? Qt::DescendingOrder : Qt::AscendingOrder);
        emit reversedChanged();
    }
}

int NoteList::keyAt(int row) const
{
    return row >= 0 && row < rowCount() ? index(row, 0).data(Notebook::KeyRole).toInt() : 0;
}

int NoteList::rowForKey(int key) const
{
    const auto* source = sourceModel();
    return source && key > 0 && key <= source->rowCount() ? mapFromSource(source->index(key - 1, 0)).row() : -1;
}
