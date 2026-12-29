// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "sleepguard.h"

#include "../../common/dbuscall.h"
#include "compositorsocket.h"

#include <QCoreApplication>
#include <QDBusMessage>
#include <QDBusServiceWatcher>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <optional>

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
    connect(&m_connection, &CompositorConnection::connected, this, [this] {
        m_awaitingState = false; // a new connection's first line is the state now
        emit controlConnected();
        if (sendCommand("watch lock") && m_sleeping && !m_handedOver) {
            requestLock();
        }
    });
    connect(&m_connection, &CompositorConnection::line, this, &SleepGuard::readState);
    // Not at each line: an unlock can already follow the one that says hidden.
    connect(&m_connection, &CompositorConnection::caughtUp, this, [this] {
        if (m_hidden && m_sleeping) {
            releaseDelay(true);
        }
    });
    connect(&m_connection, &CompositorConnection::disconnected, this, [this] {
        m_hidden = false; // nothing it said holds any more
        setUnlocked(false);
        m_awaitingState = false;
        emit controlDisconnected();
        setCompositorGuard(false);
    });
}

void SleepGuard::start()
{
    // The explicit compositor decision also covers a nested headless
    // backend. Older compositors only advertise windowed sessions.
    m_guest = qgetenv("VELA_LOCAL_POWER") == "0" || qEnvironmentVariableIsSet("VELA_NESTED")
        || qgetenv("WLR_BACKENDS").split(',').contains("headless");
    m_connection.open(m_socketPath);
    refresh();
    if (m_guest) {
        return;
    }
    auto* owner = new QDBusServiceWatcher(service, m_bus, QDBusServiceWatcher::WatchForOwnerChange, this);
    Q_ASSERT(owner->parent() == this);
    connect(owner, &QDBusServiceWatcher::serviceOwnerChanged, this, [this] {
        ++m_epoch;
        m_sleeping = false;
        m_limit.stop();
        m_delay = {};
        m_takingDelay = false;
        setCompositorGuard(false);
        loadDelayLimit();
        refresh();
    });
    m_bus.connect(service, path, manager, QStringLiteral("PrepareForSleep"), this, SLOT(onPrepareForSleep(bool)));
    takeDelay();
    loadDelayLimit();
}

void SleepGuard::loadDelayLimit()
{
    m_limit.setInterval(defaultLimitMs - marginMs);
    const auto update = [this, epoch = m_epoch](const std::optional<QVariant>& limit) {
        const qulonglong usec = limit.value_or(QVariant()).toULongLong();
        if (epoch == m_epoch && usec > 0) {
            m_limit.setInterval(int(std::clamp<qulonglong>(usec / 1000, marginMs * 2, 600000)) - marginMs);
        }
    };
    vela::dbus::get(m_bus, service, path, manager, QStringLiteral("InhibitDelayMaxUSec"), this, update);
}

void SleepGuard::refresh()
{
    ++m_refresh;
    const auto ask = [this](const char* method, bool SleepGuard::*field) {
        const QDBusMessage message = QDBusMessage::createMethodCall(service, path, manager, QLatin1String(method));
        const auto update = [this, field, id = m_refresh](const QDBusPendingReply<QString>& reply) {
            if (id != m_refresh) {
                return;
            }
            const bool can = reply.isValid() && allowed(reply.value());
            if (this->*field != can) {
                this->*field = can;
                emit abilitiesChanged();
            }
        };
        vela::dbus::call(m_bus, message, this, update);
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
    const auto answered = [this, action](const QDBusPendingReply<>& reply) {
        if (reply.isError()) {
            const QString reason = reply.error().message();
            qWarning("vela-shell: %s refused: %s", qPrintable(action), qPrintable(reason));
            emit failed(action, reason);
        }
    };
    vela::dbus::call(m_bus, message, this, answered, 120000);
}

void SleepGuard::takeDelay()
{
    if (m_guest || m_delay.isValid() || m_takingDelay || m_handedOver || m_sleeping) {
        return;
    }
    m_takingDelay = true;
    QDBusMessage message = QDBusMessage::createMethodCall(service, path, manager, QStringLiteral("Inhibit"));
    message << QStringLiteral("sleep") << QStringLiteral("Vela")
            << QCoreApplication::translate("Session", "Lock the screen before suspending") << QStringLiteral("delay");
    const auto taken = [this, epoch = m_epoch](const QDBusPendingReply<QDBusUnixFileDescriptor>& reply) {
        if (epoch != m_epoch) {
            return;
        }
        m_takingDelay = false;
        if (reply.isValid() && !m_sleeping) {
            m_delay = reply.value();
        }
        if (m_compositorGuard) {
            updateHandover();
        }
    };
    vela::dbus::call(m_bus, message, this, taken);
}

void SleepGuard::setCompositorGuard(bool ready)
{
    m_compositorGuard = ready;
    updateHandover();
}

void SleepGuard::updateHandover()
{
    if (m_sleeping || m_takingDelay) {
        return;
    }
    if (m_handedOver != m_compositorGuard) {
        m_handedOver = m_compositorGuard;
        if (m_handedOver) {
            m_delay = {};
        }
        emit handoverChanged();
    }
    if (!m_handedOver && !m_delay.isValid()) {
        takeDelay();
    }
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
        updateHandover();
        return;
    }
    if (m_sleeping) {
        return;
    }
    m_sleeping = true;
    if (m_handedOver) {
        return;
    }
    requestLock();
    if (m_delay.isValid()) {
        m_limit.start();
    }
}

void SleepGuard::requestLock()
{
    // What we last heard may be from before an unlock still on its way:
    // asked again, and only the answer and what follows it count. Already
    // locked and hidden, the answer lets go at once.
    m_hidden = false;
    if (sendCommand("lock") && sendCommand("lock-state")) {
        m_awaitingState = true;
    } else if (m_lock) {
        m_lock();
    }
}

void SleepGuard::readState(const QByteArray& line)
{
    // In order: the answer to "lock-state" sorts the lines from before it
    // from those after.
    const QJsonDocument document = QJsonDocument::fromJson(line);
    if (!document.isObject()) {
        return;
    }
    QJsonObject state = document.object();
    if (state.value(QStringLiteral("answer")).toString() == QLatin1String("lock")) {
        state = state.value(QStringLiteral("state")).toObject();
        m_awaitingState = false;
    } else if (!state.contains(QStringLiteral("hidden"))) {
        emit controlMessage(state);
        return;
    } else if (m_awaitingState) {
        return;
    }
    m_hidden = state.value(QStringLiteral("hidden")).toBool();
    const QJsonValue locked = state.value(QStringLiteral("locked"));
    setUnlocked(locked.isBool() && !locked.toBool());
}

void SleepGuard::setUnlocked(bool unlocked)
{
    if (unlocked != m_unlocked) {
        m_unlocked = unlocked;
        Q_EMIT unlockedChanged();
    }
}

#include "moc_sleepguard.cpp"
