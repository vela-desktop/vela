// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QDBusServiceWatcher>
#include <QObject>

// The backend does not register with the compositor until it actually
// receives an authenticated Inhibit. Probe the public route, once per
// owner change or newly eligible session, without touching ScreenSaver.
class PortalProbe : public QObject {
public:
    explicit PortalProbe(QObject* parent = nullptr);
    void setActive(bool eligible);

private:
    void probe();

    QDBusServiceWatcher m_watcher;
    bool m_active = false;
    bool m_probing = false;
    bool m_again = false;
    bool m_restarted = false;
};
