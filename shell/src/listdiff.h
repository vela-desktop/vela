// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QAbstractListModel>
#include <QList>
#include <QSet>

#include <algorithm>

// The steps that turn one list of distinct keys into another, for a model
// that tells its views what changed instead of resetting (docs/start-menu.md
// §9.2): a reset makes the view destroy and recreate every delegate, while
// rows that stay keep theirs.
//
// The plan removes what is gone (in ranges, from the end), then walks the
// new list: a row already there stays, one further down moves up, and a
// run of new keys is inserted at once. Applied in order, each step's rows
// are those of the list as the previous steps left it.
namespace ListDiff {

struct Step {
    enum Kind { Remove, Insert, Move } kind;
    int first; // Remove, Insert: the rows; Move: the row that moves
    int last; // Remove, Insert: the last row; Move: where it goes (first > last)
};

// Gives up (returns false, `steps` partial) past `limit` steps: then a reset
// costs less than the signals.
template <typename Key = int> bool plan(const QList<Key>& from, const QList<Key>& to, QList<Step>& steps, int limit)
{
    steps.clear();
    const QSet<Key> wanted(to.cbegin(), to.cend());
    if (wanted.size() != to.size()) {
        return false;
    }
    QList<Key> current = from;
    // Removals, from the end so that the rows before stay where they are.
    for (int row = int(current.size()) - 1; row >= 0;) {
        if (wanted.contains(current.at(row))) {
            --row;
            continue;
        }
        int first = row;
        while (first > 0 && !wanted.contains(current.at(first - 1))) {
            --first;
        }
        steps.append({ Step::Remove, first, row });
        if (steps.size() > limit) {
            return false;
        }
        current.remove(first, row - first + 1);
        row = first - 1;
    }

    const QSet<Key> present(current.cbegin(), current.cend());
    if (present.size() != current.size()) {
        return false;
    }
    for (int row = 0; row < to.size(); ++row) {
        const Key& key = to.at(row);
        if (row < current.size() && current.at(row) == key) {
            continue;
        }
        if (present.contains(key)) {
            // Further down (everything above is already in place).
            const int at = int(current.indexOf(key, row));
            steps.append({ Step::Move, at, row });
            current.move(at, row);
        } else {
            int last = row;
            while (last + 1 < to.size() && !present.contains(to.at(last + 1))) {
                ++last;
            }
            steps.append({ Step::Insert, row, last });
            current.insert(row, last - row + 1, Key {});
            // The keys are distinct: those inserted come back nowhere else.
            std::copy(to.cbegin() + row, to.cbegin() + last + 1, current.begin() + row);
            row = last;
        }
        if (steps.size() > limit) {
            return false;
        }
    }
    return true;
}

template <typename Item> void applyStep(QList<Item>& list, const Step& step, const QList<Item>& to)
{
    switch (step.kind) {
    case Step::Remove: list.remove(step.first, step.last - step.first + 1); break;
    case Step::Insert:
        list.insert(step.first, step.last - step.first + 1, to.at(step.first));
        std::copy(to.cbegin() + step.first + 1, to.cbegin() + step.last + 1, list.begin() + step.first + 1);
        break;
    case Step::Move: list.move(step.first, step.last); break;
    }
}

template <typename Key = int> void apply(QList<Key>& list, const QList<Step>& steps, const QList<Key>& to)
{
    for (const Step& step : steps) {
        applyStep(list, step, to);
    }
}

// Apply structural changes with the Qt notifications that preserve persistent
// indexes and delegates. The caller owns role comparisons for surviving rows.
class Model : public QAbstractListModel {
protected:
    using QAbstractListModel::QAbstractListModel;

    template <typename Item> void applySteps(QList<Item>& rows, const QList<Step>& steps, const QList<Item>& to)
    {
        applyChanges(steps, [&](const Step& step) { applyStep(rows, step, to); });
    }

    template <typename Change> void applyChanges(const QList<Step>& steps, Change change)
    {
        for (const Step& step : steps) {
            switch (step.kind) {
            case Step::Remove:
                beginRemoveRows({}, step.first, step.last);
                change(step);
                endRemoveRows();
                break;
            case Step::Insert:
                beginInsertRows({}, step.first, step.last);
                change(step);
                endInsertRows();
                break;
            case Step::Move:
                beginMoveRows({}, step.first, step.first, {}, step.last);
                change(step);
                endMoveRows();
                break;
            }
        }
    }
};

} // namespace ListDiff
