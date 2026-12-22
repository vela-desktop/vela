// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QQuickItem>
#include <QtQml/qqmlregistration.h>

// A logical slot for artwork. Only the child drawing uses pixelRect, so
// snapping one icon never moves its neighbours or its pointer target.
class PixelAlignedItem : public QQuickItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QRectF pixelRect READ pixelRect NOTIFY pixelRectChanged FINAL)

public:
    explicit PixelAlignedItem(QQuickItem* parent = nullptr);

    QRectF pixelRect() const { return m_rect; }

signals:
    void pixelRectChanged();

protected:
    void componentComplete() override;
    void itemChange(ItemChange change, const ItemChangeData& data) override;
    void updatePolish() override;

private slots:
    void resumeAlignment();

private:
    void watchPosition();

    QRectF m_rect;
    QMetaObject::Connection m_scroll;
    QList<QMetaObject::Connection> m_connections;
};
