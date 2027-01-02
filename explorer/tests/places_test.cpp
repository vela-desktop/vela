// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Unit tests for Places: Quick Access persistence, Favorites batch check,
// async recent files (recently-used.xbel), media folder detection, UDisks2
// signal debouncing and multi-partition eject on a private D-Bus session.

#include "picker.h"
#include "places.h"

#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusContext>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>
#include <algorithm>

using ManagedObjects = QMap<QDBusObjectPath, QMap<QString, QVariantMap>>;
Q_DECLARE_METATYPE(ManagedObjects)

namespace {

void writeFile(const QString& path, const QByteArray& content)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(file.write(content), content.size());
}

class FakeObjectManager : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.DBus.ObjectManager")

public:
    int calls = 0;
    bool firstMounted = true;

public Q_SLOTS:
    Q_SCRIPTABLE ManagedObjects GetManagedObjects()
    {
        ++calls;
        ManagedObjects objects;
        const QDBusObjectPath drivePath(QStringLiteral("/org/freedesktop/UDisks2/drives/usb0"));
        const QDBusObjectPath p1Path(QStringLiteral("/org/freedesktop/UDisks2/block_devices/sdb1"));
        const QDBusObjectPath p2Path(QStringLiteral("/org/freedesktop/UDisks2/block_devices/sdb2"));

        objects[drivePath][QStringLiteral("org.freedesktop.UDisks2.Drive")] = {
            { QStringLiteral("Removable"), true },
            { QStringLiteral("Ejectable"), true },
            { QStringLiteral("CanPowerOff"), true },
            { QStringLiteral("ConnectionBus"), QStringLiteral("usb") },
        };

        auto addPartition = [&](const QDBusObjectPath& obj, const QByteArray& dev, const QByteArray& mountPoint) {
            objects[obj][QStringLiteral("org.freedesktop.UDisks2.Block")] = {
                { QStringLiteral("PreferredDevice"), dev + '\0' },
                { QStringLiteral("Device"), dev + '\0' },
                { QStringLiteral("Drive"), QVariant::fromValue(drivePath) },
                { QStringLiteral("IdUsage"), QStringLiteral("filesystem") },
                { QStringLiteral("HintIgnore"), false },
                { QStringLiteral("Size"), qulonglong(1024 * 1024 * 1024) },
            };
            objects[obj][QStringLiteral("org.freedesktop.UDisks2.Filesystem")] = {
                { QStringLiteral("MountPoints"), QVariant::fromValue(QList<QByteArray> { mountPoint + '\0' }) },
            };
        };
        addPartition(p1Path, "/dev/vela-fake-sdb1", "/run/media/test/p1");
        addPartition(p2Path, "/dev/vela-fake-sdb2", "/run/media/test/p2");
        if (!firstMounted) {
            objects[p1Path][QStringLiteral("org.freedesktop.UDisks2.Filesystem")][QStringLiteral("MountPoints")] =
                QVariant::fromValue(QList<QByteArray> {});
        }
        return objects;
    }
};

class FakeFilesystem : public QObject, protected QDBusContext {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.UDisks2.Filesystem")

public:
    explicit FakeFilesystem(QString id, QStringList* log, QObject* parent = nullptr)
        : QObject(parent)
        , m_id(std::move(id))
        , m_log(log)
    {
    }
    bool busy = false;
    QString mountPath;
    bool dismissed = false;

public Q_SLOTS:
    Q_SCRIPTABLE QString Mount(const QVariantMap&)
    {
        m_log->append(QStringLiteral("mount:") + m_id);
        if (dismissed) {
            sendErrorReply(QStringLiteral("org.freedesktop.UDisks2.Error.NotAuthorizedDismissed"), QString());
            return {};
        }
        return mountPath;
    }

    Q_SCRIPTABLE void Unmount(const QVariantMap&)
    {
        m_log->append(QStringLiteral("unmount:") + m_id);
        if (busy) {
            sendErrorReply(
                QStringLiteral("org.freedesktop.UDisks2.Error.DeviceBusy"), QStringLiteral("Target is busy"));
        }
    }

private:
    QString m_id;
    QStringList* m_log;
};

class FakeDrive : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.UDisks2.Drive")

public:
    explicit FakeDrive(QStringList* log, QObject* parent = nullptr)
        : QObject(parent)
        , m_log(log)
    {
    }

public Q_SLOTS:
    Q_SCRIPTABLE void PowerOff(const QVariantMap&) { m_log->append(QStringLiteral("poweroff")); }
    Q_SCRIPTABLE void Eject(const QVariantMap&) { m_log->append(QStringLiteral("eject")); }

private:
    QStringList* m_log;
};

} // namespace

class PlacesTest : public QObject {
    Q_OBJECT

    QTemporaryDir m_home;
    bool m_hasPrivateBus = false;

private slots:
    void initTestCase()
    {
        QVERIFY(m_home.isValid());
        qputenv("XDG_CONFIG_HOME", m_home.filePath(QStringLiteral("config")).toUtf8());
        qputenv("XDG_DATA_HOME", m_home.filePath(QStringLiteral("data")).toUtf8());
        qputenv("XDG_CACHE_HOME", m_home.filePath(QStringLiteral("cache")).toUtf8());
        QCoreApplication::setOrganizationName(QStringLiteral("Vela"));
        QCoreApplication::setApplicationName(QStringLiteral("vela-files"));

        qDBusRegisterMetaType<ManagedObjects>();
        qDBusRegisterMetaType<QList<QByteArray>>();
        // Point Qt's systemBus() at the private dbus-run-session bus so UDisks2
        // tests never touch the host's real system bus or physical drives.
        const QByteArray sessionBus = qgetenv("DBUS_SESSION_BUS_ADDRESS");
        if (!sessionBus.isEmpty() && !sessionBus.contains("/nonexistent")) {
            qputenv("DBUS_SYSTEM_BUS_ADDRESS", sessionBus);
            m_hasPrivateBus = QDBusConnection::systemBus().isConnected();
        }
    }

    void quickAccessPinUnpinPersists()
    {
        const QString folder = m_home.filePath(QStringLiteral("projects"));
        QVERIFY(QDir().mkpath(folder));

        Places places;
        QVERIFY(!places.isPinned(folder));
        places.pin(folder);
        QVERIFY(places.isPinned(folder));

        Places reloaded;
        QVERIFY(reloaded.isPinned(folder));

        reloaded.unpin(folder);
        QVERIFY(!reloaded.isPinned(folder));
    }

    void favoritesAndBatchAllFavorites()
    {
        const QString a = m_home.filePath(QStringLiteral("docs/a.txt"));
        const QString b = m_home.filePath(QStringLiteral("docs/b.txt"));
        writeFile(a, "a");
        writeFile(b, "b");

        Places places;
        QSignalSpy changed(&places, &Places::favoritesChanged);
        QVERIFY(!places.allFavorites({ a, b }));
        places.setFavorites({ a }, true);
        QVERIFY(places.allFavorites({ a }));
        QVERIFY(!places.allFavorites({ a, b }));

        changed.clear();
        places.setFavorites({ b, a, b }, true);
        QCOMPARE(changed.size(), 1);
        QVERIFY(places.allFavorites({ a, b }));
        const auto favorites = places.favorites();
        QCOMPARE(favorites.size(), 2);
        QCOMPARE(favorites.first().toMap().value(QStringLiteral("path")).toString(), b);
        QCOMPARE(favorites.last().toMap().value(QStringLiteral("path")).toString(), a);

        places.setFavorites(QStringList(), false);
        QCOMPARE(changed.size(), 1);
        // Another settings writer can remove both before the Files menu dispatches.
        Places other;
        other.setFavorites({ a, b }, false);
        places.setFavorites({ a, b }, false);
        QCOMPARE(changed.size(), 2);
        QVERIFY(places.favorites().isEmpty());
        QVERIFY(!places.allFavorites({ a, b }));
        QVERIFY(!places.allFavorites({}));
    }

    void oneNotificationForALargeSelection()
    {
        Places places;
        QStringList paths;
        for (int i = 0; i < 100; ++i) {
            paths.append(m_home.filePath(QStringLiteral("many/%1.txt").arg(i)));
        }
        QSignalSpy changed(&places, &Places::favoritesChanged);
        places.setFavorites(paths, true);
        QCOMPARE(changed.size(), 1);
        QVERIFY(places.allFavorites(paths));
        places.setFavorites(paths, false);
        QCOMPARE(changed.size(), 2);
        QVERIFY(!places.allFavorites(paths));
    }

    void recentFilesAsyncRefresh()
    {
        const QString f1 = m_home.filePath(QStringLiteral("files/older.txt"));
        const QString f2 = m_home.filePath(QStringLiteral("files/newer.txt"));
        const QString dir = m_home.filePath(QStringLiteral("files/subfolder"));
        writeFile(f1, "1");
        writeFile(f2, "2");
        QVERIFY(QDir().mkpath(dir));

        const QString xbel = m_home.filePath(QStringLiteral("data/recently-used.xbel"));
        const QByteArray xml =
            QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                           "<xbel version=\"1.0\">\n"
                           "  <bookmark href=\"%1\" modified=\"2026-12-01T10:00:00Z\"/>\n"
                           "  <bookmark href=\"%2\" modified=\"2026-12-05T10:00:00Z\"/>\n"
                           "  <bookmark href=\"%3\" modified=\"2026-12-06T10:00:00Z\"/>\n"
                           "  <bookmark href=\"file:///nonexistent/missing.txt\" modified=\"2026-12-07T10:00:00Z\"/>\n"
                           "</xbel>\n")
                .arg(QUrl::fromLocalFile(f1).toString(), QUrl::fromLocalFile(f2).toString(),
                    QUrl::fromLocalFile(dir).toString())
                .toUtf8();
        writeFile(xbel, xml);

        Places places;
        QSignalSpy spy(&places, &Places::recentChanged);
        places.refreshRecent(40);
        QVERIFY(spy.wait(5000));
        const QVariantList recent = places.recent();
        QCOMPARE(recent.size(), 2);
        QCOMPARE(recent.at(0).toMap().value(QStringLiteral("path")).toString(), f2);
        QCOMPARE(recent.at(1).toMap().value(QStringLiteral("path")).toString(), f1);
    }

    void mediaFolderDetectionUsesXdgLocations()
    {
        Places places;
        const QString pictures = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
        if (!pictures.isEmpty() && pictures != QDir::homePath()) {
            QVERIFY(places.isMediaFolder(pictures));
        }
        const QString videos = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
        if (!videos.isEmpty() && videos != QDir::homePath()) {
            QVERIFY(places.isMediaFolder(videos));
        }
        QVERIFY(!places.isMediaFolder(m_home.path()));
        QVERIFY(!places.isMediaFolder(QString()));
    }

    void chooserMountsOnlyAfterActivation()
    {
        if (!m_hasPrivateBus) {
            QSKIP("Private D-Bus session not available");
        }
        const auto service = QStringLiteral("org.freedesktop.UDisks2");
        const auto root = QStringLiteral("/org/freedesktop/UDisks2");
        const auto volume = root + QStringLiteral("/block_devices/sdb1");
        QDBusConnection bus = QDBusConnection::systemBus();
        QVERIFY(bus.registerService(service));
        auto cleanup = qScopeGuard([&] {
            bus.unregisterObject(volume);
            bus.unregisterObject(root);
            bus.unregisterService(service);
        });
        QTemporaryDir usb;
        QVERIFY(usb.isValid());
        QStringList log;
        FakeObjectManager devices;
        devices.firstMounted = false;
        FakeFilesystem drive(QStringLiteral("sdb1"), &log);
        drive.mountPath = usb.path();
        QVERIFY(bus.registerObject(root, &devices, QDBusConnection::ExportScriptableSlots));
        QVERIFY(bus.registerObject(volume, &drive, QDBusConnection::ExportScriptableSlots));
        Places places(nullptr, Places::Use::Picker);
        const auto listed = [&] {
            const auto drives = places.drives();
            return std::any_of(drives.begin(), drives.end(), [&](const QVariant& item) {
                return item.toMap().value(QStringLiteral("volume")).toString() == volume;
            });
        };
        QTRY_VERIFY(listed());
        vela::files::Picker picker({ { "method", "OpenFile" }, { "folder", m_home.path() } });
        connect(&picker, &vela::files::Picker::mountRequested, &places, &Places::mount);
        connect(&places, &Places::mounted, &picker, &vela::files::Picker::mounted);
        picker.begin();
        QTRY_COMPARE(picker.folder()->path(), m_home.path());
        QVERIFY(log.isEmpty());
        drive.dismissed = true;
        picker.openVolume(volume);
        QTRY_VERIFY(!picker.busy());
        QCOMPARE(log, QStringList { "mount:sdb1" });
        QVERIFY(picker.error().isEmpty());
        QCOMPARE(picker.folder()->path(), m_home.path());
        drive.dismissed = false;
        picker.openVolume(volume);
        QTRY_COMPARE(picker.folder()->path(), usb.path());
        QCOMPARE(log, (QStringList { "mount:sdb1", "mount:sdb1" }));
    }

    void udisksDebounceAndMultiPartitionEject()
    {
        if (!m_hasPrivateBus) {
            QSKIP("Private D-Bus session not available");
        }
        QDBusConnection bus = QDBusConnection::systemBus();
        QVERIFY(bus.registerService(QStringLiteral("org.freedesktop.UDisks2")));

        QStringList log;
        FakeObjectManager manager;
        FakeFilesystem p1(QStringLiteral("sdb1"), &log);
        FakeFilesystem p2(QStringLiteral("sdb2"), &log);
        FakeDrive drive(&log);

        QVERIFY(bus.registerObject(
            QStringLiteral("/org/freedesktop/UDisks2"), &manager, QDBusConnection::ExportScriptableSlots));
        QVERIFY(bus.registerObject(QStringLiteral("/org/freedesktop/UDisks2/block_devices/sdb1"), &p1,
            QDBusConnection::ExportScriptableSlots));
        QVERIFY(bus.registerObject(QStringLiteral("/org/freedesktop/UDisks2/block_devices/sdb2"), &p2,
            QDBusConnection::ExportScriptableSlots));
        QVERIFY(bus.registerObject(
            QStringLiteral("/org/freedesktop/UDisks2/drives/usb0"), &drive, QDBusConnection::ExportScriptableSlots));

        {
            Places places;
            QTRY_VERIFY(manager.calls >= 1);
            // Wait for initial async readVolumes() to finish and subscribe to signals.
            QTest::qWait(50);
            const int beforeBurst = manager.calls;

            // Burst of 10 UDisks2 PropertiesChanged signals must coalesce into 1 refresh.
            for (int i = 0; i < 10; ++i) {
                QDBusMessage sig =
                    QDBusMessage::createSignal(QStringLiteral("/org/freedesktop/UDisks2/block_devices/sdb1"),
                        QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("PropertiesChanged"));
                sig << QStringLiteral("org.freedesktop.UDisks2.Block") << QVariantMap {} << QStringList {};
                bus.send(sig);
                QTest::qWait(10);
            }
            QTRY_VERIFY_WITH_TIMEOUT(manager.calls > beforeBurst, 2000);
            QTest::qWait(400);
            QCOMPARE(manager.calls, beforeBurst + 1);

            // Ejecting one partition must unmount BOTH sibling partitions before PowerOff.
            QSignalSpy ejectedSpy(&places, &Places::ejected);
            places.eject(QStringLiteral("/dev/vela-fake-sdb1"));
            QVERIFY(ejectedSpy.wait(3000));
            QCOMPARE(ejectedSpy.first().at(0).toString(), QString());
            QCOMPARE(log,
                (QStringList {
                    QStringLiteral("unmount:sdb1"),
                    QStringLiteral("unmount:sdb2"),
                    QStringLiteral("poweroff"),
                }));

            // If a sibling partition is busy, eject must fail cleanly and never power off.
            log.clear();
            ejectedSpy.clear();
            p2.busy = true;
            places.eject(QStringLiteral("/dev/vela-fake-sdb1"));
            QVERIFY(ejectedSpy.wait(3000));
            QVERIFY(!ejectedSpy.first().at(0).toString().isEmpty());
            QCOMPARE(log, (QStringList { QStringLiteral("unmount:sdb1"), QStringLiteral("unmount:sdb2") }));
        }

        bus.unregisterObject(QStringLiteral("/org/freedesktop/UDisks2"));
        bus.unregisterObject(QStringLiteral("/org/freedesktop/UDisks2/block_devices/sdb1"));
        bus.unregisterObject(QStringLiteral("/org/freedesktop/UDisks2/block_devices/sdb2"));
        bus.unregisterObject(QStringLiteral("/org/freedesktop/UDisks2/drives/usb0"));
        bus.unregisterService(QStringLiteral("org.freedesktop.UDisks2"));
    }
};

QTEST_MAIN(PlacesTest)
#include "places_test.moc"
