// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "pixelaligneditem.h"
#include "quickitems.h"

#include <QQuickWindow>

#include <cmath>
#include <utility>

PixelAlignedItem::PixelAlignedItem(QQuickItem* parent)
    : QQuickItem(parent)
{
    // Qt Quick sends DPR changes only to items with this flag, even
    // though the child supplies the actual scene graph node.
    setFlag(ItemHasContents);
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
    // Let Qt propagate ancestor geometry changes down the item tree.
    // Avoid three signal connections per ancestor per list delegate.
    setFlag(ItemObservesViewport);
#endif
}

void PixelAlignedItem::componentComplete()
{
    QQuickItem::componentComplete();
    connect(this, &QQuickItem::windowChanged, this, &PixelAlignedItem::watchPosition);
    connect(this, &QQuickItem::widthChanged, this, &PixelAlignedItem::polish);
    connect(this, &QQuickItem::heightChanged, this, &PixelAlignedItem::polish);
    watchPosition();
}

void PixelAlignedItem::itemChange(ItemChange change, const ItemChangeData& data)
{
    QQuickItem::itemChange(change, data);
    if (change == ItemDevicePixelRatioHasChanged || change == ItemVisibleHasChanged) {
        polish();
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
    if (change == ItemTransformHasChanged && !m_scroll && isVisible()) {
        polish();
    }
#endif
}

void PixelAlignedItem::watchPosition()
{
    for (const auto& connection : std::as_const(m_connections)) {
        disconnect(connection);
    }
    m_connections.clear();
#if QT_VERSION < QT_VERSION_CHECK(6, 9, 0)
    for (QQuickItem* item = this; item; item = item->parentItem()) {
        m_connections.append(connect(item, &QQuickItem::xChanged, this, &PixelAlignedItem::polish));
        m_connections.append(connect(item, &QQuickItem::yChanged, this, &PixelAlignedItem::polish));
        m_connections.append(connect(item, &QQuickItem::parentChanged, this, &PixelAlignedItem::watchPosition));
    }
#endif
    if (window()) {
        m_connections.append(connect(window(), &QWindow::widthChanged, this, &PixelAlignedItem::polish));
        m_connections.append(connect(window(), &QWindow::heightChanged, this, &PixelAlignedItem::polish));
    }
    resumeAlignment();
}

void PixelAlignedItem::resumeAlignment()
{
    disconnect(m_scroll);
    m_scroll = {};
    polish();
}

void PixelAlignedItem::updatePolish()
{
    if (!window() || !isVisible() || m_scroll) {
        return;
    }

    // Align the resting layout, leaving press scales, panel transitions
    // and drag transforms to move the whole drawing continuously.
    QPointF origin;
    for (QQuickItem* item = this; item; item = item->parentItem()) {
        origin += item->position();
        // Keep the offset fixed while a Flickable moves. Use its QML API
        // without linking to Qt Quick's private C++ implementation.
        if (!m_rect.isEmpty() && vela::quick::isFlickable(item) && item->property("moving").toBool()) {
            m_scroll = connect(item, SIGNAL(movingChanged()), this, SLOT(resumeAlignment()));
            return;
        }
    }

    // Qt projects the whole logical window onto a whole-pixel buffer.
    // At 175%, 1097 logical units cover 1920 pixels, not 1919.75.
    const qreal scale = window()->effectiveDevicePixelRatio();
    const auto ratio = [scale](int length) { return length > 0 ? std::round(length * scale) / length : scale; };
    const qreal sx = ratio(window()->width());
    const qreal sy = ratio(window()->height());
    const QRectF rect(std::round(origin.x() * sx) / sx - origin.x(), std::round(origin.y() * sy) / sy - origin.y(),
        std::round(width() * scale) / sx, std::round(height() * scale) / sy);
    if (m_rect != rect) {
        m_rect = rect;
        emit pixelRectChanged();
    }
}
