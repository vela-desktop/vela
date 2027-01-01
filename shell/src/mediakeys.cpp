// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "mediakeys.h"

#include "../../common/dbuscall.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QHash>

#include <memory>
#include <utility>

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

// Only local artwork. Reuse the shell's asynchronous thumbnail provider,
// which checks for regular files and limits the decoded thumbnail size.
QUrl artwork(const QString& source)
{
    const QUrl url(source, QUrl::StrictMode);
    const QString path = url.toLocalFile();
    if (!url.isValid() || !url.isLocalFile() || !url.authority().isEmpty() || !path.startsWith(u'/')
        || path.startsWith(QLatin1String("//")) || path.contains(QChar::Null)) {
        return {};
    }
    return QUrl::fromEncoded("image://filethumb/" + QUrl::toPercentEncoding(path) + "/cover");
}

} // namespace

MediaKeys::MediaKeys(QObject* parent)
    : QObject(parent)
{
    // Every player's changes (any sender): which one started playing.
    QDBusConnection::sessionBus().connect(QString(), mprisPath, propertiesInterface,
        QStringLiteral("PropertiesChanged"), this, SLOT(onPropertiesChanged(QString, QVariantMap, QStringList)));
}

void MediaKeys::onOwnerChanged(const QString& name, const QString& oldOwner, const QString&)
{
    if (!m_enabled || !name.startsWith(mprisPrefix)) {
        return;
    }
    if (active() && m_track.owner == oldOwner) {
        show({});
    }
    refresh();
}

void MediaKeys::onPropertiesChanged(
    const QString& interface, const QVariantMap& changed, const QStringList& invalidated)
{
    if (interface != playerInterface) {
        return;
    }
    if (changed.value(QStringLiteral("PlaybackStatus")).toString() == QLatin1String("Playing")) {
        m_lastPlaying = message().service();
    }
    if (m_enabled) {
        for (const auto* key : { "PlaybackStatus", "Metadata", "CanControl", "CanPlay", "CanPause" }) {
            if (changed.contains(QLatin1String(key)) || invalidated.contains(QLatin1String(key))) {
                refresh();
                return;
            }
        }
    }
}

void MediaKeys::Player::read(const QVariantMap& properties)
{
    status = properties.value(QStringLiteral("PlaybackStatus")).toString();
    const auto meta = qdbus_cast<QVariantMap>(properties.value(QStringLiteral("Metadata")));
    title = meta.value(QStringLiteral("xesam:title")).toString();
    artist = meta.value(QStringLiteral("xesam:artist")).toStringList().join(QStringLiteral(", "));
    artUrl = artwork(meta.value(QStringLiteral("mpris:artUrl")).toString());
    const auto capability = status == QLatin1String("Playing") ? QStringLiteral("CanPause") : QStringLiteral("CanPlay");
    canPlayPause = properties.value(QStringLiteral("CanControl")).toBool() && properties.value(capability).toBool();
}

void MediaKeys::setEnabled(bool enabled)
{
    if (m_enabled == enabled) {
        return;
    }
    m_enabled = enabled;
    auto bus = QDBusConnection::sessionBus();
    const QString service = QStringLiteral("org.freedesktop.DBus");
    const QString path = QStringLiteral("/org/freedesktop/DBus");
    const QString signal = QStringLiteral("NameOwnerChanged");
    if (enabled) {
        bus.connect(service, path, service, signal, this, SLOT(onOwnerChanged(QString, QString, QString)));
        refresh();
    } else {
        bus.disconnect(service, path, service, signal, this, SLOT(onOwnerChanged(QString, QString, QString)));
        show({});
    }
}

void MediaKeys::refresh()
{
    if (!m_enabled) {
        return;
    }
    // A track and its status can change in separate signals. Discard
    // superseded replies, with at most one more discovery waiting.
    if (m_pending) {
        m_dirty = true;
        return;
    }
    m_pending = true;
    findPlayer(true);
}

void MediaKeys::show(const Player& player)
{
    if (m_track != player) {
        m_track = player;
        Q_EMIT changed();
    }
}

void MediaKeys::playPause()
{
    if (canPlayPause()) {
        // Address the exact player on screen, even if its name was reused.
        QDBusConnection::sessionBus().asyncCall(
            QDBusMessage::createMethodCall(m_track.owner, mprisPath, playerInterface, QStringLiteral("PlayPause")));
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

void MediaKeys::findPlayer(bool forIsland)
{
    const auto listed = [this, forIsland](const QDBusPendingReply<QStringList>& reply) {
        QStringList names = reply.isError() ? QStringList() : reply.value();
        names.removeIf([](const QString& name) { return !name.startsWith(mprisPrefix); });
        if ((forIsland && !m_enabled) || names.isEmpty()) {
            found({}, forIsland);
            return;
        }
        const auto players = std::make_shared<QList<Player>>(names.size());
        const auto left = std::make_shared<qsizetype>(names.size());
        const auto answered = [this, players, left, forIsland] {
            if (--*left == 0) {
                found(*players, forIsland);
            }
        };
        for (qsizetype i = 0; i < names.size(); ++i) {
            const QString& name = names.at(i);
            const auto owned = [this, players, answered, i, forIsland](const QDBusPendingReply<QString>& owner) {
                if (owner.isError() || (forIsland && !m_enabled)) {
                    answered();
                    return;
                }
                (*players)[i].owner = owner.value();
                if (forIsland) {
                    const auto details = [players, answered, i](const std::optional<QVariantMap>& reply) {
                        if (reply) {
                            (*players)[i].read(*reply);
                        }
                        answered();
                    };
                    vela::dbus::getAll(
                        QDBusConnection::sessionBus(), owner.value(), mprisPath, playerInterface, this, details, 300);
                } else {
                    const auto told = [players, answered, i](const std::optional<QVariant>& status) {
                        if (status) {
                            (*players)[i].status = status->toString();
                        }
                        answered();
                    };
                    vela::dbus::get(QDBusConnection::sessionBus(), owner.value(), mprisPath, playerInterface,
                        QStringLiteral("PlaybackStatus"), this, told, 300);
                }
            };
            vela::dbus::call(
                QDBusConnection::sessionBus(), busCall(QStringLiteral("GetNameOwner"), { name }), this, owned);
        }
    };
    vela::dbus::call(QDBusConnection::sessionBus(), busCall(QStringLiteral("ListNames")), this, listed);
}

void MediaKeys::found(QList<Player> players, bool forIsland)
{
    players.removeIf([](const Player& player) { return player.owner.isEmpty(); });
    if (!forIsland) {
        send(target(players).owner);
        return;
    }
    m_pending = false;
    if (std::exchange(m_dirty, false)) {
        refresh();
        return;
    }
    if (!m_enabled) {
        return;
    }
    players.removeIf([](const Player& player) {
        return player.status != QLatin1String("Playing") && player.status != QLatin1String("Paused");
    });
    const Player selected = target(players);
    // A player can already be running when the shell starts. Its first
    // change may be the island pausing it, with another player also paused.
    if (selected.status == QLatin1String("Playing")) {
        m_lastPlaying = selected.owner;
    }
    show(selected);
}

MediaKeys::Player MediaKeys::target(const QList<Player>& players) const
{
    const Player* playing = nullptr;
    const Player* last = nullptr;
    const Player* paused = nullptr;
    for (const Player& player : players) {
        const bool wasLast = !m_lastPlaying.isEmpty() && player.owner == m_lastPlaying;
        if (player.status == QLatin1String("Playing") && (!playing || wasLast)) {
            playing = &player;
        }
        if (wasLast) {
            last = &player;
        }
        if (player.status == QLatin1String("Paused") && !paused) {
            paused = &player;
        }
    }
    for (const auto* player : { playing, last, paused }) {
        if (player) {
            return *player;
        }
    }
    return players.value(0);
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
