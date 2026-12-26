// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "knownapps.h"

#include "appusage.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

#include <algorithm>

namespace {

constexpr qint64 maxFileSize = 1024 * 1024;

bool validId(const QString& id)
{
    return !id.isEmpty() && id.size() <= 255
        && std::none_of(id.cbegin(), id.cend(), [](QChar c) { return c.unicode() < 0x20 || c == u'/'; });
}

} // namespace

KnownApps::KnownApps(const QString& path, QObject* parent)
    : QObject(parent)
    , m_path(path.isEmpty() ? defaultPath() : path)
{
    m_writeTimer.setSingleShot(true);
    m_writeTimer.setInterval(10000);
    connect(&m_writeTimer, &QTimer::timeout, this, &KnownApps::flush);
    load();
}

KnownApps::~KnownApps()
{
    flush();
}

QString KnownApps::defaultPath()
{
    return QFileInfo(AppUsage::defaultPath()).absolutePath() + QStringLiteral("/known-apps");
}

void KnownApps::load()
{
    QFile file(m_path);
    if (!file.open(QIODevice::ReadOnly)) {
        return; // the first time
    }
    m_firstRun = false;
    if (file.size() > maxFileSize) {
        qWarning("vela-shell: %s is larger than %lld bytes, ignored", qPrintable(m_path),
            static_cast<long long>(maxFileSize));
        m_firstRun = true; // as if it weren't there: nothing marked new
        return;
    }
    const QList<QByteArray> lines = file.readAll().split('\n');
    for (const QByteArray& line : lines) {
        if (line.isEmpty() || line.startsWith('#')) {
            continue;
        }
        const QList<QByteArray> fields = line.split('\t');
        const QString id = QString::fromUtf8(fields.at(0));
        int seen = -1;
        if (fields.size() == 2) {
            bool ok = false;
            seen = fields.at(1).toInt(&ok);
            if (!ok || seen < 0 || seen >= opensWhileNew) {
                seen = -1;
            }
        }
        if (fields.size() > 2 || !validId(id)) {
            continue;
        }
        m_known.insert(id, seen);
        if (m_known.size() == maxApps) {
            break;
        }
    }
}

void KnownApps::update(const QSet<QString>& installed)
{
    if (installed.isEmpty()) {
        return;
    }
    bool changed = false;
    for (const QString& id : installed) {
        if (!m_known.contains(id) && m_known.size() < maxApps && validId(id)) {
            m_known.insert(id, m_firstRun ? -1 : 0);
            changed = true;
        }
    }
    const qsizetype before = m_known.size();
    m_known.removeIf([&installed](const auto& it) { return !installed.contains(it.key()); });
    changed |= m_known.size() != before;
    // The first catalogue is written at once: the next start compares with it.
    const bool first = m_firstRun;
    m_firstRun = false;
    if (changed || first) {
        changedInMemory();
        if (first) {
            flush();
        }
    }
}

void KnownApps::startOpened()
{
    bool changed = false;
    for (auto it = m_known.begin(); it != m_known.end(); ++it) {
        if (it.value() >= 0) {
            it.value() = it.value() + 1 >= opensWhileNew ? -1 : it.value() + 1;
            changed = true;
        }
    }
    if (changed) {
        changedInMemory();
    }
}

void KnownApps::launched(const QString& desktopId)
{
    const auto it = m_known.find(desktopId);
    if (it != m_known.end() && it.value() >= 0) {
        it.value() = -1;
        changedInMemory();
    }
}

void KnownApps::changedInMemory()
{
    m_dirty = true;
    if (!m_writeTimer.isActive()) {
        m_writeTimer.start();
    }
    emit changed();
}

void KnownApps::flush()
{
    m_writeTimer.stop();
    if (!m_dirty) {
        return;
    }
    QByteArray text = "# The apps Vela's Start menu has seen; a number: how many times Start was\n"
                      "# opened since the app appeared, while it is labelled New.\n";
    QStringList ids = m_known.keys();
    ids.sort(); // the same file for the same apps
    for (const QString& id : std::as_const(ids)) {
        const int seen = m_known.value(id);
        text += id.toUtf8();
        if (seen >= 0) {
            text += '\t' + QByteArray::number(seen);
        }
        text += '\n';
    }
    QDir().mkpath(QFileInfo(m_path).absolutePath());
    QSaveFile file(m_path);
    // Still to do if it fails: the exit's flush tries again.
    m_dirty = !file.open(QIODevice::WriteOnly) || file.write(text) != text.size() || !file.commit();
    if (m_dirty) {
        qWarning("vela-shell: can't write %s: %s", qPrintable(m_path), qPrintable(file.errorString()));
    }
}
