// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QList>
#include <QLocalSocket>
#include <QObject>
#include <QPair>
#include <QTimer>
#include <QVariantMap>

// The active shell publishes the same revision that drives the compositor.
// One edit is on its way at a time, identified even when notifications overtake
// its reply; those made meanwhile wait their turn. The state shows them all at
// once, and keeps the last known values, not valid, while the shell is away.
class PowerPanel final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantMap state READ state NOTIFY changed)
    Q_PROPERTY(bool pending READ pending NOTIFY changed)
    // An edit was not saved, until the next one, a newer policy or clearError().
    Q_PROPERTY(bool error READ error NOTIFY changed)
    // The shell went away or never answered: false while first connecting.
    Q_PROPERTY(bool lost READ lost NOTIFY changed)
public:
    explicit PowerPanel(QObject* parent = nullptr);
    ~PowerPanel() override { m_socket.disconnect(this); }
    QVariantMap state() const { return m_view; }
    bool pending() const { return m_pending; }
    bool error() const { return m_error; }
    bool lost() const { return m_lost; }
    Q_INVOKABLE void setValue(const QString& key, int value);
    Q_INVOKABLE void clearError();

signals:
    void changed();

private:
    void receive();
    void disconnected();
    void send();
    void show();
    QLocalSocket m_socket;
    QTimer m_retry, m_timeout;
    QVariantMap m_state, m_view;
    QList<QPair<QString, int>> m_edits; // the first is on its way when pending
    qint64 m_id = 0;
    bool m_pending = false;
    bool m_error = false;
    bool m_lost = false;
};
