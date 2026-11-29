// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// After Vela recovered from an unexpected failure, a notification offers to
// create a report (docs/post-crash-notification.md).
//
// The supervisor (a compositor crash) or the compositor (a shell crash)
// leaves one record per session before restarting it, in the private
// $XDG_RUNTIME_DIR: vela-incident-<WAYLAND_DISPLAY> (compositor/src/incident.h).
// The shell that starts next takes it once the session is unlocked: renamed
// to "<record>.taken", told, then deleted. A ".taken" already there is a
// shell that died while telling it: dropped, never told again, so a record
// can't make the shell fail over and over. A record from another boot, from
// more than a day ago or not one Vela writes is dropped too.
//
// "Create report" opens Vela Report, guided as always (nothing is collected
// before the user chooses), with the incident's time and the session's log
// when that log is certainly the one of the failure. Dismissing does
// nothing. Do not disturb keeps it in the notification center like any other.

#include <QByteArray>
#include <QDateTime>
#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

class NotificationServer;

class CrashNotices : public QObject {
    Q_OBJECT

public:
    struct Incident {
        QString id;
        QString component; // "compositor" or "shell"
        QString reason; // "signal Segmentation fault", "code 1", "GPU device lost"
        QString time; // the latest failure, ISO 8601 with its offset
        QString first; // the first one not told yet
        int count = 1;
        QString boot; // 32 hex digits, or "unknown"
        qint64 session = 0; // vela-session's PID (the supervisor's), 0 without one
    };

    // `record`: the session's record; `openReport` starts vela-report with
    // these arguments (false if it couldn't, or reportFailed() later), empty
    // when it isn't installed;
    // `log`: the session's log ($XDG_STATE_HOME/vela/vela.log); `boot`: this
    // boot's ID.
    CrashNotices(NotificationServer* notifications, QString record, std::function<bool(const QStringList&)> openReport,
        QString log, QString boot, QObject* parent = nullptr);

    // This session's record, from XDG_RUNTIME_DIR and WAYLAND_DISPLAY; empty
    // if they can't name one.
    static QString sessionRecord();
    static QString sessionLog();
    static QString currentBoot();

    // A record as Vela writes it, or nothing.
    static std::optional<Incident> parse(const QByteArray& text);
    // What vela-report is started with for `incident`; `log` only if not empty.
    static QStringList reportArguments(const Incident& incident, const QString& log);
    // `log` when its session is the incident's (vela-session's first line:
    // the supervisor's PID) and started in its boot before the failure, else
    // empty: never a guess.
    static QString verifiedLog(const QString& log, const Incident& incident);

    // Told only once the compositor says the session is unlocked.
    void setUnlocked(bool unlocked);

    // The notification, 0 if none (the tests').
    uint notification() const { return m_notification; }

public Q_SLOTS:
    // Vela Report couldn't open its window: said in a notification.
    void reportFailed();

private Q_SLOTS:
    void onAction(uint id, const QString& action);
    void onNotificationClosed(uint id, uint reason);

private:
    void take();

    NotificationServer* m_notifications;
    QString m_record;
    std::function<bool(const QStringList&)> m_openReport;
    QString m_log;
    QString m_boot;
    bool m_unlocked = false;
    bool m_checked = false; // a shell takes its record once
    uint m_notification = 0;
    std::optional<Incident> m_incident;
};
