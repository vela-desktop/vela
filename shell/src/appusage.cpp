// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "appusage.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

#include <algorithm>

#include <cmath>
#include <limits>

namespace vela::start {

constexpr qint64 maxFileSize = 1024 * 1024;

bool validAppId(const QString& id)
{
    return !id.isEmpty() && id.size() <= 255
        && std::none_of(id.cbegin(), id.cend(), [](QChar c) { return c.unicode() < 0x20 || c == u'/'; });
}

bool openAppState(QFile& file)
{
    if (!file.open(QIODevice::ReadOnly)) return false;
    if (file.size() <= maxFileSize) return true;
    qWarning("vela-shell: %s is larger than %lld bytes, ignored", qPrintable(file.fileName()),
        static_cast<long long>(maxFileSize));
    return false;
}

bool saveAppState(const QString& path, const QByteArray& text)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly) && file.write(text) == text.size() && file.commit()) return true;
    qWarning("vela-shell: can't write %s: %s", qPrintable(path), qPrintable(file.errorString()));
    return false;
}

} // namespace vela::start

AppUsage::AppUsage(const QString& path, std::function<qint64()> clock, QObject* parent)
    : QObject(parent)
    , m_path(path.isEmpty() ? defaultPath() : path)
    , m_clock(std::move(clock))
{
    m_writeTimer.setSingleShot(true);
    m_writeTimer.setInterval(vela::start::writeDelayMs);
    connect(&m_writeTimer, &QTimer::timeout, this, &AppUsage::flush);
    load();
}

AppUsage::~AppUsage()
{
    flush();
}

QString AppUsage::defaultPath()
{
    QString state = qEnvironmentVariable("XDG_STATE_HOME");
    if (!QDir::isAbsolutePath(state)) {
        state = QDir::homePath() + QStringLiteral("/.local/state");
    }
    return state + QStringLiteral("/vela/app-usage");
}

qint64 AppUsage::now() const
{
    return m_clock ? m_clock() : QDateTime::currentSecsSinceEpoch();
}

void AppUsage::load()
{
    QFile file(m_path);
    if (!vela::start::openAppState(file)) return;
    const qint64 time = now();
    const QList<QByteArray> lines = file.readAll().split('\n');
    for (const QByteArray& line : lines) {
        if (line.isEmpty() || line.startsWith('#')) {
            continue;
        }
        const QList<QByteArray> fields = line.split('\t');
        if (fields.size() != 3) {
            continue;
        }
        bool scoreOk = false;
        bool lastOk = false;
        Use use { fields.at(0).toDouble(&scoreOk), fields.at(1).toLongLong(&lastOk) };
        const QString id = QString::fromUtf8(fields.at(2));
        if (!scoreOk || !lastOk || !std::isfinite(use.score) || use.score <= 0 || use.score > 1e6
            || !vela::start::validAppId(id)) {
            continue;
        }
        use.last = std::min(use.last, time); // a clock that went back
        m_uses.insert(id, use);
        if (score(id) < forgotten) {
            m_uses.remove(id);
        } else if (m_uses.size() == maxApps) {
            break;
        }
    }
}

double AppUsage::score(const QString& desktopId) const
{
    const auto it = m_uses.constFind(desktopId);
    if (it == m_uses.cend()) {
        return 0;
    }
    return it->score * std::exp2(-double(std::max<qint64>(0, now() - it->last)) / halfLife);
}

double AppUsage::rank(const QString& desktopId) const
{
    // score × 2^(−(now − last)/halfLife): its logarithm is log2(score) +
    // last/halfLife − now/halfLife, and the last term is the same for all.
    const auto it = m_uses.constFind(desktopId);
    if (it == m_uses.cend()) {
        return std::numeric_limits<double>::lowest();
    }
    return std::log2(it->score) + double(it->last) / halfLife;
}

void AppUsage::record(const QString& desktopId)
{
    if (!m_enabled || !vela::start::validAppId(desktopId)) {
        return;
    }
    if (!m_uses.contains(desktopId) && m_uses.size() >= maxApps) {
        // Room for it: the app used least goes.
        auto least = m_uses.begin();
        for (auto it = m_uses.begin(); it != m_uses.end(); ++it) {
            if (rank(it.key()) < rank(least.key())) {
                least = it;
            }
        }
        m_uses.erase(least);
    }
    const double before = score(desktopId);
    m_uses[desktopId] = Use { before + 1, now() };
    changedInMemory();
}

void AppUsage::setEnabled(bool enabled)
{
    if (enabled == m_enabled) {
        return;
    }
    m_enabled = enabled;
    if (!enabled) {
        m_uses.clear();
        m_dirty = false;
        m_writeTimer.stop();
        QFile::remove(m_path);
        emit changed();
    }
}

void AppUsage::setClearedAt(qint64 seconds)
{
    if (m_clearSeen && seconds == m_clearedAt) {
        return; // the same request again (another key of the file changed)
    }
    const bool atStart = !m_clearSeen;
    m_clearSeen = true;
    m_clearedAt = seconds;
    const qsizetype before = m_uses.size();
    if (atStart) {
        // The last request, perhaps made while the shell wasn't running:
        // what the file has from before it goes.
        m_uses.removeIf([seconds](const auto& it) { return it.value().last < seconds; });
    } else {
        // Pressed now: everything until now goes, whatever the clock says
        // (turned back, or the same second as a launch).
        m_uses.clear();
    }
    if (m_uses.size() != before) {
        // Asked for in Settings: on disk at once.
        m_dirty = true;
        flush();
        emit changed();
    }
}

void AppUsage::keepOnly(const QSet<QString>& installed)
{
    const qsizetype before = m_uses.size();
    m_uses.removeIf([&installed](const auto& it) { return !installed.contains(it.key()); });
    if (m_uses.size() != before) {
        changedInMemory();
    }
}

void AppUsage::changedInMemory()
{
    m_dirty = true;
    if (!m_writeTimer.isActive()) {
        m_writeTimer.start();
    }
    emit changed();
}

void AppUsage::flush()
{
    m_writeTimer.stop();
    if (!m_dirty || !m_enabled) {
        return;
    }
    m_uses.removeIf([this](const auto& it) { return score(it.key()) < forgotten; });
    if (m_uses.isEmpty()) {
        // Still to do if it couldn't go: the exit's flush tries again.
        m_dirty = QFile::exists(m_path) && !QFile::remove(m_path);
        return;
    }
    QByteArray text = "# How often and how recently each app was started (Vela, Start's search).\n"
                      "# score\tat (seconds since 1970)\tdesktop id\n";
    for (auto it = m_uses.cbegin(); it != m_uses.cend(); ++it) {
        text += QByteArray::number(it->score, 'g', 6) + '\t' + QByteArray::number(it->last) + '\t' + it.key().toUtf8()
            + '\n';
    }
    m_dirty = !vela::start::saveAppState(m_path, text);
}
