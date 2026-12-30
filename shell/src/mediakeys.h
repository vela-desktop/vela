// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QDBusContext>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariantMap>

// The keyboard's media keys, whatever window has the focus, like Windows: they
// go to the media player (MPRIS on the session bus) that is playing, otherwise
// to the one that played last, otherwise to a paused one. The players are asked
// without waiting: one that hangs delays the key a little, never the shell.
class MediaKeys : public QObject, protected QDBusContext {
    Q_OBJECT
    Q_PROPERTY(bool active READ active NOTIFY changed)
    Q_PROPERTY(bool playing READ playing NOTIFY changed)
    Q_PROPERTY(bool canPlayPause READ canPlayPause NOTIFY changed)
    Q_PROPERTY(QString title READ title NOTIFY changed)
    Q_PROPERTY(QString artist READ artist NOTIFY changed)
    Q_PROPERTY(QUrl artUrl READ artUrl NOTIFY changed)

public:
    explicit MediaKeys(QObject* parent = nullptr);

    // "play-pause", "pause", "stop", "next", "previous".
    void press(const QString& key);

    // Only the unlocked Orbit taskbar needs current track details.
    void setEnabled(bool enabled);
    bool active() const { return !m_track.owner.isEmpty(); }
    bool playing() const { return m_track.status == QLatin1String("Playing"); }
    bool canPlayPause() const { return m_track.canPlayPause; }
    QString title() const { return m_track.title; }
    QString artist() const { return m_track.artist; }
    QUrl artUrl() const { return m_track.artUrl; }
    Q_INVOKABLE void playPause();

Q_SIGNALS:
    void changed();

private Q_SLOTS:
    void onOwnerChanged(const QString& name, const QString& oldOwner, const QString& newOwner);
    void onPropertiesChanged(const QString& interface, const QVariantMap& changed, const QStringList& invalidated);

private:
    struct Player {
        QString owner; // its unique bus name
        QString status; // "Playing", "Paused" or "Stopped"; empty if it didn't say
        QString title;
        QString artist;
        QUrl artUrl;
        bool canPlayPause = false;
        void read(const QVariantMap& properties);
        bool operator==(const Player&) const = default;
    };

    // The keys ask only for status. The island also needs metadata.
    void findPlayer(bool forIsland = false);
    void refresh();
    void found(QList<Player> players, bool forIsland);
    void show(const Player& player);
    Player target(const QList<Player>& players) const;
    void send(const QString& service);

    QString m_lastPlaying; // the unique bus name of the player that played last
    // MPRIS methods, in order: each press sees what the one before it did.
    QStringList m_presses;
    bool m_enabled = false;
    bool m_pending = false;
    bool m_dirty = false;
    Player m_track;
};
