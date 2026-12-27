// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QtWaylandClient/QWaylandClientExtension>

// Observe Qt's own registry queue without binding another copy of the
// global.
// Use only for interfaces Vela advertises once per display.
class WaylandPresence final : public QWaylandClientExtension {
public:
    WaylandPresence(const wl_interface* interface, QObject* parent)
        : QWaylandClientExtension(1)
        , m_interface(interface)
    {
        setParent(parent);
        initialize();
    }

    const wl_interface* extensionInterface() const override { return m_interface; }
    void bind(wl_registry*, int, int) override { }

private:
    const wl_interface* m_interface;
};
