// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QtWaylandClient/QWaylandClientExtension>

// Observe Qt's own registry queue without binding another copy of the
// global. A borrowed handle can still compare equal just after removal.
// Use only for interfaces Vela advertises once per display.
class WaylandPresence final : public QWaylandClientExtension {
public:
    WaylandPresence(const wl_interface* interface, QObject* parent)
        : QWaylandClientExtension(1)
        , m_interface(interface)
    {
        setParent(parent);
        connect(this, &QWaylandClientExtension::activeChanged, this, [this] { ++m_generation; });
        initialize();
    }

    const wl_interface* extensionInterface() const override { return m_interface; }
    void bind(wl_registry*, int, int) override { }
    quint64 generation() const { return isActive() ? m_generation : 0; }

private:
    const wl_interface* m_interface;
    quint64 m_generation = 0;
};
