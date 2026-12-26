// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "powerpanel.h"
#include "compositorsocket.h"

#include <QJsonDocument>
#include <QJsonObject>

PowerPanel::PowerPanel(QObject* parent)
    : QObject(parent)
{
    m_retry.setSingleShot(true);
    m_retry.setInterval(2000);
    m_timeout.setSingleShot(true);
    m_timeout.setInterval(3000);
    const auto connectShell = [this] { m_socket.connectToServer(compositor::socketPath() + QStringLiteral(".power")); };
    connect(&m_retry, &QTimer::timeout, this, connectShell);
    connect(&m_timeout, &QTimer::timeout, this, &PowerPanel::lost);
    connect(&m_socket, &QLocalSocket::readyRead, this, &PowerPanel::receive);
    connect(&m_socket, &QLocalSocket::disconnected, this, &PowerPanel::lost);
    connect(&m_socket, &QLocalSocket::errorOccurred, this, &PowerPanel::lost);
    m_socket.setReadBufferSize(65536);
    connectShell();
}

void PowerPanel::lost()
{
    if (m_retry.isActive()) return;
    m_retry.start();
    m_timeout.stop();
    m_error |= m_pending;
    m_pending = false;
    m_state.clear();
    m_view.clear();
    m_socket.abort();
    emit changed();
}

void PowerPanel::receive()
{
    while (m_socket.canReadLine()) {
        const auto message = QJsonDocument::fromJson(m_socket.readLine()).object();
        if (message.contains("revision")) {
            m_state = message.toVariantMap();
            if (m_pending) continue;
        } else if (m_pending && message.value("id").toInteger() == m_id) {
            m_timeout.stop();
            m_pending = false;
            m_error = !message.value("ok").toBool();
        } else {
            continue;
        }
        m_view = m_state;
        emit changed();
    }
    if (m_socket.bytesAvailable() >= m_socket.readBufferSize()) lost();
}

void PowerPanel::setValue(const QString& key, int value)
{
    if (m_pending || !m_state.value(QStringLiteral("valid")).toBool()) return;
    const QJsonObject edit { { "key", key }, { "value", value }, { "id", ++m_id },
        { "revision", m_state.value(QStringLiteral("revision")).toString() } };
    m_pending = true;
    m_error = false;
    m_view.insert(key, value);
    m_timeout.start();
    emit changed();
    const auto line = QJsonDocument(edit).toJson(QJsonDocument::Compact) + '\n';
    if (m_socket.write(line) != line.size()) lost();
}
