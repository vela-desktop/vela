// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "crashnotices.h"

#include "notifications.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <utility>

namespace {

constexpr qsizetype maxRecord = 1024; // VELA_INCIDENT_MAX (compositor/src/incident.h)
constexpr qint64 staleSeconds = 24 * 60 * 60;

QDateTime isoTime(const QString& text)
{
    // What incident.c writes, and vela-session's "%z" (+0100) for the log.
    static const QRegularExpression format(
        QStringLiteral("^\\d{4}-\\d\\d-\\d\\dT\\d\\d:\\d\\d:\\d\\d[+-]\\d\\d:?\\d\\d$"));
    if (!format.match(text).hasMatch()) {
        return {};
    }
    QString iso = text;
    if (iso.at(iso.size() - 3) != u':') {
        iso.insert(iso.size() - 2, u':');
    }
    return QDateTime::fromString(iso, Qt::ISODate);
}

QString bootId(QString text)
{
    text = text.trimmed().remove(u'-').toLower();
    static const QRegularExpression hex(QStringLiteral("^[0-9a-f]{32}$"));
    return hex.match(text).hasMatch() ? text : QString();
}

// The record's bytes, through a descriptor that is this user's private
// regular file and not a symlink; empty otherwise.
QByteArray readPrivate(const QByteArray& path)
{
    const int fd = ::open(path.constData(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        return {};
    }
    QByteArray text;
    struct stat info { };
    if (::fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && info.st_uid == ::geteuid() && (info.st_mode & 077) == 0
        && info.st_size <= maxRecord) {
        text.resize(maxRecord);
        const ssize_t n = ::read(fd, text.data(), size_t(maxRecord));
        text.resize(n > 0 ? qsizetype(n) : 0);
    }
    ::close(fd);
    return text;
}

} // namespace

CrashNotices::CrashNotices(NotificationServer* notifications, QString record,
    std::function<bool(const QStringList&)> openReport, QString log, QString boot, QObject* parent)
    : QObject(parent)
    , m_notifications(notifications)
    , m_record(std::move(record))
    , m_openReport(std::move(openReport))
    , m_log(std::move(log))
    , m_boot(bootId(boot))
{
    connect(m_notifications, &NotificationServer::ActionInvoked, this, &CrashNotices::onAction);
    connect(m_notifications, &NotificationServer::NotificationClosed, this, &CrashNotices::onNotificationClosed);
}

QString CrashNotices::sessionRecord()
{
    const QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
    const QString display = qEnvironmentVariable("WAYLAND_DISPLAY");
    if (!QDir::isAbsolutePath(runtime) || display.isEmpty() || display.contains(u'/') || display == u"."
        || display == u"..") {
        return {};
    }
    return runtime + QStringLiteral("/vela-incident-") + display;
}

QString CrashNotices::sessionLog()
{
    QString state = qEnvironmentVariable("XDG_STATE_HOME");
    if (!QDir::isAbsolutePath(state)) {
        state = QDir::homePath() + QStringLiteral("/.local/state");
    }
    return state + QStringLiteral("/vela/vela.log");
}

QString CrashNotices::currentBoot()
{
    QFile file(QStringLiteral("/proc/sys/kernel/random/boot_id"));
    return file.open(QIODevice::ReadOnly) ? bootId(QString::fromLatin1(file.read(64))) : QString();
}

std::optional<CrashNotices::Incident> CrashNotices::parse(const QByteArray& text)
{
    if (text.size() > maxRecord || !text.startsWith("vela-incident 1\n")) {
        return std::nullopt;
    }
    QHash<QString, QString> fields;
    const QList<QByteArray> lines = text.mid(16).split('\n');
    for (const QByteArray& line : lines) {
        const qsizetype equals = line.indexOf('=');
        if (equals > 0) {
            fields.insert(QString::fromLatin1(line.first(equals)), QString::fromLatin1(line.mid(equals + 1)));
        }
    }
    Incident incident;
    incident.id = fields.value(QStringLiteral("id"));
    incident.component = fields.value(QStringLiteral("component"));
    incident.reason = fields.value(QStringLiteral("reason"));
    incident.time = fields.value(QStringLiteral("time"));
    incident.first = fields.value(QStringLiteral("first"));
    incident.boot = fields.value(QStringLiteral("boot"));
    // Absent from a record without a supervisor's PID: no log is attached.
    incident.session = fields.value(QStringLiteral("session")).toLongLong();
    bool counted = false;
    incident.count = fields.value(QStringLiteral("count")).toInt(&counted);

    static const QRegularExpression id(QStringLiteral("^[0-9a-f]{32}$"));
    static const QRegularExpression reason(QStringLiteral("^[\\x20-\\x7e]{0,80}$"));
    if (!id.match(incident.id).hasMatch() || (incident.component != u"compositor" && incident.component != u"shell")
        || !reason.match(incident.reason).hasMatch() || !isoTime(incident.time).isValid()
        || !isoTime(incident.first).isValid() || !counted || incident.count < 1 || incident.count > 999
        || (incident.boot != u"unknown" && !id.match(incident.boot).hasMatch()) || incident.session < 0) {
        return std::nullopt;
    }
    return incident;
}

QStringList CrashNotices::reportArguments(const Incident& incident, const QString& log)
{
    // For the maintainer, so in English like the rest of the report
    // (docs/reporting.md §1); the user can change it.
    QString title = incident.component == u"compositor" ? QStringLiteral("Vela's compositor stopped unexpectedly")
                                                        : QStringLiteral("Vela's shell stopped unexpectedly");
    QStringList details;
    if (!incident.reason.isEmpty()) {
        details.append(incident.reason);
    }
    if (incident.count > 1) {
        details.append(QStringLiteral("%1 times").arg(incident.count));
    }
    if (!details.isEmpty()) {
        title += QStringLiteral(" (") + details.join(QStringLiteral(", ")) + u')';
    }
    // The first failure not told yet: what followed may only be its echo.
    // Recovered: the session that failed is this one, still running.
    QStringList arguments { QStringLiteral("--gui"), QStringLiteral("--incident-time"), incident.first,
        QStringLiteral("--category"), QStringLiteral("Crash"), QStringLiteral("--title"), title,
        QStringLiteral("--still-running") };
    // Without a verified log the reporter must not preselect the newest one:
    // it may be another session's.
    if (log.isEmpty()) {
        arguments << QStringLiteral("--no-log");
    } else {
        arguments << QStringLiteral("--log") << log;
    }
    return arguments;
}

QString CrashNotices::verifiedLog(const QString& log, const Incident& incident)
{
    const QFileInfo info(log);
    if (log.isEmpty() || !info.isFile() || info.isSymLink() || incident.boot == u"unknown" || incident.session <= 0) {
        return {};
    }
    QFile file(log);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    // vela-session.in's first line. Its pid is the supervisor's, written in
    // the record: a nested or direct launch shares XDG_STATE_HOME with
    // another session's log, never its PID.
    static const QRegularExpression header(
        QStringLiteral("^vela-session: started_at=(\\S+) boot_id=([0-9a-fA-F-]{36}) pid=([1-9][0-9]{0,9})$"));
    const QRegularExpressionMatch match = header.match(QString::fromLatin1(file.readLine(256)).trimmed());
    if (!match.hasMatch()) {
        return {};
    }
    const QDateTime started = isoTime(match.captured(1));
    if (!started.isValid() || bootId(match.captured(2)) != incident.boot || started > isoTime(incident.first)
        || match.captured(3).toLongLong() != incident.session) {
        return {};
    }
    return info.absoluteFilePath();
}

void CrashNotices::setUnlocked(bool unlocked)
{
    m_unlocked = unlocked;
    take();
}

void CrashNotices::take()
{
    if (m_checked || !m_unlocked || m_record.isEmpty()) {
        return;
    }
    m_checked = true;
    const QByteArray path = QFile::encodeName(m_record);
    const QByteArray taken = path + ".taken";
    // A shell that died while telling it: never told again.
    ::unlink(taken.constData());
    if (::rename(path.constData(), taken.constData()) != 0) {
        return; // nothing to tell
    }
    m_incident = parse(readPrivate(taken));
    if (m_incident) {
        const QDateTime when = isoTime(m_incident->time);
        const bool otherBoot = !m_boot.isEmpty() && m_incident->boot != u"unknown" && m_incident->boot != m_boot;
        if (otherBoot || when.secsTo(QDateTime::currentDateTime()) > staleSeconds) {
            m_incident.reset();
        }
    }
    if (!m_incident) {
        ::unlink(taken.constData());
        return;
    }

    QString body = m_incident->component == u"compositor"
        ? tr("The display server stopped and was restarted. Apps that couldn't reconnect were closed.")
        : tr("The taskbar and desktop stopped and were restarted.");
    if (m_incident->count > 1) {
        body += u' ' + tr("It happened %n times.", nullptr, m_incident->count);
    }
    QStringList actions;
    if (m_openReport) {
        body += u' ' + tr("You can help improve Vela by creating a diagnostic report.");
        actions = { QStringLiteral("report"), tr("Create report") };
    } else {
        body += u' ' + tr("You can help improve Vela by reporting it at github.com/vela-desktop/vela/issues.");
    }
    m_notification = m_notifications->Notify(QStringLiteral("Vela"), 0, QStringLiteral("tools-report-bug"),
        tr("Vela recovered from an error"), body, actions, {}, -1);
    ::unlink(taken.constData()); // told
}

void CrashNotices::onAction(uint id, const QString& action)
{
    if (id == 0 || id != m_notification) {
        return;
    }
    m_notification = 0;
    if (action != QLatin1String("report") || !m_incident || !m_openReport) {
        return;
    }
    // The click opens the guided reporter; collecting is still the user's
    // choice there.
    if (!m_openReport(reportArguments(*m_incident, verifiedLog(m_log, *m_incident)))) {
        reportFailed();
    }
}

void CrashNotices::reportFailed()
{
    m_notifications->Notify(QStringLiteral("Vela"), 0, QStringLiteral("tools-report-bug"),
        tr("Couldn't open Vela Report"), tr("Run vela-report in a terminal to create the report."), {}, {}, 8000);
}

void CrashNotices::onNotificationClosed(uint id, uint)
{
    if (id != 0 && id == m_notification) {
        m_notification = 0;
    }
}

#include "moc_crashnotices.cpp"
