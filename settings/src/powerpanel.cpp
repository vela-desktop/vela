// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "powerpanel.h"
#include "compositorsocket.h"

#include <QJsonDocument>
#include <QJsonObject>

#include <utility>

PowerPanel::PowerPanel(QObject* parent)
    : QObject(parent)
{
    m_retry.setSingleShot(true);
    m_retry.setInterval(2000);
    m_timeout.setSingleShot(true);
    m_timeout.setInterval(3000);
    // The timeout also covers a shell that accepts and never says its state.
    const auto connectShell = [this] {
        m_timeout.start();
        m_socket.connectToServer(compositor::socketPath() + QStringLiteral(".power"));
    };
    connect(&m_retry, &QTimer::timeout, this, connectShell);
    connect(&m_timeout, &QTimer::timeout, this, &PowerPanel::disconnected);
    connect(&m_socket, &QLocalSocket::readyRead, this, &PowerPanel::receive);
    connect(&m_socket, &QLocalSocket::disconnected, this, &PowerPanel::disconnected);
    connect(&m_socket, &QLocalSocket::errorOccurred, this, &PowerPanel::disconnected);
    m_socket.setReadBufferSize(65536);
    connectShell();
}

void PowerPanel::disconnected()
{
    if (m_retry.isActive()) return;
    m_retry.start();
    m_timeout.stop();
    m_error |= m_pending;
    m_pending = false;
    m_lost = true;
    m_edits.clear();
    // The last values stay on show: "Never" in their place would be false.
    if (!m_state.isEmpty()) m_view = m_state;
    m_state.clear();
    m_view.remove(QStringLiteral("revision"));
    m_view.insert(QStringLiteral("valid"), false);
    m_view.insert(QStringLiteral("online"), false);
    m_socket.abort();
    emit changed();
}

// The shell's values with the edits it hasn't confirmed on top.
void PowerPanel::show()
{
    m_view = m_state;
    for (const auto& [key, value] : std::as_const(m_edits)) m_view.insert(key, value);
    emit changed();
}

void PowerPanel::receive()
{
    while (m_socket.canReadLine()) {
        const auto message = QJsonDocument::fromJson(m_socket.readLine()).object();
        if (message.contains("revision")) {
            const auto revision = QStringLiteral("revision");
            // A newer policy than the one the edit failed on; the first after
            // a reconnection is the news of the failure itself.
            if (!m_pending && !m_state.isEmpty() && m_state.value(revision) != message.value(revision).toVariant())
                m_error = false;
            m_state = message.toVariantMap();
            m_lost = false;
            if (!m_pending) m_timeout.stop();
        } else if (m_pending && message.value("id").toInteger() == m_id) {
            m_timeout.stop();
            m_pending = false;
            m_error = !message.value("ok").toBool();
            if (m_error)
                m_edits.clear(); // made on top of the refused one
            else
                m_edits.removeFirst();
            if (!m_edits.isEmpty()) send();
            // Refused by a lost connection.
            if (m_retry.isActive()) return;
        } else {
            continue;
        }
        show();
    }
    if (m_socket.bytesAvailable() >= m_socket.readBufferSize()) disconnected();
}

void PowerPanel::setValue(const QString& key, int value)
{
    if (!m_state.value(QStringLiteral("valid")).toBool()) return;
    // The last choice wins over the same one still waiting.
    for (qsizetype i = m_edits.size() - 1; i >= (m_pending ? 1 : 0); --i) {
        if (m_edits.at(i).first == key) m_edits.removeAt(i);
    }
    m_edits.append({ key, value });
    m_error = false;
    if (!m_pending) send();
    if (!m_retry.isActive()) show();
}

void PowerPanel::clearError()
{
    if (!m_error) return;
    m_error = false;
    emit changed();
}

void PowerPanel::send()
{
    const auto& [key, value] = m_edits.constFirst();
    const QJsonObject edit { { "key", key }, { "value", value }, { "id", ++m_id },
        { "revision", m_state.value(QStringLiteral("revision")).toString() } };
    m_pending = true;
    m_timeout.start();
    const auto line = QJsonDocument(edit).toJson(QJsonDocument::Compact) + '\n';
    if (m_socket.write(line) != line.size()) disconnected();
}
