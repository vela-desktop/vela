// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "updatescope.h"

#include <QCryptographicHash>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusServiceWatcher>

#include <fcntl.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
constexpr auto service = QLatin1StringView("org.freedesktop.systemd1");
constexpr auto path = QLatin1StringView("/org/freedesktop/systemd1");
constexpr auto interface = QLatin1StringView("org.freedesktop.systemd1.Manager");

QDBusMessage call(const QString& method)
{
    auto message = QDBusMessage::createMethodCall(service, path, interface, method);
    message.setAutoStartService(false);
    return message;
}
}

UpdateScope::UpdateScope(QObject* parent)
    : QObject(parent)
{
    // Match packaging/vela-update-supervisor. The user manager can serve
    // several simultaneous graphical sessions.
    const QByteArray display = qgetenv("WAYLAND_DISPLAY");
    const auto key = QCryptographicHash::hash(display, QCryptographicHash::Sha256).toHex().left(32);
    m_prefix = QStringLiteral("vela-update-") + QString::fromLatin1(key) + u'-';
    m_retry.setSingleShot(true);
    connect(&m_retry, &QTimer::timeout, this, &UpdateScope::refresh);
    connect(&m_events, &QSocketNotifier::activated, this, [this] {
        char buffer[4096];
        if (::read(m_events.socket(), buffer, sizeof(buffer)) > 0) reconcile();
    });
    auto bus = QDBusConnection::sessionBus();
    auto* watcher = new QDBusServiceWatcher(service, bus, QDBusServiceWatcher::WatchForOwnerChange, this);
    connect(watcher, &QDBusServiceWatcher::serviceOwnerChanged, this, [this] {
        ++m_owner;
        m_subscribed = false;
        reconcile();
    });
    for (const auto& signal : { QStringLiteral("UnitNew"), QStringLiteral("UnitRemoved") }) {
        bus.connect(service, path, interface, signal, this, SLOT(unitChanged(QString)));
    }
    refresh();
}

UpdateScope::~UpdateScope()
{
    if (m_events.isValid()) {
        m_events.setEnabled(false);
        ::close(m_events.socket());
    }
}

bool UpdateScope::checkWorkers(bool& live)
{
    // The subreaper outlives the observer even if StartTransientUnit
    // failed. Watch before reading so its last close cannot be missed.
    const auto runtime = qgetenv("XDG_RUNTIME_DIR");
    if (runtime.isEmpty()) return false;
    const auto file = runtime + "/" + m_prefix.toLatin1().chopped(1) + ".lock";
    if (!m_events.isValid()) {
        const int events = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (events < 0) return false;
        m_events.setSocket(events);
        m_events.setEnabled(true);
    }
    const int fd = ::open(file.constData(), O_CREAT | O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
    if (fd < 0) return false;
    struct stat status { };
    struct flock probe { };
    probe.l_type = F_WRLCK;
    probe.l_whence = SEEK_SET;
    constexpr auto mask = IN_ATTRIB | IN_CLOSE_WRITE | IN_MOVE_SELF | IN_DELETE_SELF;
    const bool ok = ::fstat(fd, &status) == 0 && S_ISREG(status.st_mode) && status.st_uid == ::getuid()
        && status.st_nlink == 1 && ::inotify_add_watch(m_events.socket(), file.constData(), mask) >= 0
        && ::fcntl(fd, F_GETLK, &probe) == 0;
    ::close(fd);
    live = probe.l_type != F_UNLCK;
    return ok;
}

void UpdateScope::setBlocked(bool blocked)
{
    if (m_blocked != blocked) {
        m_blocked = blocked;
        emit blockedChanged();
    }
}

void UpdateScope::unitChanged(const QString& name)
{
    if (name.startsWith(m_prefix) && name.endsWith(QLatin1String(".scope"))) {
        reconcile();
    }
}

void UpdateScope::subscribe()
{
    auto* pending = new QDBusPendingCallWatcher(
        QDBusConnection::sessionBus().asyncCall(call(QStringLiteral("Subscribe")), 1000), this);
    connect(pending, &QDBusPendingCallWatcher::finished, this, [this, pending, owner = m_owner] {
        pending->deleteLater();
        const auto reply = pending->reply();
        m_pending = false;
        m_again = false;
        if (owner == m_owner && reply.type() != QDBusMessage::ReplyMessage
            && reply.errorName() != QLatin1String("org.freedesktop.systemd1.AlreadySubscribed")) {
            failed();
            return;
        }
        m_subscribed = owner == m_owner;
        refresh();
    });
}

void UpdateScope::failed()
{
    m_unavailable = true;
    setBlocked(true);
    if (m_attempt < 3) {
        m_retry.start(1000 << m_attempt++);
    } else {
        emit retriesExhausted();
    }
    emit refreshed(true);
}

void UpdateScope::reconcile()
{
    m_attempt = 0;
    setBlocked(true);
    refresh();
}

void UpdateScope::refresh()
{
    if (m_pending) {
        m_again = true;
        return;
    }
    m_pending = true;
    m_retry.stop();
    if (!m_subscribed) {
        subscribe();
        return;
    }
    auto query = call(QStringLiteral("ListUnitsByPatterns"));
    query << QStringList() << QStringList { m_prefix + QStringLiteral("*.scope") };
    auto* pending = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(query, 1000), this);
    connect(pending, &QDBusPendingCallWatcher::finished, this, [this, pending] {
        pending->deleteLater();
        m_pending = false;
        if (m_again) {
            m_again = false;
            refresh();
            return;
        }
        // Scope units are transient and collected on failure too. Until
        // removal even a deactivating scope can have remaining children.
        const auto reply = pending->reply();
        if (reply.type() != QDBusMessage::ReplyMessage || reply.signature() != QLatin1String("a(ssssssouso)")) {
            failed();
            return;
        }
        bool worker = false;
        if (!checkWorkers(worker)) {
            failed();
            return;
        }
        m_attempt = 0;
        m_unavailable = false;
        const auto units = reply.arguments().constFirst().value<QDBusArgument>();
        units.beginArray();
        const bool blocked = worker || !units.atEnd();
        units.endArray();
        setBlocked(blocked);
        emit refreshed(blocked);
    });
}
