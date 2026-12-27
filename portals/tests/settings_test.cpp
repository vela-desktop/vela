// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "settings.h"

#include <QDBusConnectionInterface>
#include <QDBusMetaType>
#include <QDir>
#include <QProcess>
#include <QSaveFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace vela::portal;

namespace {
constexpr QLatin1StringView service("org.freedesktop.impl.portal.desktop.vela.apps");
constexpr QLatin1StringView object("/org/freedesktop/portal/desktop");
constexpr QLatin1StringView iface("org.freedesktop.impl.portal.Settings");
constexpr QLatin1StringView appearance("org.freedesktop.appearance");

bool replace(const QString& path, const QByteArray& data)
{
    QSaveFile file(path);
    return QDir().mkpath(QFileInfo(path).path()) && file.open(QIODevice::WriteOnly) && file.write(data) == data.size()
        && file.commit();
}

QDBusMessage invoke(const QString& name, const QVariantList& arguments)
{
    auto call = QDBusMessage::createMethodCall(service, object, iface, name);
    call.setArguments(arguments);
    return QDBusConnection::sessionBus().call(call, QDBus::Block, 3000);
}

Namespaces all(const QStringList& patterns)
{
    const auto reply = invoke(QStringLiteral("ReadAll"), { patterns });
    if (reply.signature() != QLatin1String("a{sa{sv}}")) {
        QTest::qFail("ReadAll did not return a{sa{sv}}", __FILE__, __LINE__);
        return {};
    }
    return qdbus_cast<Namespaces>(reply.arguments().constFirst());
}

QVariant readKey(const QString& key)
{
    const auto reply = invoke(QStringLiteral("Read"), { QString(appearance), key });
    if (reply.signature() != QLatin1String("v")) {
        QTest::qFail("Read did not return a variant", __FILE__, __LINE__);
        return {};
    }
    return reply.arguments().constFirst().value<QDBusVariant>().variant();
}

QColor accent()
{
    auto rgb = qdbus_cast<Accent>(readKey(QStringLiteral("accent-color")));
    return QColor::fromRgbF(rgb.red, rgb.green, rgb.blue);
}
} // namespace

class SettingsTest : public QObject {
    Q_OBJECT

signals:
    void changed(const QString& scope, const QString& key, const QDBusVariant& value);

private slots:
    void initTestCase()
    {
        QVERIFY(qEnvironmentVariableIntValue("VELA_TEST_PRIVATE_BUS"));
        QVERIFY(m_home.isValid());
        qDBusRegisterMetaType<Accent>();
        qDBusRegisterMetaType<Namespaces>();
        auto bus = QDBusConnection::sessionBus();
        QVERIFY(bus.isConnected());
        QVERIFY(!bus.interface()->isServiceRegistered(service).value());
        auto env = QProcessEnvironment::systemEnvironment();
        for (const auto* key : { "HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_DATA_HOME", "XDG_STATE_HOME" }) {
            env.insert(QString::fromLatin1(key), m_home.path());
        }
        env.insert(QStringLiteral("XDG_CURRENT_DESKTOP"), QStringLiteral("Other:NotVela"));
        env.remove(QStringLiteral("WAYLAND_DISPLAY"));
        env.remove(QStringLiteral("DISPLAY"));
        m_backend.setProcessEnvironment(env);
        m_backend.setProcessChannelMode(QProcess::ForwardedChannels);
        m_backend.start(QStringLiteral(VELA_PORTAL_BINARY), {});
        QVERIFY(m_backend.waitForFinished());
        QCOMPARE(m_backend.exitCode(), 1);
        env.insert(QStringLiteral("XDG_CURRENT_DESKTOP"), QStringLiteral("Vela:KDE"));
        m_backend.setProcessEnvironment(env);
        m_backend.start(QStringLiteral(VELA_PORTAL_BINARY), {});
        QTRY_VERIFY(bus.interface()->isServiceRegistered(service).value());
        QVERIFY(bus.connect(service, object, iface, QStringLiteral("SettingChanged"), this,
            SIGNAL(changed(QString, QString, QDBusVariant))));
    }

    void contract()
    {
        for (const auto& pattern :
            { QStringList(), QStringList { QString() }, QStringList { "*" }, QStringList { appearance },
                QStringList { "org.freedesktop.*" }, QStringList { "unrelated", "org.*" } }) {
            const auto group = all(pattern);
            QCOMPARE(group.size(), 1);
            const auto keys = group.value(appearance);
            QCOMPARE(keys.size(), 5);
            const auto placement = QStringLiteral("button-placement");
            QCOMPARE(keys.value(placement).value<QDBusArgument>().currentSignature(), "(asas)");
            using Buttons = std::pair<QStringList, QStringList>;
            const auto buttons = qdbus_cast<Buttons>(readKey(placement));
            QVERIFY(buttons.first.isEmpty());
            QCOMPARE(buttons.second, (QStringList { "minimize", "maximize", "close" }));
            for (const auto* key : { "color-scheme", "contrast", "reduced-motion" }) {
                const auto name = QString::fromLatin1(key);
                QCOMPARE(keys.value(name).typeId(), QMetaType::UInt);
                QCOMPARE(readKey(name), keys.value(name));
            }
            QCOMPARE(keys.value(QStringLiteral("accent-color")).value<QDBusArgument>().currentSignature(), "(ddd)");
        }
        QVERIFY(all({ "other.*", "org.freedesktop.a*", "org.freedesktop.appearance.*" }).isEmpty());
        for (const auto& args : { QVariantList { appearance, "unknown" }, QVariantList { "other", "contrast" } }) {
            const auto reply = invoke(QStringLiteral("Read"), args);
            QCOMPARE(reply.type(), QDBusMessage::ErrorMessage);
            QCOMPARE(reply.errorName(), "org.freedesktop.portal.Error.NotFound");
        }
    }

    void tracksApplications()
    {
        const auto preferences = m_home.filePath("Vela/vela-shell.conf");
        const auto config = m_home.filePath("vela/vela.conf");
        const auto file = m_home.filePath("vela/themes/portal-look.conf");
        QSignalSpy changes(this, &SettingsTest::changed);
        QVERIFY(replace(preferences, "[appearance]\nshellTheme=light\n"));
        QTest::qWait(240);
        QCOMPARE(changes.size(), 0);
        QVERIFY(replace(preferences, "[appearance]\nappTheme=light\naccent=#123456\n"));
        QTRY_COMPARE(changes.size(), 2);
        QCOMPARE(readKey("color-scheme").toUInt(), 2u);
        QCOMPARE(accent(), QColor(0x123456));
        QVERIFY(replace(config, "animation-effects=no\ntheme=portal-look\n"));
        QTRY_COMPARE(changes.size(), 3);
        QCOMPARE(changes.last().at(0).toString(), appearance);
        QCOMPARE(changes.last().at(1).toString(), "reduced-motion");
        QCOMPARE(changes.last().at(2).value<QDBusVariant>().variant(), QVariant(1u));
        QVERIFY(replace(file, "schema-version=1\nlight.accent=#998877\n"));
        QTRY_COMPARE(accent(), QColor(0x998877));
        QVERIFY(replace(file, "schema-version=1\ninherits=missing\naccent=#abcdef\n"));
        QTest::qWait(240);
        QCOMPARE(accent(), QColor(0x998877));
        QVERIFY(replace(file, "schema-version=1\ncolor-source=wallpaper\n"));
        QTRY_COMPARE(accent(), QColor(0x123456));
        QVERIFY(replace(m_home.filePath("vela/wallpaper-color"), "#00aabb\n"));
        QTRY_COMPARE(accent(), QColor(0x00aabb));
        QVERIFY(replace(config, "animation-effects=no\ntheme=portal-look\nlanguage=it\n"));
        QTest::qWait(240);
        QCOMPARE(changes.size(), 6);
    }

    void cleanupTestCase()
    {
        if (m_backend.state() != QProcess::NotRunning) {
            m_backend.terminate();
            QVERIFY(m_backend.waitForFinished(5000));
        }
    }

private:
    QTemporaryDir m_home;
    QProcess m_backend;
};

QTEST_GUILESS_MAIN(SettingsTest)
#include "settings_test.moc"
#include <utility>
