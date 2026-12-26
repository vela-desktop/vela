// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QLocalSocket>
#include <QThreadPool>
#include <QTimer>

#include <functional>

// One compositor lease per Files process. All bookkeeping is on the GUI
// thread, including promotion from a metadata worker to a restore transfer.
class SuspendGuard final : public QObject {
    Q_OBJECT

public:
    explicit SuspendGuard(QObject* parent);
    ~SuspendGuard() override;
    void start(QThreadPool& pool, int id, std::function<void()> work);
    void cancel(int id);

private:
    struct Task {
        QThreadPool* pool = nullptr;
        int id = 0;
        std::function<void()> work;
    };

    void submit(Task task);
    void acquire();
    void request();
    void lost();
    void drain();
    void finished();

    QList<Task> m_pending;
    int m_active = 0;
    QLocalSocket m_socket;
    QTimer m_timeout;
    QTimer m_retry;
    bool m_held = false;
    bool m_committed = false;
    bool m_warned = false;
    // The last compositor never answered, as one from before an update.
    bool m_unsupported = false;
};
