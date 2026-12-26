// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "requested.h"

#include <QObject>
#include <QString>

// Only the Settings example embeds this client. Deliver replies explicitly
// so a refusal and a detached service can be replayed in the same order.
class FakeService : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool connected READ connected NOTIFY changed)
    Q_PROPERTY(bool value READ value NOTIFY changed)
    Q_PROPERTY(bool pending READ pending NOTIFY changed)
    Q_PROPERTY(int requests READ requests NOTIFY changed)
    Q_PROPERTY(bool refused READ refused NOTIFY changed)

public:
    bool connected() const { return m_connected; }
    bool value() const { return m_request.value(m_actual); }
    bool pending() const { return m_request.wanted().has_value(); }
    int requests() const { return int(m_last); }
    bool refused() const { return m_refused; }

    Q_INVOKABLE void ask(bool value)
    {
        if (m_connected) {
            m_refused = false;
            m_last = m_request.ask(value);
            emit changed();
        }
    }

    Q_INVOKABLE void reply(int id, bool accept)
    {
        if (id <= 0 || !m_request.pending(Requested::Id(id))) {
            return;
        }
        if (accept) {
            m_actual = value();
            m_request.reported(m_actual);
            emit changed();
        } else {
            m_refused = true;
            m_request.refused(Requested::Id(id));
        }
    }

    Q_INVOKABLE void toggleService()
    {
        m_connected = !m_connected;
        m_request.cancel();
        m_refused = false;
        emit changed();
    }

signals:
    void changed();

private:
    // A generous timeout leaves room to inspect each intermediate state.
    Requested m_request { [this] { emit changed(); }, 60000 };
    Requested::Id m_last = 0;
    bool m_connected = true;
    bool m_refused = false;
    bool m_actual = false;
};
