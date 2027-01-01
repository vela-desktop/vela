// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Which player the media keys go to (src/mediakeys.h), with fake MPRIS
// players on the private bus of dbus-run-session.

#include "mediakeys.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVariant>
#include <QDBusVirtualObject>
#include <QElapsedTimer>
#include <QTest>

namespace {

constexpr QLatin1StringView playerInterface("org.mpris.MediaPlayer2.Player");

// The keys that reached any player, as "player method", in order.
QStringList& received()
{
    static QStringList keys;
    return keys;
}

class FakePlayer : public QDBusVirtualObject {
public:
    FakePlayer(const QString& name, const QString& status)
        : m_name(name)
        , m_status(status)
        , m_bus(QDBusConnection::connectToBus(QDBusConnection::SessionBus, name))
    {
        m_bus.registerVirtualObject(QStringLiteral("/org/mpris/MediaPlayer2"), this);
        m_bus.registerService(QStringLiteral("org.mpris.MediaPlayer2.") + name);
    }
    ~FakePlayer() override { QDBusConnection::disconnectFromBus(m_name); }

    void setStatus(const QString& status)
    {
        m_status = status;
        QDBusMessage changed = QDBusMessage::createSignal(QStringLiteral("/org/mpris/MediaPlayer2"),
            QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("PropertiesChanged"));
        changed << QString(playerInterface) << QVariantMap { { QStringLiteral("PlaybackStatus"), status } }
                << QStringList();
        m_bus.send(changed);
    }
    void invalidateTrack()
    {
        QDBusMessage changed = QDBusMessage::createSignal(QStringLiteral("/org/mpris/MediaPlayer2"),
            QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("PropertiesChanged"));
        changed << QString(playerInterface) << QVariantMap {} << QStringList { QStringLiteral("Metadata") };
        m_bus.send(changed);
    }

    QString title;
    QString art;
    bool canControl = true;
    bool stuck = false; // never says its status
    int asked = 0;

    QString introspect(const QString&) const override { return {}; }
    bool handleMessage(const QDBusMessage& message, const QDBusConnection&) override
    {
        if (message.member() == QLatin1String("GetAll")) {
            ++asked;
            if (stuck) {
                message.setDelayedReply(true);
                return true;
            }
            const QVariantMap track { { QStringLiteral("xesam:title"), title },
                { QStringLiteral("xesam:artist"), QStringList { QStringLiteral("A"), QStringLiteral("B") } },
                { QStringLiteral("mpris:artUrl"), art } };
            const QVariantMap properties { { QStringLiteral("PlaybackStatus"), m_status },
                { QStringLiteral("Metadata"), track }, { QStringLiteral("CanControl"), canControl },
                { QStringLiteral("CanPause"), true }, { QStringLiteral("CanPlay"), true } };
            m_bus.send(message.createReply(QVariant(properties)));
            return true;
        }
        if (message.member() == QLatin1String("Get")) {
            ++asked;
            if (stuck) {
                message.setDelayedReply(true);
            } else {
                m_bus.send(message.createReply(QVariant::fromValue(QDBusVariant(m_status))));
            }
            return true;
        }
        if (message.interface() != playerInterface) {
            return false;
        }
        received().append(m_name + QLatin1Char(' ') + message.member());
        if (message.member() == QLatin1String("PlayPause")) {
            const bool playing = m_status == QLatin1String("Playing");
            setStatus(playing ? QStringLiteral("Paused") : QStringLiteral("Playing"));
        }
        m_bus.send(message.createReply());
        return true;
    }

private:
    QString m_name;
    QString m_status;
    QDBusConnection m_bus;
};

constexpr QLatin1StringView playing("Playing");
constexpr QLatin1StringView paused("Paused");
constexpr QLatin1StringView stopped("Stopped");

} // namespace

class MediaKeysTest : public QObject {
    Q_OBJECT

private slots:
    void init() { received().clear(); }

    void everyKey()
    {
        FakePlayer player(QStringLiteral("music"), playing);
        MediaKeys keys;
        for (const char* key : { "pause", "stop", "next", "nonsense", "previous", "play-pause" }) {
            keys.press(QLatin1String(key));
        }
        QTRY_COMPARE(received(),
            QStringList({ QStringLiteral("music Pause"), QStringLiteral("music Stop"), QStringLiteral("music Next"),
                QStringLiteral("music Previous"), QStringLiteral("music PlayPause") }));
    }

    void thePlayingOneThenThePaused()
    {
        FakePlayer first(QStringLiteral("a"), stopped);
        FakePlayer second(QStringLiteral("b"), paused);
        FakePlayer third(QStringLiteral("c"), playing);
        MediaKeys keys;
        keys.press(QStringLiteral("next"));
        QTRY_COMPARE(received(), QStringList { QStringLiteral("c Next") });
        third.setStatus(stopped);
        keys.press(QStringLiteral("next"));
        QTRY_COMPARE(received().size(), 2);
        QCOMPARE(received().last(), QStringLiteral("b Next"));
    }

    // Pausing the music and pressing again resumes the music, not the video
    // paused before it.
    void theOneThatPlayedLast()
    {
        FakePlayer video(QStringLiteral("a-video"), paused);
        FakePlayer music(QStringLiteral("music"), stopped);
        MediaKeys keys;
        music.setStatus(playing);
        // All at once: the second press must see what the first one did.
        keys.press(QStringLiteral("play-pause"));
        keys.press(QStringLiteral("play-pause"));
        keys.press(QStringLiteral("play-pause"));
        QTRY_COMPARE(received().size(), 3);
        QCOMPARE(received().count(QStringLiteral("music PlayPause")), 3);
    }

    // Two playing: pausing one leaves the next press to the other.
    void eachPressSeesTheOneBefore()
    {
        FakePlayer first(QStringLiteral("a"), playing);
        FakePlayer second(QStringLiteral("b"), playing);
        MediaKeys keys;
        keys.press(QStringLiteral("play-pause"));
        keys.press(QStringLiteral("play-pause"));
        QTRY_COMPARE(received().size(), 2);
        received().sort(); // which goes first is the bus's choice
        QCOMPARE(received(), QStringList({ QStringLiteral("a PlayPause"), QStringLiteral("b PlayPause") }));
    }

    // Of two playing, the one that started last.
    void theLastOfTwoPlaying()
    {
        FakePlayer first(QStringLiteral("a"), stopped);
        FakePlayer second(QStringLiteral("b"), stopped);
        MediaKeys keys;
        first.setStatus(playing);
        second.setStatus(playing);
        keys.press(QStringLiteral("next"));
        QTRY_COMPARE(received(), QStringList { QStringLiteral("b Next") });
        first.setStatus(playing);
        keys.press(QStringLiteral("next"));
        QTRY_COMPARE(received().size(), 2);
        QCOMPARE(received().last(), QStringLiteral("a Next"));
    }

    // A player that hangs holds neither the shell nor, for long, the key.
    void aStuckPlayer()
    {
        FakePlayer stuck(QStringLiteral("a-stuck"), playing);
        stuck.stuck = true;
        FakePlayer music(QStringLiteral("music"), playing);
        MediaKeys keys;
        QElapsedTimer waited;
        waited.start();
        keys.press(QStringLiteral("next"));
        QVERIFY2(waited.elapsed() < 100, "the shell waited for the players"); // it would for 300
        QTRY_COMPARE(received(), QStringList { QStringLiteral("music Next") });
        QCOMPARE(stuck.asked, 1);
    }

    void islandTracksPlayers()
    {
        MediaKeys keys;
        FakePlayer video(QStringLiteral("video"), paused);
        video.title = QStringLiteral("Video");
        keys.setEnabled(true);
        QTRY_COMPARE(keys.title(), video.title);
        QVERIFY(keys.active());
        QVERIFY(!keys.playing());
        {
            FakePlayer music(QStringLiteral("music"), playing);
            music.title = QStringLiteral("Music");
            music.art = QStringLiteral("file:///tmp/cover%20art.jpg");
            QTRY_COMPARE(keys.title(), music.title);
            QVERIFY(keys.playing());
            QCOMPARE(keys.artist(), QStringLiteral("A, B"));
            QCOMPARE(keys.artUrl().toEncoded(), QByteArray("image://filethumb/%2Ftmp%2Fcover%20art.jpg/cover"));
            QVERIFY(keys.canPlayPause());
            keys.playPause();
            QTRY_COMPARE(received(), QStringList { QStringLiteral("music PlayPause") });
            QTRY_VERIFY(!keys.playing());
            QCOMPARE(keys.title(), music.title);
            keys.playPause();
            QTRY_VERIFY(keys.playing());
            QCOMPARE(received().count(QStringLiteral("music PlayPause")), 2);
            music.title = QStringLiteral("Next");
            music.art = QStringLiteral("https://example.org/cover.png");
            music.canControl = false;
            music.invalidateTrack();
            QTRY_COMPARE(keys.title(), music.title);
            QVERIFY(keys.artUrl().isEmpty());
            QVERIFY(!keys.canPlayPause());
            keys.playPause();
        }
        QTRY_COMPARE(keys.title(), video.title);
        QCOMPARE(received().size(), 2);
        video.setStatus(stopped);
        QTRY_VERIFY(!keys.active());
        QVERIFY(keys.title().isEmpty());
    }

    void islandRejectsStaleReplies()
    {
        MediaKeys keys;
        FakePlayer music(QStringLiteral("music"), playing);
        music.title = QStringLiteral("Old");
        FakePlayer hung(QStringLiteral("hung"), stopped);
        hung.stuck = true;
        keys.setEnabled(true);
        QTRY_VERIFY(hung.asked > 0);
        keys.setEnabled(false);
        music.title = QStringLiteral("New");
        music.art = QStringLiteral("file://remote/cover.png");
        keys.setEnabled(true);
        QStringList shown;
        connect(&keys, &MediaKeys::changed, this, [&] { shown.append(keys.title()); });
        QTRY_COMPARE(keys.title(), music.title);
        QCOMPARE(shown, QStringList { music.title });
        QVERIFY(keys.artUrl().isEmpty());
        keys.setEnabled(false);
        QVERIFY(!keys.active());
        QVERIFY(keys.title().isEmpty());
        const int before = music.asked;
        music.setStatus(paused);
        QTest::qWait(50);
        QCOMPARE(music.asked, before);
    }

    void withoutPlayers()
    {
        MediaKeys keys;
        keys.press(QStringLiteral("play-pause"));
        QTest::qWait(100);
        // The key is gone: a player that comes later doesn't get it.
        FakePlayer late(QStringLiteral("late"), paused);
        keys.press(QStringLiteral("next"));
        QTRY_COMPARE(received(), QStringList { QStringLiteral("late Next") });
    }
};

QTEST_GUILESS_MAIN(MediaKeysTest)
#include "mediakeys_test.moc"
