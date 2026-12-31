// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "mediakeys.h"

#include "../../common/dbuscall.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVariant>
#include <QHash>

#include <memory>

namespace {

const QString mprisPrefix = QStringLiteral("org.mpris.MediaPlayer2.");
const QString mprisPath = QStringLiteral("/org/mpris/MediaPlayer2");
const QString playerInterface = QStringLiteral("org.mpris.MediaPlayer2.Player");
const QString propertiesInterface = QStringLiteral("org.freedesktop.DBus.Properties");

QDBusMessage busCall(const QString& method, const QVariantList& arguments = {})
{
    const QString bus = QStringLiteral("org.freedesktop.DBus");
    QDBusMessage message = QDBusMessage::createMethodCall(bus, QStringLiteral("/org/freedesktop/DBus"), bus, method);
    message.setArguments(arguments);
    return message;
}

} // namespace

MediaKeys::MediaKeys(QObject* parent)
    : QObject(parent)
{
    // Every player's changes (any sender): which one started playing.
    QDBusConnection::sessionBus().connect(QString(), mprisPath, propertiesInterface, QStringLiteral("PropertiesChanged"),
        this, SLOT(onPropertiesChanged(QString, QVariantMap, QStringList)));
}

void MediaKeys::onPropertiesChanged(const QString& interface, const QVariantMap& changed, const QStringList&)
{
    if (interface == playerInterface && changed.value(QStringLiteral("PlaybackStatus")).toString() == QLatin1String("Playing")) {
        m_lastPlaying = message().service();
    }
}

void MediaKeys::press(const QString& key)
{
    static const QHash<QString, QString> methods {
        { QStringLiteral("play-pause"), QStringLiteral("PlayPause") },
        { QStringLiteral("pause"), QStringLiteral("Pause") },
        { QStringLiteral("stop"), QStringLiteral("Stop") },
        { QStringLiteral("next"), QStringLiteral("Next") },
        { QStringLiteral("previous"), QStringLiteral("Previous") },
    };
    const QString method = methods.value(key);
    if (method.isEmpty()) {
        return;
    }
    m_presses.append(method);
    if (m_presses.size() == 1) {
        findPlayer();
    }
}

void MediaKeys::findPlayer()
{
    const auto listed = [this](const QDBusPendingReply<QStringList>& reply) {
        QStringList names = reply.isError() ? QStringList() : reply.value();
        names.removeIf([](const QString& name) { return !name.startsWith(mprisPrefix); });
        if (names.isEmpty()) {
            send({});
            return;
        }
        const auto players = std::make_shared<QList<Player>>(names.size());
        const auto left = std::make_shared<qsizetype>(names.size() * 2); // two answers each
        const auto answered = [this, players, left] {
            if (--*left == 0) {
                send(target(*players));
            }
        };
        for (qsizetype i = 0; i < names.size(); ++i) {
            const QString& name = names.at(i);
            (*players)[i].name = name;
            const auto owned = [players, answered, i](const QDBusPendingReply<QString>& owner) {
                (*players)[i].owner = owner.isError() ? QString() : owner.value();
                answered();
            };
            vela::dbus::call(
                QDBusConnection::sessionBus(), busCall(QStringLiteral("GetNameOwner"), { name }), this, owned);
            QDBusMessage get = vela::dbus::propertiesCall(
                name, mprisPath, QStringLiteral("Get"), { playerInterface, QStringLiteral("PlaybackStatus") });
            get.setAutoStartService(false); // one that has just quit stays so
            const auto told = [players, answered, i](const QDBusPendingReply<QDBusVariant>& status) {
                (*players)[i].status = status.isError() ? QString() : status.value().variant().toString();
                answered();
            };
            vela::dbus::call(QDBusConnection::sessionBus(), get, this, told, 300);
        }
    };
    vela::dbus::call(QDBusConnection::sessionBus(), busCall(QStringLiteral("ListNames")), this, listed);
}

QString MediaKeys::target(const QList<Player>& players) const
{
    QString playing, last, paused;
    for (const Player& player : players) {
        const bool wasLast = !m_lastPlaying.isEmpty() && player.owner == m_lastPlaying;
        if (player.status == QLatin1String("Playing") && (playing.isEmpty() || wasLast)) {
            playing = player.name;
        }
        if (wasLast) {
            last = player.name;
        }
        if (player.status == QLatin1String("Paused") && paused.isEmpty()) {
            paused = player.name;
        }
    }
    for (const QString& name : { playing, last, paused }) {
        if (!name.isEmpty()) {
            return name;
        }
    }
    return players.first().name;
}

void MediaKeys::send(const QString& service)
{
    const QString method = m_presses.takeFirst();
    if (!service.isEmpty()) {
        QDBusConnection::sessionBus().asyncCall(
            QDBusMessage::createMethodCall(service, mprisPath, playerInterface, method));
    }
    if (!m_presses.isEmpty()) {
        findPlayer();
    }
}

#include "moc_mediakeys.cpp"
