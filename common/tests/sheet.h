// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QAbstractItemModel>
#include <QPointingDevice>
#include <QQuickItem>
#include <QQuickWindow>
#include <QWheelEvent>

namespace vela::test {

// A virtual table and a two-level tree. Even the offscreen fixture can
// scroll through a million cells without allocating them.
class Sheet : public QAbstractItemModel {
    Q_OBJECT

public:
    using QAbstractItemModel::QAbstractItemModel;
    int rowCount(const QModelIndex& parent = {}) const override
    {
        if (!parent.isValid()) {
            return 10000;
        }
        return parent.column() == 0 && parent.internalId() == 0 ? 4 : 0;
    }
    int columnCount(const QModelIndex& = {}) const override { return 100; }
    QModelIndex index(int row, int column, const QModelIndex& parent = {}) const override
    {
        return hasIndex(row, column, parent) ? createIndex(row, column, quintptr(parent.row() + 1)) : QModelIndex {};
    }
    QModelIndex parent(const QModelIndex& index) const override
    {
        return index.internalId() ? createIndex(int(index.internalId() - 1), 0, quintptr(0)) : QModelIndex {};
    }
    QHash<int, QByteArray> roleNames() const override
    {
        return { { Qt::DisplayRole, "display" }, { Qt::UserRole, "itemKey" } };
    }

    Q_INVOKABLE int rowForKey(int key) const
    {
        const int row = key / 10 - 1;
        return m_reverse ? rowCount() - 1 - row : row;
    }
    Q_INVOKABLE void reverse()
    {
        beginResetModel();
        m_reverse = !m_reverse;
        endResetModel();
    }

    QVariant data(const QModelIndex& index, int role) const override
    {
        if (!index.isValid()) {
            return {};
        }
        const int parent = index.internalId() ? int(index.internalId() - 1) : index.row();
        const int root = m_reverse ? rowCount() - parent : parent + 1;
        const int child = index.internalId() ? index.row() + 1 : 0;
        if (role == Qt::UserRole) {
            return root * 10 + child;
        }
        if (role == Qt::DisplayRole) {
            return QStringLiteral("%1.%2 / %3").arg(root).arg(child).arg(index.column() + 1);
        }
        return {};
    }

    Q_INVOKABLE void swipe(QQuickItem* view, int dx, int dy)
    {
        const auto send = [this, view](QPoint delta, Qt::ScrollPhase phase) {
            const QPointF at = view->mapToScene({ view->width() / 2, view->height() / 2 });
            QWheelEvent event(at, view->window()->mapToGlobal(at), delta, delta * 8, Qt::NoButton, Qt::NoModifier,
                phase, false, Qt::MouseEventSynthesizedBySystem, &m_touchpad);
            event.setTimestamp(m_time += 8);
            QCoreApplication::sendEvent(view->window(), &event);
        };
        send({}, Qt::ScrollBegin);
        for (int i = 0; i < 18; ++i) {
            send({ dx, dy }, Qt::ScrollUpdate);
        }
        send({}, Qt::ScrollEnd);
    }

private:
    QPointingDevice m_touchpad { QStringLiteral("touchpad"), 0, QInputDevice::DeviceType::TouchPad,
        QPointingDevice::PointerType::Finger, QInputDevice::Capability::Position | QInputDevice::Capability::Scroll, 2,
        0 };
    bool m_reverse = false;
    quint64 m_time = 1000;
};

} // namespace vela::test
