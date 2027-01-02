// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTimer>

#include <functional>

class QFile;

namespace vela::start {

// Both Start catalogues use bounded records and retry failed writes at exit.
inline constexpr int writeDelayMs = 10000;
bool validAppId(const QString& id);
bool openAppState(QFile& file);
bool saveAppState(const QString& path, const QByteArray& text);

} // namespace vela::start

// How often and how recently each app was started from the shell, for
// Start's search (docs/start-menu.md §4.2). Each launch adds 1 to an app's
// score, and the score halves every 14 days. It is read once, when the
// shell starts; launches change it in memory, and it is written at most
// once every 10 seconds after one, and when the shell exits: never while
// the user types.
//
// The file, $XDG_STATE_HOME/vela/app-usage, has one line per app: the score
// when it was last brought up to date, that time (seconds since the epoch)
// and the desktop id, separated by tabs.
class AppUsage : public QObject {
    Q_OBJECT

public:
    static constexpr qint64 halfLife = 14 * 24 * 3600;
    static constexpr double forgotten = 0.05; // a score below it is dropped
    static constexpr int maxApps = 4096; // what a damaged or hostile file can make us keep

    // The file at `path` (the default path if empty), read now. `clock`, for
    // tests, gives the time in seconds since the epoch; the default is the
    // system clock.
    explicit AppUsage(const QString& path = {}, std::function<qint64()> clock = {}, QObject* parent = nullptr);
    ~AppUsage() override;

    static QString defaultPath();

    // Turned off: what is known is forgotten, the file removed, and launches
    // aren't recorded until it's turned on again.
    bool enabled() const { return m_enabled; }
    void setEnabled(bool enabled);

    // "Clear" in Settings writes the time it was pressed. The first value
    // (the shell starting) forgets the launches before that time; any other
    // value after it is a new press, which forgets every launch until now.
    void setClearedAt(qint64 seconds);

    void record(const QString& desktopId);

    // The score now; 0 for an app never started.
    double score(const QString& desktopId) const;

    // A key to order apps by score that doesn't depend on the time it is
    // computed (each score halves at the same rate): higher is used more.
    // Lower than any other for an app never started.
    double rank(const QString& desktopId) const;

    // Forgets the apps no longer installed.
    void keepOnly(const QSet<QString>& installed);

    // Writes now what changed since the last write, if anything.
    void flush();

    bool writePending() const { return m_writeTimer.isActive(); }
    QString path() const { return m_path; }

signals:
    void changed();

private:
    struct Use {
        double score = 0; // at `last`
        qint64 last = 0;
    };

    void load();
    void changedInMemory();
    qint64 now() const;

    QString m_path;
    std::function<qint64()> m_clock;
    QHash<QString, Use> m_uses;
    QTimer m_writeTimer;
    qint64 m_clearedAt = 0;
    bool m_clearSeen = false; // setClearedAt was called
    bool m_enabled = true;
    bool m_dirty = false;
};
