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
    m_timeout.setSingleShot(true);
    m_timeout.setInterval(3000);
    // The shell says its state first: one that accepts and never does, or
    // never answers an edit, is as good as gone.
    connect(&m_timeout, &QTimer::timeout, &m_shell, &CompositorConnection::drop);
    connect(&m_shell, &CompositorConnection::connected, &m_timeout, qOverload<>(&QTimer::start));
    connect(&m_shell, &CompositorConnection::line, this, &PowerPanel::receive);
    connect(&m_shell, &CompositorConnection::disconnected, this, &PowerPanel::away);
    connect(&m_shell, &CompositorConnection::unavailable, this, &PowerPanel::away);
    m_shell.open(compositor::socketPath() + QStringLiteral(".power"));
}

void PowerPanel::away()
{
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
    emit changed();
}

// The shell's values with the edits it hasn't confirmed on top.
void PowerPanel::show()
{
    m_view = m_state;
    for (const auto& [key, value] : std::as_const(m_edits)) m_view.insert(key, value);
    emit changed();
}

void PowerPanel::receive(const QByteArray& line)
{
    const auto message = QJsonDocument::fromJson(line).object();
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
        if (!m_edits.isEmpty() && !send()) return;
    } else {
        return;
    }
    show();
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
    if (m_pending || send()) show();
}

void PowerPanel::clearError()
{
    if (!m_error) return;
    m_error = false;
    emit changed();
}

// False if the connection is lost: away() has cleaned up.
bool PowerPanel::send()
{
    const auto& [key, value] = m_edits.constFirst();
    const QJsonObject edit { { "key", key }, { "value", value }, { "id", ++m_id },
        { "revision", m_state.value(QStringLiteral("revision")).toString() } };
    m_pending = true;
    m_timeout.start();
    return m_shell.send(QJsonDocument(edit).toJson(QJsonDocument::Compact));
}

#include "moc_powerpanel.cpp"
