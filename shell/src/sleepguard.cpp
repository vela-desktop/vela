// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "sleepguard.h"

#include "compositorsocket.h"

#include <QCoreApplication>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusVariant>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>

namespace {

constexpr QLatin1StringView service("org.freedesktop.login1");
constexpr QLatin1StringView path("/org/freedesktop/login1");
constexpr QLatin1StringView manager("org.freedesktop.login1.Manager");

// logind's default InhibitDelayMaxSec.
constexpr int defaultLimitMs = 5000;
// Let go a little before logind would, so that it is us who decides.
constexpr int marginMs = 250;

bool allowed(const QString& answer)
{
    return answer == QLatin1String("yes") || answer == QLatin1String("challenge");
}

} // namespace

SleepGuard::SleepGuard(
    const QDBusConnection& bus, std::function<void()> lock, const QString& socketPath, QObject* parent)
    : QObject(parent)
    , m_bus(bus)
    , m_lock(std::move(lock))
    , m_socketPath(socketPath.isEmpty() ? compositor::socketPath() : socketPath)
{
    m_limit.setSingleShot(true);
    m_limit.setInterval(defaultLimitMs - marginMs);
    connect(&m_limit, &QTimer::timeout, this, [this] { releaseDelay(false); });
    m_retry.setSingleShot(true);
    m_retry.setInterval(1000);
    connect(&m_retry, &QTimer::timeout, this, &SleepGuard::connectToCompositor);
    connect(&m_socket, &QLocalSocket::connected, this, [this] {
        m_awaitingState = false; // a new connection's first line is the state now
        m_socket.write("watch lock\n");
    });
    connect(&m_socket, &QLocalSocket::readyRead, this, &SleepGuard::readLockState);
    connect(&m_socket, &QLocalSocket::disconnected, this, [this] {
        m_buffer.clear();
        m_hidden = false; // nothing it said holds any more
        setUnlocked(false);
        m_awaitingState = false;
        m_retry.start();
    });
    connect(&m_socket, &QLocalSocket::errorOccurred, this, [this] { m_retry.start(); });
}

SleepGuard::~SleepGuard()
{
    disconnect(&m_socket, nullptr, this, nullptr);
}

void SleepGuard::start()
{
    m_bus.connect(service, path, manager, QStringLiteral("PrepareForSleep"), this, SLOT(onPrepareForSleep(bool)));
    connectToCompositor();
    takeDelay();
    refresh();
    // How long logind waits for us, asked once.
    QDBusMessage get = QDBusMessage::createMethodCall(
        service, path, QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("Get"));
    get << manager << QStringLiteral("InhibitDelayMaxUSec");
    auto* watcher = new QDBusPendingCallWatcher(m_bus.asyncCall(get), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher* w) {
        const QDBusPendingReply<QDBusVariant> reply = *w;
        w->deleteLater();
        if (reply.isValid()) {
            const qulonglong usec = reply.value().variant().toULongLong();
            if (usec > 0) {
                m_limit.setInterval(int(std::clamp<qulonglong>(usec / 1000, marginMs * 2, 600000)) - marginMs);
            }
        }
    });
}

void SleepGuard::refresh()
{
    const auto ask = [this](const char* method, bool SleepGuard::*field) {
        const QDBusMessage message = QDBusMessage::createMethodCall(service, path, manager, QLatin1String(method));
        auto* watcher = new QDBusPendingCallWatcher(m_bus.asyncCall(message), this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, field](QDBusPendingCallWatcher* w) {
            const QDBusPendingReply<QString> reply = *w;
            w->deleteLater();
            const bool can = reply.isValid() && allowed(reply.value());
            if (this->*field != can) {
                this->*field = can;
                emit abilitiesChanged();
            }
        });
    };
    ask("CanSuspend", &SleepGuard::m_canSuspend);
    ask("CanHibernate", &SleepGuard::m_canHibernate);
}

void SleepGuard::suspend()
{
    call(QStringLiteral("Suspend"), QStringLiteral("suspend"));
}

void SleepGuard::hibernate()
{
    call(QStringLiteral("Hibernate"), QStringLiteral("hibernate"));
}

void SleepGuard::call(const QString& method, const QString& action)
{
    // interactive = true: if authorization is needed, polkit asks for it.
    QDBusMessage message = QDBusMessage::createMethodCall(service, path, manager, method);
    message << true;
    message.setInteractiveAuthorizationAllowed(true);
    auto* watcher = new QDBusPendingCallWatcher(m_bus.asyncCall(message, 120000), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, action](QDBusPendingCallWatcher* w) {
        const QDBusPendingReply<> reply = *w;
        w->deleteLater();
        if (reply.isError()) {
            const QString reason = reply.error().message();
            qWarning("vela-shell: %s refused: %s", qPrintable(action), qPrintable(reason));
            emit failed(action, reason);
        }
    });
}

void SleepGuard::takeDelay()
{
    if (m_delay.isValid() || m_takingDelay) {
        return;
    }
    m_takingDelay = true;
    QDBusMessage message = QDBusMessage::createMethodCall(service, path, manager, QStringLiteral("Inhibit"));
    message << QStringLiteral("sleep") << QStringLiteral("Vela")
            << QCoreApplication::translate("Session", "Lock the screen before suspending") << QStringLiteral("delay");
    auto* watcher = new QDBusPendingCallWatcher(m_bus.asyncCall(message), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher* w) {
        const QDBusPendingReply<QDBusUnixFileDescriptor> reply = *w;
        w->deleteLater();
        m_takingDelay = false;
        if (reply.isValid() && !m_sleeping) {
            m_delay = reply.value();
        }
    });
}

void SleepGuard::releaseDelay(bool confirmed)
{
    m_limit.stop();
    if (!m_delay.isValid()) {
        return;
    }
    m_delay = QDBusUnixFileDescriptor(); // closing it lets logind go on
    if (!confirmed) {
        qWarning("vela-shell: the lock wasn't confirmed before sleeping; letting logind go on");
    }
    emit delayReleased(confirmed);
}

void SleepGuard::onPrepareForSleep(bool starting)
{
    if (!starting) {
        m_sleeping = false;
        m_limit.stop();
        takeDelay(); // woken up: ready for next time
        return;
    }
    m_sleeping = true;
    if (m_lock) {
        m_lock();
    }
    // What we last heard may be from before an unlock still on its way:
    // asked again, and only the answer and what follows it count. Already
    // locked and hidden, the answer lets go at once.
    m_hidden = false;
    if (m_socket.state() == QLocalSocket::ConnectedState) {
        m_awaitingState = true;
        m_socket.write("lock-state\n");
    }
    if (m_delay.isValid()) {
        m_limit.start();
    }
}

void SleepGuard::connectToCompositor()
{
    if (m_socket.state() == QLocalSocket::UnconnectedState) {
        m_socket.connectToServer(m_socketPath);
    }
}

void SleepGuard::readLockState()
{
    m_buffer += m_socket.readAll();
    if (!m_buffer.contains('\n') && m_buffer.size() > 4096) {
        m_buffer.clear(); // not a line we know
        return;
    }
    // In order: the answer to "lock-state" sorts the lines from before it
    // from those after.
    qsizetype end;
    while ((end = m_buffer.indexOf('\n')) >= 0) {
        const QJsonDocument document = QJsonDocument::fromJson(m_buffer.first(end));
        m_buffer.remove(0, end + 1);
        if (!document.isObject()) {
            continue;
        }
        QJsonObject state = document.object();
        if (state.value(QStringLiteral("answer")).toString() == QLatin1String("lock")) {
            state = state.value(QStringLiteral("state")).toObject();
            m_awaitingState = false;
        } else if (m_awaitingState) {
            continue;
        }
        m_hidden = state.value(QStringLiteral("hidden")).toBool();
        const QJsonValue locked = state.value(QStringLiteral("locked"));
        setUnlocked(locked.isBool() && !locked.toBool());
    }
    if (m_hidden && m_sleeping) {
        releaseDelay(true);
    }
}

void SleepGuard::setUnlocked(bool unlocked)
{
    if (unlocked != m_unlocked) {
        m_unlocked = unlocked;
        Q_EMIT unlockedChanged();
    }
}

#include "moc_sleepguard.cpp"
