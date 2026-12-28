// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QByteArray>
#include <QDBusConnection>
#include <QDBusUnixFileDescriptor>
#include <QJsonObject>
#include <QLocalSocket>
#include <QObject>
#include <QString>
#include <QTimer>

#include <functional>

// Sleep and hibernation through logind, and the lock before them
// (docs/start-menu.md §7.1).
//
// What the computer can do (CanSuspend, CanHibernate) is asked
// asynchronously, never with a blocking call: when the shell starts and each
// time Start opens (refresh). Until the compositor confirms its guard,
// the shell holds logind's "delay" inhibitor, and when logind
// announces the sleep (PrepareForSleep) it asks the compositor to lock and
// releases the delay once the compositor confirms that the desktop is hidden
// on every output ("watch lock", compositor/src/lock.h), or at logind's
// limit (InhibitDelayMaxUSec) if no confirmation comes.
class SleepGuard : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool canSuspend READ canSuspend NOTIFY abilitiesChanged)
    Q_PROPERTY(bool canHibernate READ canHibernate NOTIFY abilitiesChanged)

public:
    // `bus` is logind's (the system bus; a private one in tests), `lock`
    // asks the compositor to lock, `socketPath` is the compositor's command
    // socket (empty: the session's).
    SleepGuard(const QDBusConnection& bus, std::function<void()> lock, const QString& socketPath = {},
        QObject* parent = nullptr);
    ~SleepGuard() override;

    // Watches PrepareForSleep and the lock, takes the delay and asks what
    // the computer can do.
    void start();

    bool canSuspend() const { return m_canSuspend; }
    bool canHibernate() const { return m_canHibernate; }
    // The compositor said the session is unlocked. False while that isn't
    // known (not connected yet, or the connection was lost): what waits for
    // an unlocked session (CrashNotices) waits then too.
    bool unlocked() const { return m_unlocked; }
    // Asks again, asynchronously; abilitiesChanged() when the answers differ.
    Q_INVOKABLE void refresh();
    // Interactive: polkit may ask. failed() if logind or polkit refuses.
    Q_INVOKABLE void suspend() { call(QStringLiteral("Suspend"), QStringLiteral("suspend")); }
    Q_INVOKABLE void hibernate() { call(QStringLiteral("Hibernate"), QStringLiteral("hibernate")); }

    // Power and lock share the same ordered connection. No queued request
    // is replayed across reconnects. Commands do not include a newline.
    bool sendCommand(const QByteArray& command);
    void setCompositorGuard(bool ready);
    bool handedOver() const { return m_handedOver; }

    // For tests.
    bool holdingDelay() const { return m_delay.isValid(); }
    bool desktopHidden() const { return m_hidden; }
    int delayLimitMs() const { return m_limit.interval(); }

signals:
    void abilitiesChanged();
    // "suspend" or "hibernate", and the reason logind gave.
    void failed(const QString& action, const QString& reason);
    // The delay was let go, after the lock was confirmed or at the limit.
    void delayReleased(bool confirmed);
    void unlockedChanged();
    void handoverChanged();
    void controlConnected();
    void controlDisconnected();
    void controlMessage(const QJsonObject& message);

private slots:
    void onPrepareForSleep(bool starting);

private:
    void takeDelay();
    void loadDelayLimit();
    void updateHandover();
    void requestLock();
    void releaseDelay(bool confirmed);
    void call(const QString& method, const QString& action);
    void connectToCompositor();
    void readLockState();
    void setUnlocked(bool unlocked);

    QDBusConnection m_bus;
    std::function<void()> m_lock;
    QString m_socketPath;
    QDBusUnixFileDescriptor m_delay; // while it's open, logind waits before sleeping
    bool m_takingDelay = false;
    bool m_compositorGuard = false;
    bool m_guest = false;
    bool m_handedOver = false;
    quint64 m_refresh = 0;
    quint64 m_epoch = 0;
    bool m_sleeping = false; // between PrepareForSleep(true) and (false)
    bool m_canSuspend = false;
    bool m_canHibernate = false;
    bool m_hidden = false; // the compositor says the desktop is hidden
    bool m_unlocked = false;
    // "lock-state" asked: the lines before its answer may be from before an
    // unlock, so they don't count.
    bool m_awaitingState = false;
    QTimer m_limit; // logind's InhibitDelayMaxUSec, less a margin
    QLocalSocket m_socket; // "watch lock"
    QByteArray m_buffer;
    QTimer m_retry;
};
