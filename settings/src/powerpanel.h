// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QLocalSocket>
#include <QObject>
#include <QTimer>
#include <QVariantMap>

// The active shell publishes the same revision that drives the compositor.
// Keep one pending edit, identified even when notifications overtake its reply.
class PowerPanel final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantMap state READ state NOTIFY changed)
    Q_PROPERTY(bool pending READ pending NOTIFY changed)
    Q_PROPERTY(bool error READ error NOTIFY changed)
public:
    explicit PowerPanel(QObject* parent = nullptr);
    ~PowerPanel() override { m_socket.disconnect(this); }
    QVariantMap state() const { return m_view; }
    bool pending() const { return m_pending; }
    bool error() const { return m_error; }
    Q_INVOKABLE void setValue(const QString& key, int value);

signals:
    void changed();

private:
    void receive();
    void lost();
    QLocalSocket m_socket;
    QTimer m_retry, m_timeout;
    QVariantMap m_state, m_view;
    qint64 m_id = 0;
    bool m_pending = false;
    bool m_error = false;
};
