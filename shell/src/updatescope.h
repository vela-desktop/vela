// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QObject>
#include <QSocketNotifier>
#include <QTimer>

// Independent of the updater's connection and state files. A disconnected
// observer or a restarted shell must not discard a surviving transaction.
class UpdateScope final : public QObject {
    Q_OBJECT

public:
    explicit UpdateScope(QObject* parent = nullptr);
    ~UpdateScope() override;
    bool blocked() const { return m_blocked; }
    bool unavailable() const { return m_unavailable; }
    void reconcile();
    void refresh();

signals:
    void blockedChanged();
    void refreshed(bool blocked);
    void retriesExhausted();

private slots:
    void unitChanged(const QString& name);

private:
    void subscribe();
    void setBlocked(bool blocked);
    void failed();
    bool checkWorkers(bool& live);

    QString m_prefix;
    QSocketNotifier m_events { QSocketNotifier::Read };
    QTimer m_retry;
    bool m_blocked = true;
    bool m_unavailable = false;
    bool m_pending = false;
    bool m_again = false;
    bool m_subscribed = false;
    quint64 m_owner = 0;
    int m_attempt = 0;
};
