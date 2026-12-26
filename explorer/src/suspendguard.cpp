// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "suspendguard.h"

#include "compositorsocket.h"

#include <fcntl.h>

SuspendGuard::SuspendGuard(QObject* parent)
    : QObject(parent)
{
    m_retry.setSingleShot(true);
    m_timeout.setSingleShot(true);
    connect(&m_retry, &QTimer::timeout, this, &SuspendGuard::acquire);
    connect(&m_timeout, &QTimer::timeout, this, [this] {
        m_unsupported |= m_socket.state() == QLocalSocket::ConnectedState;
        lost();
    });
    connect(&m_socket, &QLocalSocket::errorOccurred, this, &SuspendGuard::lost);
    connect(&m_socket, &QLocalSocket::disconnected, this, &SuspendGuard::lost);
    connect(&m_socket, &QLocalSocket::connected, this, [this] {
        if (::fcntl(int(m_socket.socketDescriptor()), F_SETFD, FD_CLOEXEC) < 0) {
            lost();
            return;
        }
        request();
    });
    m_socket.setReadBufferSize(32);
    connect(&m_socket, &QLocalSocket::readyRead, this, [this] {
        if (!m_socket.canReadLine()) {
            return;
        }
        m_timeout.stop();
        const QByteArray reply = m_socket.readLine();
        if (reply == "busy\n") {
            m_committed = true;
            m_unsupported = false; // it answers
            m_retry.start(500);
        } else if (reply == "ok\n") {
            m_held = true;
            m_committed = false;
            m_warned = m_unsupported = false;
            drain();
        } else {
            lost();
        }
    });
}

SuspendGuard::~SuspendGuard()
{
    m_socket.disconnect(this);
    m_socket.abort();
}

void SuspendGuard::start(QThreadPool& pool, int id, std::function<void()> work)
{
    m_pending.append({ &pool, id, std::move(work) });
    const auto desktops = qEnvironmentVariable("XDG_CURRENT_DESKTOP").split(u':');
    const bool vela = !qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY") && desktops.contains(QStringLiteral("Vela"));
    // Ask again even after a compositor that didn't answer, but without
    // making every operation wait for the same silence.
    if (!vela || m_held || ((m_warned || m_unsupported) && !m_committed)) {
        drain();
    }
    if (vela && !m_held && !m_timeout.isActive() && !m_retry.isActive()) {
        acquire();
    }
}

void SuspendGuard::cancel(int id)
{
    for (qsizetype i = 0; i < m_pending.size(); ++i) {
        if (m_pending.at(i).id == id) {
            // The caller has set the job's cancellation flag. Run only its
            // cancellation path, even if a committed sleep delays other jobs.
            submit(m_pending.takeAt(i));
            return;
        }
    }
}

void SuspendGuard::acquire()
{
    if (m_socket.state() == QLocalSocket::ConnectedState) {
        request();
    } else {
        m_timeout.start(1000);
        m_socket.connectToServer(compositor::socketPath());
    }
}

void SuspendGuard::request()
{
    m_timeout.start(1000);
    if (m_socket.write("power-job 1\n") < 0) {
        lost();
    }
}

void SuspendGuard::lost()
{
    if ((!m_active && m_pending.isEmpty()) || m_retry.isActive()) {
        return;
    }
    m_timeout.stop();
    m_held = false;
    m_retry.start(1000);
    m_socket.abort();
    if (!m_warned && qEnvironmentVariableIsSet("WAYLAND_DISPLAY")) {
        m_warned = true;
        // The files are safe and there is nothing to do about it: a dialog
        // would read as an operation that failed.
        qWarning("Files: no protection from automatic suspend, trying again");
    }
    // A definite busy reply is stronger than a subsequent socket failure.
    if (!m_committed) {
        drain();
    }
}

void SuspendGuard::drain()
{
    while (!m_pending.isEmpty()) {
        submit(m_pending.takeFirst());
    }
}

void SuspendGuard::submit(Task task)
{
    ++m_active;
    task.pool->start([this, work = std::move(task.work)] {
        work();
        // Queue after any restore handoff posted by work(). FileOps drains
        // all worker pools before destroying this child.
        QMetaObject::invokeMethod(this, &SuspendGuard::finished, Qt::QueuedConnection);
    });
}

void SuspendGuard::finished()
{
    if (--m_active || !m_pending.isEmpty()) {
        return;
    }
    m_retry.stop();
    m_timeout.stop();
    if (m_held) {
        m_socket.write("power-job 0\n");
        m_socket.flush();
    }
    m_held = m_warned = m_committed = false;
    m_socket.abort(); // Disconnect releases even when the last write failed.
}
