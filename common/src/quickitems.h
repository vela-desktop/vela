// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QMetaProperty>
#include <QQuickItem>

namespace vela::quick {

// Use the enum of the public QML property. Both the implementing C++
// class and the name of its enum can change independently of the QML API.
inline QMetaEnum propertyEnum(const QQuickItem* item, const char* name)
{
    const QMetaObject* meta = item->metaObject();
    const QMetaProperty property = meta->property(meta->indexOfProperty(name));
    return property.isValid() && property.isEnumType() ? property.enumerator() : QMetaEnum {};
}

inline bool isFlickable(const QQuickItem* item)
{
    const auto directions = propertyEnum(item, "flickableDirection");
    return directions.isValid() && directions.keyToValue("HorizontalAndVerticalFlick") >= 0
        && item->metaObject()->indexOfMethod("cancelFlick()") >= 0;
}

inline bool isReadyImage(const QQuickItem* item)
{
    const auto status = propertyEnum(item, "status");
    if (!status.isValid()) {
        return false;
    }
    const int ready = status.keyToValue("Ready");
    const QMetaObject* meta = item->metaObject();
    return ready >= 0 && meta->indexOfProperty("paintedWidth") >= 0 && meta->indexOfProperty("paintedHeight") >= 0
        && item->property("status").toInt() == ready;
}

} // namespace vela::quick
