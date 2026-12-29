// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "compositorconnection.h"

#include <utility>

namespace {

constexpr int retryMs = 1000;
constexpr int deadlineMs = 3000;
// More than any state the compositor writes, and than the commands it can
// leave unread while it works.
constexpr qsizetype maxLine = 1024 * 1024;
constexpr qint64 maxUnsent = 65536;

} // namespace

CompositorConnection::CompositorConnection(Lines lines, QObject* parent)
    : QObject(parent)
    , m_lines(lines)
{
    m_retry.setSingleShot(true);
    m_retry.setInterval(retryMs);
    connect(&m_retry, &QTimer::timeout, this, &CompositorConnection::attempt);
    // The other side can be too stuck to take connections. Qt gives up on
    // those after 30 seconds, without a signal.
    m_deadline.setSingleShot(true);
    m_deadline.setInterval(deadlineMs);
    connect(&m_deadline, &QTimer::timeout, this, &CompositorConnection::drop);
    connect(&m_socket, &QLocalSocket::connected, this, [this] {
        m_deadline.stop();
        m_connected = true;
        emit connected();
    });
    connect(&m_socket, &QLocalSocket::readyRead, this, &CompositorConnection::read);
    connect(&m_socket, &QLocalSocket::disconnected, this, [this] {
        if (m_connected) {
            drop();
        }
    });
    connect(&m_socket, &QLocalSocket::errorOccurred, this, [this] {
        // Of a connection made, `disconnected` follows. Failing to connect,
        // the socket still says "connecting": attempt() starts it afresh.
        if (!m_connected && !m_path.isEmpty() && !m_retry.isActive()) {
            m_deadline.stop();
            m_retry.start();
            emit unavailable();
        }
    });
}

CompositorConnection::~CompositorConnection()
{
    m_socket.disconnect(this);
}

void CompositorConnection::open(const QString& path)
{
    if (m_path.isEmpty()) {
        m_path = path;
        attempt();
    }
}

void CompositorConnection::close()
{
    m_path.clear();
    m_retry.stop();
    m_deadline.stop();
    m_connected = false;
    m_buffer.clear();
    m_socket.abort();
}

void CompositorConnection::attempt()
{
    m_socket.abort();
    m_deadline.start(); // first: connecting can succeed or fail at once
    m_socket.connectToServer(m_path);
}

void CompositorConnection::drop()
{
    if (m_path.isEmpty() || m_retry.isActive()) {
        return;
    }
    const bool wasConnected = std::exchange(m_connected, false);
    m_buffer.clear();
    m_deadline.stop();
    m_retry.start();
    m_socket.abort();
    if (wasConnected) {
        emit disconnected();
    } else {
        emit unavailable();
    }
}

bool CompositorConnection::send(const QByteArray& line)
{
    // The compositor splits commands at newlines and refuses NUL bytes: one
    // call never sends more than one.
    if (!m_connected || line.isEmpty() || line.contains('\n') || line.contains('\r') || line.contains('\0')) {
        return false;
    }
    if (m_socket.bytesToWrite() + line.size() + 1 > maxUnsent || m_socket.write(line + '\n') != line.size() + 1) {
        drop();
        return false;
    }
    return true;
}

void CompositorConnection::read()
{
    m_buffer += m_socket.readAll();
    const bool lines = m_buffer.contains('\n');
    if (m_lines == Lines::Newest) {
        const qsizetype end = m_buffer.lastIndexOf('\n');
        if (end > 0) {
            m_buffer.remove(0, m_buffer.lastIndexOf('\n', end - 1) + 1);
        }
    }
    // What a line causes can drop the connection, which empties the buffer.
    for (;;) {
        const qsizetype end = m_buffer.indexOf('\n');
        if ((end < 0 ? m_buffer.size() : end) > maxLine) {
            drop();
            return;
        }
        if (end < 0) {
            break;
        }
        const QByteArray next = m_buffer.first(end);
        m_buffer.remove(0, end + 1);
        emit line(next);
    }
    if (lines && m_connected) {
        emit caughtUp();
    }
}
