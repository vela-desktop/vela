// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Real QProcess clients with isolated, controllably slow stand-ins for
// nmcli and kdeconnect-cli. No running service is touched.
#include "asyncprocess.h"
#include "fileactions.h"
#include "network.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTimer>

#include <cerrno>
#include <memory>
#include <unistd.h>

namespace {

QString serviceRoot() { return qEnvironmentVariable("VELA_TEST_SERVICES"); }

QByteArray readFile(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

void saveFile(const QString& path, const QByteArray& data)
{
    QSaveFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(data), data.size());
    QVERIFY(file.commit());
}

QJsonObject configuration()
{
    return QJsonDocument::fromJson(readFile(serviceRoot() + "/config.json")).object();
}

void logRequest(const QString& operation, const QStringList& arguments = {})
{
    const QJsonObject record { { "operation", operation }, { "arguments", QJsonArray::fromStringList(arguments) },
        { "pid", qint64(::getpid()) } };
    QFile log(serviceRoot() + "/requests.jsonl");
    if (log.open(QIODevice::WriteOnly | QIODevice::Append)) {
        log.write(QJsonDocument(record).toJson(QJsonDocument::Compact) + '\n');
    }
}

QString operation(const QStringList& args)
{
    if (args.contains("--id-name-only")) {
        return "recipients";
    }
    if (args.contains("show")) {
        return "details";
    }
    if (args.contains("connect") || (args.value(0) == "connection" && args.value(1) == "up")) {
        return "connect";
    }
    if (args.contains("disconnect") || args.contains("down") || args.contains("delete")) {
        return "action";
    }
    if (args.last() == "device") {
        return "devices";
    }
    if (args.last() == "connection") {
        return "known";
    }
    return args.last() == "yes" ? "scan" : "wifi";
}

int fakeService(const QStringList& arguments)
{
    const QString key = operation(arguments);
    // Capture the response before waiting: it can become obsolete in flight.
    const QJsonObject response = configuration().value(key).toObject();
    const QByteArray output = response.value("output").toString().toUtf8();
    logRequest(key, arguments);
    const QString gate = response.value("gate").toString();
    while (!gate.isEmpty() && !QFileInfo::exists(serviceRoot() + '/' + gate)) {
        QThread::msleep(5); // deliberately slow service, in a separate process
    }
    QThread::msleep(response.value("delay").toInt());
    ::write(STDOUT_FILENO, output.constData(), output.size());
    const QByteArray error = response.value("error").toString().toUtf8();
    ::write(STDERR_FILENO, error.constData(), error.size());
    return response.value("code").toInt();
}

} // namespace

class ServiceModels : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_dir;
    std::unique_ptr<Network> m_model;
    QJsonObject m_config;
    QByteArray m_path;
    QProcess m_bus;

    void save() { saveFile(m_dir->filePath("config.json"), QJsonDocument(m_config).toJson()); }
    void response(const QString& key, const QByteArray& output)
    {
        m_config.insert(key, QJsonObject { { "output", QString::fromUtf8(output) } });
        save();
    }
    void option(const QString& key, const QString& name, const QJsonValue& value)
    {
        QJsonObject response = m_config.value(key).toObject();
        response.insert(name, value);
        m_config.insert(key, response);
        save();
    }
    QList<QJsonObject> requests() const
    {
        QList<QJsonObject> records;
        for (const QByteArray& line : readFile(m_dir->filePath("requests.jsonl")).split('\n')) {
            if (!line.isEmpty()) {
                records.append(QJsonDocument::fromJson(line).object());
            }
        }
        return records;
    }
    int count(const QString& operation) const
    {
        int result = 0;
        for (const QJsonObject& record : requests()) {
            result += record.value("operation").toString() == operation;
        }
        return result;
    }
    bool clientsStopped() const
    {
        for (const QJsonObject& record : requests()) {
            if (::kill(record.value("pid").toInt(), 0) == 0) {
                return false;
            }
        }
        return true;
    }
    void makeModel()
    {
        m_model = std::make_unique<Network>();
        QVERIFY(m_model->property("available").toBool());
    }
    void refresh() { m_model->refresh(); }
    QVariantMap cache() const
    {
        QVariantMap result;
        for (const char* property : { "devices", "wifiNetworks" }) {
            result.insert(QString::fromLatin1(property), m_model->property(property));
        }
        return result;
    }
    bool populated() const
    {
        for (const QVariant& value : cache()) {
            if (value.toList().isEmpty()) {
                return false;
            }
        }
        return true;
    }
    void gateReads()
    {
        for (const char* key : { "devices", "details", "known", "wifi" }) {
            option(key, "gate", "release");
        }
    }

private slots:
    void initTestCase()
    {
        // Map Qt's system-bus connection to a private bus, never the real one.
        m_bus.start("dbus-daemon", { "--session", "--nofork", "--print-address=1" });
        QVERIFY(m_bus.waitForStarted());
        QVERIFY2(m_bus.waitForReadyRead(), m_bus.readAllStandardError().constData());
        qputenv("DBUS_SYSTEM_BUS_ADDRESS", m_bus.readAllStandardOutput().trimmed());
    }
    void cleanupTestCase()
    {
        if (m_bus.state() != QProcess::NotRunning) {
            m_bus.kill();
            QVERIFY(m_bus.waitForFinished());
        }
    }
    void init()
    {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        m_path = qgetenv("PATH");
        QVERIFY(QFile::link(QCoreApplication::applicationFilePath(), m_dir->filePath("nmcli")));
        qputenv("PATH", QFile::encodeName(m_dir->path()));
        qputenv("VELA_TEST_SERVICES", QFile::encodeName(m_dir->path()));
        m_config = {};
        response("devices", "eth0:ethernet:connected:Wired\nwlan0:wifi:connected:Home\\:Lab\nlo:loopback:connected:lo\n");
        response("details", "GENERAL.HWADDR:AA\\:BB\nIP4.ADDRESS[1]:192.0.2.2/24\nIP4.GATEWAY:192.0.2.1\nIP4.DNS[1]:192.0.2.53\nIP6.ADDRESS[1]:2001\\:db8\\:\\:1/64\n");
        response("known", "Home\\:Lab:802-11-wireless\n");
        response("wifi", "*:Home\\:Lab:70:WPA2\n:Other:90:--\n");
        response("scan", "*:Home\\:Lab:70:WPA2\n:Other:90:--\n");
    }
    void cleanup()
    {
        m_model.reset();
        QTRY_VERIFY(clientsStopped());
        qputenv("PATH", m_path);
        qunsetenv("VELA_TEST_SERVICES");
        m_dir.reset();
    }

    void delayedRefreshKeepsCacheAndEventLoop()
    {
        makeModel();
        refresh();
        QTRY_VERIFY(populated());
        const QVariantMap before = cache();
        QSignalSpy devices(m_model.get(), &Network::devicesChanged);
        QSignalSpy wifi(m_model.get(), &Network::wifiNetworksChanged);
        saveFile(m_dir->filePath("requests.jsonl"), {});
        gateReads();
        QElapsedTimer elapsed;
        elapsed.start();
        refresh();
        QVERIFY2(elapsed.elapsed() < 250, "opening the panel must not wait for services");
        QCOMPARE(cache(), before);

        int beats = 0;
        QTimer heartbeat;
        connect(&heartbeat, &QTimer::timeout, this, [&] { ++beats; });
        heartbeat.start(5);
        QTRY_VERIFY(beats >= 10);
        QCOMPARE(cache(), before);
        for (int i = 0; i < 20; ++i) {
            refresh(); // bursts become one pending refresh, not twenty
        }
        QCOMPARE(count("devices"), 1);
        saveFile(m_dir->filePath("release"), {});
        QTRY_COMPARE(count("devices"), 2);
        QTRY_COMPARE(count("details"), 4);
        QTRY_VERIFY(clientsStopped());
        QCOMPARE(cache(), before);
        QCOMPARE(devices.count(), 0);
        QCOMPARE(wifi.count(), 0);
        QCOMPARE(m_model->devices().size(), 2);
        QCOMPARE(m_model->devices().first().toMap().value("mac").toString(), QString("AA:BB"));
        QCOMPARE(m_model->wifiNetworks().first().toMap().value("ssid").toString(), QString("Home:Lab"));
        QVERIFY(m_model->wifiNetworks().first().toMap().value("known").toBool());
    }

    void pendingDeviceRefreshDoesNotRepeatWifi()
    {
        makeModel();
        option("devices", "gate", "release-devices");
        refresh();
        QTRY_COMPARE(count("devices"), 1);
        QTRY_VERIFY(!m_model->wifiNetworks().isEmpty());

        // Both Wi-Fi reads finish before the first device query returns.
        response("wifi", "");
        refresh();
        QTRY_VERIFY(m_model->wifiNetworks().isEmpty());
        QCOMPARE(count("devices"), 1);
        QCOMPARE(count("wifi"), 2);

        saveFile(m_dir->filePath("release-devices"), {});
        QTRY_COMPARE(count("devices"), 2);
        QTRY_COMPARE(count("details"), 4);
        QTRY_VERIFY(clientsStopped());
        QCOMPARE(count("wifi"), 2);
        QCOMPARE(count("known"), 2);
    }

    void failedRefreshKeepsCache_data()
    {
        QTest::addColumn<QString>("failure");
        for (const char* failure : { "exit", "invalid", "timeout" }) {
            QTest::newRow(failure) << QString::fromLatin1(failure);
        }
    }
    void failedRefreshKeepsCache()
    {
        QFETCH(QString, failure);
        makeModel();
        refresh();
        QTRY_VERIFY(populated());
        const QVariantMap before = cache();
        const QStringList keys { "devices", "wifi" };
        QSignalSpy devices(m_model.get(), &Network::devicesChanged);
        QSignalSpy wifi(m_model.get(), &Network::wifiNetworksChanged);
        for (const QString& key : keys) {
            if (failure == "exit") {
                option(key, "code", 3);
                option(key, "output", "partial response");
            } else if (failure == "invalid") {
                option(key, "output", "not a valid response");
            } else {
                option(key, "gate", "never-release");
            }
        }
        int beats = 0;
        QTimer heartbeat;
        connect(&heartbeat, &QTimer::timeout, this, [&] { ++beats; });
        heartbeat.start(10);
        refresh();
        // Wait for this batch to consume its configured failure before
        // replacing the responses. A fixed delay races process startup.
        QTRY_COMPARE(count("devices"), 2);
        QTRY_COMPARE(count("wifi"), 2);
        QTRY_COMPARE(count("known"), 2);
        QTRY_VERIFY(clientsStopped());
        QTRY_VERIFY(beats >= 5);
        QCOMPARE(cache(), before);
        QCOMPARE(devices.count(), 0);
        QCOMPARE(wifi.count(), 0);
        // Failed/time-limited requests release their busy state and can retry.
        for (const QString& key : keys) {
            response(key, "");
        }
        refresh();
        QTRY_COMPARE(count("devices"), 3);
        QTRY_COMPARE(count("wifi"), 3);
        QTRY_COMPARE(devices.count(), 1);
        QTRY_COMPARE(wifi.count(), 1);
        QVERIFY(m_model->devices().isEmpty());
        QVERIFY(m_model->wifiNetworks().isEmpty());
    }

    void savedWifiUsesExistingProfileAndFriendlyErrors()
    {
        makeModel();
        auto* network = m_model.get();
        network->refreshWifi();
        QTRY_VERIFY(!network->wifiNetworks().isEmpty());
        auto knownNetwork = [&] {
            for (const QVariant& item : network->wifiNetworks()) {
                const QVariantMap wifi = item.toMap();
                if (wifi.value("ssid").toString() == QStringLiteral("Home:Lab")) {
                    return wifi;
                }
            }
            return QVariantMap();
        };
        QVERIFY(knownNetwork().value("known").toBool());

        // A saved profile without a usable secret must offer a retry instead
        // of displaying raw, potentially localized nmcli implementation text.
        option("connect", "code", 4);
        option("connect", "error",
            "Error: password for '802-11-wireless-security.psk' not provided in passwd-file");
        network->connectWifi("Home:Lab", {});
        QTRY_VERIFY(!network->connectResult().isEmpty());
        QCOMPARE(network->passwordRequiredSsid(), QString("Home:Lab"));
        QVERIFY(!network->connectResult().contains("psk"));
        QVERIFY(!network->connectResult().contains("passwd-file"));
        QCOMPARE(count("connect"), 1);
        auto lastConnectArgs = [&] {
            QJsonArray args;
            for (const QJsonObject& record : requests()) {
                if (record.value("operation").toString() == QStringLiteral("connect")) {
                    args = record.value("arguments").toArray();
                }
            }
            return args;
        };
        const QJsonArray savedArgs = lastConnectArgs();
        QCOMPARE(savedArgs, QJsonArray::fromStringList(
            { "connection", "up", "id", "Home:Lab" }));

        // With a newly entered password, use the explicit credential flow.
        option("connect", "code", 0);
        option("connect", "error", "");
        network->connectWifi("Home:Lab", "example-password");
        QTRY_COMPARE(network->connectResult(), QString("ok"));
        QCOMPARE(network->passwordRequiredSsid(), QString());
        QCOMPARE(count("connect"), 2);
        const QJsonArray retryArgs = lastConnectArgs();
        QCOMPARE(retryArgs, QJsonArray::fromStringList(
            { "device", "wifi", "connect", "Home:Lab", "password", "example-password" }));
    }

    void slowWifiScanKeepsCachedNetworksVisible()
    {
        makeModel();
        auto* network = m_model.get();
        QSignalSpy wifi(network, &Network::wifiNetworksChanged);
        QSignalSpy scanning(network, &Network::scanningChanged);
        option("scan", "gate", "finish-scan");
        network->scan();
        QVERIFY(network->scanning());
        // The slow hardware scan must not hold back cached NetworkManager APs.
        QTRY_VERIFY(!network->wifiNetworks().isEmpty());
        QVERIFY(network->scanning());
        QTRY_COMPARE(count("scan"), 1);
        saveFile(m_dir->filePath("finish-scan"), {});
        QTRY_VERIFY(!network->scanning());
        QTRY_COMPARE(count("wifi"), 2);
        QTRY_COMPARE(count("known"), 2);
        QTRY_VERIFY(clientsStopped());
        QCOMPARE(scanning.count(), 2);
        QCOMPARE(wifi.count(), 1);
        // A saved-profile change alone must still reach the rows.
        response("known", "");
        network->refreshWifi();
        QTRY_COMPARE(wifi.count(), 2);
        QVERIFY(!network->wifiNetworks().constFirst().toMap().value("known").toBool());
    }

    void lateCacheCannotReplaceFasterScan()
    {
        makeModel();
        option("wifi", "gate", "release-cache");
        response("scan", ":Fresh:90:WPA2\n");
        response("known", "Fresh:802-11-wireless\n");
        m_model->scan();
        QTRY_COMPARE(count("wifi"), 1);
        QTRY_VERIFY(!m_model->scanning());
        QTRY_COMPARE(m_model->wifiNetworks().size(), 1);
        QCOMPARE(m_model->wifiNetworks().constFirst().toMap().value("ssid").toString(), QString("Fresh"));

        // The post-scan refresh fails. Keep the hardware result, enriched
        // with the saved profile from the delayed first batch.
        option("wifi", "code", 3);
        saveFile(m_dir->filePath("release-cache"), {});
        QTRY_COMPARE(count("wifi"), 2);
        QTRY_VERIFY(clientsStopped());
        QCOMPARE(m_model->wifiNetworks().size(), 1);
        const auto network = m_model->wifiNetworks().constFirst().toMap();
        QCOMPARE(network.value("ssid").toString(), QString("Fresh"));
        QVERIFY(network.value("known").toBool());
    }

    void scanRequestsWhileBusyShareOneRetry()
    {
        makeModel();
        option("scan", "gate", "release-scan");
        response("wifi", "");
        m_model->scan();
        QTRY_COMPARE(count("scan"), 1);
        for (int i = 0; i < 10; ++i) {
            m_model->scan();
        }
        response("scan", ":New:50:--\n");
        response("wifi", ":New:50:--\n");
        saveFile(m_dir->filePath("release-scan"), {});
        QTRY_VERIFY(!m_model->scanning());
        QCOMPARE(count("scan"), 2);
        QCOMPARE(m_model->wifiNetworks().size(), 1);
        QCOMPARE(m_model->wifiNetworks().constFirst().toMap().value("ssid").toString(), QString("New"));
    }

    void successfulScanSurvivesFailedRetry()
    {
        makeModel();
        QSignalSpy scanning(m_model.get(), &Network::scanningChanged);
        QSignalSpy wifi(m_model.get(), &Network::wifiNetworksChanged);
        response("scan", ":Fresh:90:WPA2\n");
        response("known", "Fresh:802-11-wireless\n");
        option("scan", "gate", "release-first");
        option("wifi", "gate", "release-cache");
        m_model->scan();
        QTRY_COMPARE(count("scan"), 1);
        QTRY_COMPARE(count("wifi"), 1);

        m_model->scan();
        response("scan", ":Rejected:40:--\n");
        option("scan", "gate", "release-retry");
        option("scan", "code", 3);
        option("wifi", "code", 3);
        saveFile(m_dir->filePath("release-first"), {});
        QTRY_COMPARE(count("scan"), 2);
        QVERIFY(m_model->scanning());
        QCOMPARE(scanning.count(), 1);
        QCOMPARE(m_model->wifiNetworks().size(), 1);
        QCOMPARE(m_model->wifiNetworks().constFirst().toMap().value("ssid").toString(), QString("Fresh"));

        // The older cache can supply saved profiles while the retry is busy.
        saveFile(m_dir->filePath("release-cache"), {});
        QTRY_COMPARE(wifi.count(), 2);
        const auto first = m_model->wifiNetworks();
        QCOMPARE(first.size(), 1);
        QCOMPARE(first.constFirst().toMap().value("ssid").toString(), QString("Fresh"));
        QVERIFY(first.constFirst().toMap().value("known").toBool());

        saveFile(m_dir->filePath("release-retry"), {});
        QTRY_VERIFY(!m_model->scanning());
        QTRY_COMPARE(count("wifi"), 2);
        QTRY_COMPARE(count("known"), 2);
        QTRY_VERIFY(clientsStopped());
        QCOMPARE(scanning.count(), 2);
        QCOMPARE(wifi.count(), 2);
        QCOMPARE(count("scan"), 2);
        QCOMPARE(m_model->wifiNetworks(), first);
    }

    void recipientDiscoveryRecovers_data()
    {
        QTest::addColumn<QString>("failure");
        for (const char* failure : { "start", "exit", "timeout" }) {
            QTest::newRow(failure) << QString::fromLatin1(failure);
        }
    }
    void recipientDiscoveryRecovers()
    {
        QFETCH(QString, failure);
        FileActions actions;
        const QString cli = m_dir->filePath("kdeconnect-cli");
        if (failure == "start") {
            // Executable discovery succeeds, but exec cannot find its interpreter.
            saveFile(cli, "#!/missing/vela-test-interpreter\n");
            QVERIFY(QFile::setPermissions(cli, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        } else {
            QVERIFY(QFile::link(QCoreApplication::applicationFilePath(), cli));
            response("recipients", "partial Ignore this row\n");
            if (failure == "timeout") {
                option("recipients", "gate", "never");
            } else {
                option("recipients", "code", 1);
            }
        }
        QVERIFY(actions.canKdeConnect());
        actions.findDevices();
        actions.findDevices();
        QVERIFY(actions.searching());
        QTRY_VERIFY_WITH_TIMEOUT(!actions.searching(), 8000);
        QVERIFY(actions.devices().isEmpty());
        QCOMPARE(count("recipients"), failure == "start" ? 0 : 1);

        if (failure == "start") {
            QVERIFY(QFile::remove(cli));
            QVERIFY(QFile::link(QCoreApplication::applicationFilePath(), cli));
        }
        response("recipients", "device1 My Phone\n");
        actions.findDevices();
        QTRY_VERIFY(!actions.searching());
        QCOMPARE(actions.devices().size(), 1);
        QCOMPARE(actions.devices().constFirst().toMap().value("name").toString(), QString("My Phone"));
        QVERIFY(QFile::remove(cli));
        actions.findDevices();
        QVERIFY(!actions.searching());
        QVERIFY(actions.devices().isEmpty());
    }

    void missingProgramCompletesAndRecovers()
    {
        makeModel();
        refresh();
        QTRY_VERIFY(populated());
        const QVariantMap before = cache();
        QVERIFY(QFile::remove(m_dir->filePath("nmcli")));
        auto* network = m_model.get();
        network->scan();
        QVERIFY(network->scanning());
        network->connectWifi("Home:Lab", {});
        QTRY_VERIFY(!network->scanning());
        QTRY_VERIFY(!network->connectResult().isEmpty());
        QVERIFY(network->connectResult() != "ok");
        QCOMPARE(cache(), before);
        QVERIFY(QFile::link(QCoreApplication::applicationFilePath(), m_dir->filePath("nmcli")));
        network->scan();
        QTRY_VERIFY(!network->scanning());
        network->connectWifi("Home:Lab", {});
        QTRY_COMPARE(network->connectResult(), QString("ok"));
    }

    void destroyingOwnerDoesNotWait()
    {
        gateReads();
        makeModel();
        refresh();
        QTRY_VERIFY(count("devices") > 0);
        QElapsedTimer elapsed;
        elapsed.start();
        m_model.reset();
        QVERIFY2(elapsed.elapsed() < 250, "destroying a model must not wait for slow service processes");
        QTRY_VERIFY(clientsStopped());
    }

    void processTimeoutAndFailedStartupCompleteOnce()
    {
        QObject owner;
        int completions = 0;
        option("devices", "gate", "never-release");
        vela::runProcess(&owner, "nmcli", { "device" }, 80, [&](vela::ProcessResult result) {
            QVERIFY(!result.ok);
            ++completions;
        });
        vela::runProcess(&owner, "missing-executable", {}, 80, [&](vela::ProcessResult result) {
            QVERIFY(!result.ok);
            QVERIFY(!result.error.isEmpty());
            ++completions;
        });
        QTRY_COMPARE(completions, 2);
        QTest::qWait(100);
        QCOMPARE(completions, 2);
        QTRY_VERIFY(clientsStopped());
    }

};

int main(int argc, char* argv[])
{
    const QString program = QFileInfo(QString::fromLocal8Bit(argv[0])).fileName();
    QCoreApplication app(argc, argv);
    if (program == "nmcli" || program == "kdeconnect-cli") {
        return fakeService(app.arguments().mid(1));
    }
    ServiceModels tests;
    return QTest::qExec(&tests, argc, argv);
}

#include "service_models.moc"
