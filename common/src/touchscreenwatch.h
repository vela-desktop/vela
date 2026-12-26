// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QObject>

// Vela keeps the seat capability while a touchscreen is turned off, so
// Settings can turn it back on. Qt keeps a device registered after unplug.
class TouchscreenWatch : public QObject {
    Q_OBJECT

public:
    explicit TouchscreenWatch(QObject* parent = nullptr);

signals:
    void availableChanged(bool available);

private:
    class Seat;
    void setAvailable(bool available);
    bool m_available = false;
};
