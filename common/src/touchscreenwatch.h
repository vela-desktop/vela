// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QObject>

#include <cstdint>

struct wl_registry;
struct wl_seat;

// Vela keeps the seat capability while a touchscreen is turned off, so
// Settings can turn it back on. Qt keeps a device registered after unplug.
class TouchscreenWatch : public QObject {
    Q_OBJECT

public:
    explicit TouchscreenWatch(QObject* parent = nullptr);
    ~TouchscreenWatch() override;
    bool available() const { return m_available; }

signals:
    void availableChanged(bool available);

private:
    static void global(void*, wl_registry*, uint32_t, const char*, uint32_t);
    static void removed(void*, wl_registry*, uint32_t);
    static void capabilities(void*, wl_seat*, uint32_t);
    void shutdown();

    wl_registry* m_registry = nullptr;
    wl_seat* m_seat = nullptr;
    uint32_t m_name = 0;
    bool m_available = false;
};
