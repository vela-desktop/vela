// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// What the daemon's and the client library's tests run on (docs/updates.md
// §10): private session and system buses, a fake NetworkManager on the
// system one, a fake vela-update that writes its state files with the real
// vela-update-state, a fake terminal, and the daemon's test build, started
// and stopped per case. A test class derives from it and calls setUp(),
// reset(), release() and tearDown() from initTestCase(), init(), cleanup()
// and cleanupTestCase().

#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>

inline const QString service = QStringLiteral("org.vela.Updates");
inline const QString objectPath = QStringLiteral("/org/vela/Updates");
inline const QString commitA = QString(40, u'a');
inline const QString commitB = QString(40, u'b');
inline const QString networkManager = QStringLiteral("org.freedesktop.NetworkManager");

// NetworkManager's two properties the daemon reads (§6.2).
class FakeNetworkManager : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.NetworkManager")
    // D-Bus properties, read by the daemon under test; nothing in Qt binds them.
    Q_PROPERTY(uint Metered READ metered) // clazy:exclude=qproperty-without-notify
    Q_PROPERTY(uint Connectivity READ connectivity) // clazy:exclude=qproperty-without-notify

public:
    uint metered() const { return m_metered; }
    uint connectivity() const { return m_connectivity; }

    void set(uint metered, uint connectivity);

private:
    uint m_metered = 2; // no
    uint m_connectivity = 4; // full
};

class UpdatesBench {
public:
    // `connection`: the name of the test's own connection to the session
    // bus.
    explicit UpdatesBench(const QString& connection)
        : m_connection(connection)
    {
    }

protected:
    QProcess m_sessionBus;
    QProcess m_systemBus;
    QString m_sessionAddress;
    QString m_systemAddress;
    QTemporaryDir m_home;
    QProcess m_daemon;
    FakeNetworkManager m_network;
    int m_checks = 0; // checked_at grows with each check output

    QDBusConnection bus() const { return QDBusConnection(m_connection); }
    QString fake(const QString& name) const;
    QString state(const QString& name) const;
    static bool write(const QString& path, const QByteArray& content);
    static QByteArray read(const QString& path);

    // What the next check prints: schema 2 with `fields` over a default.
    void nextCheck(const QJsonObject& fields, int exitCode = 0);
    QStringList calls() const;

    // The daemon's environment: the private buses, the home and the fakes.
    QProcessEnvironment daemonEnvironment(const QMap<QString, QString>& extra) const;
    bool startDaemon(const QMap<QString, QString>& extra = {});
    void stopDaemon();

    // Empty, or what went wrong.
    QString setUp();

    // Before each case: an empty home with the fakes, a free connection.
    void reset();

    // After each case: lets any held fake go, and stops the daemon.
    void release();
    void tearDown();

private:
    QString m_connection;
};
