// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "orbitrelay.h"

#include <chrono>

OrbitRelay::OrbitRelay(QObject* parent)
    : QObject(parent)
{
    m_expiry.setInterval(std::chrono::minutes(5));
    m_expiry.setSingleShot(true);
    connect(&m_expiry, &QTimer::timeout, this, &OrbitRelay::clear);
}

void OrbitRelay::setEnabled(bool enabled)
{
    if (m_enabled == enabled) return;
    m_enabled = enabled;
    if (!enabled && holding()) {
        clear();
    } else {
        emit changed();
    }
}

bool OrbitRelay::holdFiles(const QList<QUrl>& urls)
{
    if (!available() || urls.isEmpty() || urls.size() > 16) return false;
    QStringList items;
    for (const QUrl& url : urls) {
        if (!url.isValid() || !url.isLocalFile() || !url.authority().isEmpty() || url.hasQuery() || url.hasFragment()
            || !url.path().startsWith(u'/') || url.path().contains(QChar::Null) || url.path().size() > 4096) {
            return false;
        }
        items.append(url.toString(QUrl::FullyEncoded));
    }
    m_fileCount = items.size();
    m_fileName = urls.first().fileName();
    hold(QStringLiteral("text/uri-list"), items.join(QStringLiteral("\r\n")));
    return true;
}

bool OrbitRelay::holdText(const QString& text)
{
    if (!available() || text.isEmpty() || text.size() > 32768 || text.contains(QChar::Null)) return false;
    hold(QStringLiteral("text/plain"), text);
    return true;
}

void OrbitRelay::hold(const QString& format, const QString& value)
{
    m_data.insert(format, value);
    if (m_originProvider) m_origin = m_originProvider();
    ++m_generation;
    m_expiry.start();
    emit changed();
}

void OrbitRelay::remove(uint generation)
{
    if (generation == m_generation) clear();
}

void OrbitRelay::clear()
{
    if (!holding()) return;
    m_expiry.stop();
    m_data.clear();
    m_fileName.clear();
    m_origin.clear();
    m_fileCount = 0;
    emit changed();
}
