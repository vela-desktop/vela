// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "../artwork.h"
#include "../status.h"

#include <QDBusArgument>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

namespace {

using namespace vela::lock;

class DisplayDevice : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.UPower.Device")
    Q_PROPERTY(bool IsPresent MEMBER present)
    Q_PROPERTY(uint Type MEMBER type)
    Q_PROPERTY(double Percentage MEMBER percent)
    Q_PROPERTY(uint State MEMBER state)
    Q_PROPERTY(qlonglong TimeToEmpty MEMBER remaining)

public:
    bool present = true;
    uint type = 2;
    double percent = 41.7;
    uint state = 2;
    qlonglong remaining = 6900;
};

class LockServices : public QObject {
    Q_OBJECT
private Q_SLOTS:
    void pictures()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QSettings settings(directory.filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
        const QString path = directory.filePath(QStringLiteral("photo.png"));
        QImage photo(200, 80, QImage::Format_RGB32);
        photo.fill(Qt::red);
        QPainter painter(&photo);
        painter.fillRect(QRect(60, 0, 80, 80), Qt::cyan);
        painter.end();
        QVERIFY(photo.save(path));
        qunsetenv("VELA_WALLPAPER");
        QCOMPARE(wallpaperPath(settings), vela::defaults::wallpaper());
        settings.setValue(QStringLiteral("appearance/wallpaper"), path);
        QCOMPARE(wallpaperPath(settings), path);
        const QImage crop = wallpaperFor(path, 40, 40);
        QCOMPARE(crop.size(), QSize(40, 40));
        QCOMPARE(crop.pixelColor(3, 5), QColor(Qt::cyan));
        settings.setValue(QStringLiteral("lock/wallpaper"), QStringLiteral("missing"));
        QCOMPARE(wallpaperPath(settings), QStringLiteral("missing"));
        QVERIFY(!readPicture(vela::defaults::wallpaper(), QSize(40, 40)).isNull());
        QCOMPARE(wallpaperFor(wallpaperPath(settings), 40, 40), wallpaperFor(vela::defaults::wallpaper(), 40, 40));
        qputenv("VELA_WALLPAPER", path.toUtf8());
        QCOMPARE(wallpaperPath(settings), path);
        qunsetenv("VELA_WALLPAPER");
        QVERIFY(!mediaControlsEnabled(settings));
        settings.setValue(QStringLiteral("lock/mediaControls"), QStringLiteral("no"));
        QVERIFY(!mediaControlsEnabled(settings));
        settings.setValue(QStringLiteral("lock/mediaControls"), true);
        QVERIFY(mediaControlsEnabled(settings));
    }

    void artworkLifetime()
    {
        // Queue three requests without running the GUI event loop. Simulate
        // unplugging one screen and changing scale on another before delivery.
        ArtworkLoader loader;
        const QString path = vela::defaults::wallpaper();
        auto removed = loader.request(path, { 160, 90 }, 120);
        auto current = loader.request(path, { 320, 180 }, 120);
        removed.reset();
        current = loader.request(path, { 320, 180 }, 180);
        int deliveries = 0;
        loader.changed = [&](const Artwork& art) {
            QCOMPARE(&art, current.get());
            QCOMPARE(art.sharp.size(), art.size);
            QCOMPARE(art.scale, 180u);
            QCOMPARE(art.blurred.isNull(), deliveries == 0);
            ++deliveries;
        };
        QTRY_COMPARE(deliveries, 2);
        QCOMPARE(current->blurred, blurWallpaper(current->sharp, 180));
        // Destroy the receiver with queued work still pending.
        {
            ArtworkLoader stopped;
            const auto next = stopped.request(path, { 320, 180 }, 150);
            stopped.changed = [](const Artwork&) { QFAIL("delivery after shutdown"); };
        }
        QCoreApplication::processEvents();
    }

    void power()
    {
        QCOMPARE(qgetenv("VELA_TEST_PRIVATE_BUS"), QByteArray("1"));
        QLocale::setDefault(QLocale::c());
        auto bus = QDBusConnection::sessionBus();
        QVERIFY(bus.isConnected());
        const QString path = QStringLiteral("/org/freedesktop/UPower/devices/DisplayDevice");
        const QString service = QStringLiteral("org.freedesktop.UPower");
        DisplayDevice device;
        QVERIFY(bus.registerObject(path, &device, QDBusConnection::ExportAllProperties));
        QVERIFY(bus.registerService(service));
        QVERIFY(bus.registerService(QStringLiteral("org.freedesktop.login1")));
        BatteryMonitor monitor;
        monitor.start(bus);
        QTRY_COMPARE(monitor.reading.text, QStringLiteral("42%  1:55"));
        QVERIFY(!monitor.reading.charging);
        const auto refresh = [&] {
            auto change = QDBusMessage::createSignal(
                path, QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("PropertiesChanged"));
            change << QStringLiteral("org.freedesktop.UPower.Device") << QVariantMap {} << QStringList {};
            QVERIFY(bus.send(change));
        };
        device.state = 1;
        refresh();
        QTRY_VERIFY(monitor.reading.charging);
        QCOMPARE(monitor.reading.text, QStringLiteral("42%"));
        device.present = false;
        refresh();
        QTRY_VERIFY(monitor.reading.text.isEmpty());
        device.present = true;
        device.percent = 67;
        refresh();
        QTRY_COMPARE(monitor.reading.text, QStringLiteral("67%"));
        QVERIFY(bus.unregisterService(service));
        QTRY_VERIFY(monitor.reading.text.isEmpty());

        QSignalSpy sleep(&monitor, &BatteryMonitor::sleepChanged);
        auto wake = QDBusMessage::createSignal(QStringLiteral("/org/freedesktop/login1"),
            QStringLiteral("org.freedesktop.login1.Manager"), QStringLiteral("PrepareForSleep"));
        wake << false;
        QVERIFY(bus.send(wake));
        QTRY_COMPARE(sleep.count(), 1);
        QCOMPARE(sleep.first().first().toBool(), false);
    }
};

} // namespace

QTEST_GUILESS_MAIN(LockServices)
#include "test_lock_services.moc"
