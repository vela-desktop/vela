// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Settings' Preferences (src/preferences.h), Personalization's choices that
// live in vela-shell.conf: what they read, the keys they write, when they
// say they changed. Everything is in a directory of its own (the XDG
// directories, the runtime directory with no compositor's socket in it), and
// appearance commands use private helpers. No host configuration or live
// compositor is used.

#include "defaults.h"
#include "kdeconfig.h"
#include "language.h"
#include "controls.h"
#include "controlsregistration.h"
#include "dates.h"
#include "lockpreview.h"
#include "preferences.h"
#include "privatehome.h"
#include "undervalgrind.h"

#include <unistd.h>
#include <utility>
#include <algorithm>

#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QIcon>
#include <QImage>
#include <QProcess>
#include <QSaveFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QDBusConnection>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QMetaProperty>
#include <QPalette>
#include <QTextStream>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScopedPointer>
#include <QScopedValueRollback>
#include <QtQml/qqmlextensionplugin.h>
#include <QSettings>
#include <QScopeGuard>
#include <QDateTime>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QtEndian>
#include <QTemporaryDir>
#include <QTest>
#include <QThreadPool>
#include <QUrl>

Q_IMPORT_QML_PLUGIN(Vela_ControlsPlugin)

using namespace vela::test;

// A file in place of the configuration directory blocks writes even on
// root CI runners. Keep the saved directory for restart/recovery assertions.
class BlockedDirectory {
public:
    explicit BlockedDirectory(QString path = QFileInfo(confPath()).absolutePath())
        : m_path(std::move(path)), m_backup(m_path + QStringLiteral("-saved")) {}
    ~BlockedDirectory() { restore(); }
    bool block()
    {
        if (!QDir().rename(m_path, m_backup)) return false;
        m_blocked = true;
        QFile blocker(m_path);
        return blocker.open(QIODevice::WriteOnly) && blocker.write("blocked\n") == 8;
    }
    bool restore()
    {
        if (!m_blocked) return true;
        if (!QFile::remove(m_path) || !QDir().rename(m_backup, m_path)) return false;
        m_blocked = false;
        return true;
    }
private:
    QString m_path;
    QString m_backup;
    bool m_blocked = false;
};

// The compositor's command socket (sendToCompositor()), in the private
// runtime directory: the lines Settings sends.
class CompositorSocket {
public:
    CompositorSocket()
    {
        const QString path = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation)
            + QStringLiteral("/vela-") + qEnvironmentVariable("WAYLAND_DISPLAY", QStringLiteral("wayland-0"))
            + QStringLiteral(".sock");
        QLocalServer::removeServer(path);
        m_listening = m_server.listen(path);
        QObject::connect(&m_server, &QLocalServer::newConnection, &m_server, [this] {
            while (QLocalSocket* client = m_server.nextPendingConnection()) {
                QObject::connect(
                    client, &QLocalSocket::readyRead, client, [this, client] { m_received += client->readAll(); });
                QObject::connect(client, &QLocalSocket::disconnected, client, &QObject::deleteLater);
            }
        });
    }
    bool listening() const { return m_listening; }
    // What arrived so far, a line per command.
    QByteArrayList commands()
    {
        QCoreApplication::processEvents();
        QByteArrayList lines = m_received.split('\n');
        lines.removeAll(QByteArray());
        return lines;
    }
    void clear() { m_received.clear(); }

private:
    QLocalServer m_server;
    QByteArray m_received;
    bool m_listening = false;
};

// The user's systemd manager on the test's own bus: what Settings asks it to
// set in the session's environment.
class FakeSystemd : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.systemd1.Manager")
public:
    QStringList environment;
public slots:
    void SetEnvironment(const QStringList& assignments) { environment += assignments; }
};

// TaskbarPage opens without looking for a notification area on the bus.
class EmptyTray : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList items READ items CONSTANT)
public:
    QVariantList items() const { return {}; }
    Q_INVOKABLE void ensureStarted() { }
};

class PreferencesTest : public QObject {
    Q_OBJECT

    static QVariant saved(const QString& key)
    {
        QSettings settings(confPath(), QSettings::IniFormat);
        return settings.value(key);
    }
    static void write(const QByteArray& text)
    {
        QVERIFY(writeFile(QStringLiteral("config/Vela/vela-shell.conf"), text));
    }
    static QString makeFile(const QString& name)
    {
        const QString path = home().filePath(name);
        paint(path, Qt::red);
        return path;
    }

    // A separate process cannot see QSettings' shared in-process cache.
    static void expectFreshShell(const QVariantMap& expected, const QStringList& absent = {})
    {
        QProcess reader;
        reader.start(QCoreApplication::applicationFilePath(), { QStringLiteral("--read-shell") });
        QVERIFY(reader.waitForFinished(5000));
        QCOMPARE(reader.exitStatus(), QProcess::NormalExit);
        QCOMPARE(reader.exitCode(), 0);
        const QJsonObject values = QJsonDocument::fromJson(reader.readAllStandardOutput()).object();
        for (auto it = expected.cbegin(); it != expected.cend(); ++it) {
            QVERIFY(values.contains(it.key()));
            const QVariant actual = values.value(it.key()).toVariant();
            // INI keeps booleans and one-element string lists as strings;
            // apply the same type conversion as the consuming preferences.
            if (it.value().metaType().id() == QMetaType::Bool) {
                QCOMPARE(actual.toBool(), it.value().toBool());
            } else if (it.value().metaType().id() == QMetaType::QStringList) {
                QCOMPARE(actual.toStringList(), it.value().toStringList());
            } else {
                QCOMPARE(values.value(it.key()), QJsonValue::fromVariant(it.value()));
            }
        }
        for (const QString& key : absent) {
            QVERIFY(!values.contains(key));
        }
    }

    // Values written before the config path was blocked must stay put.
    static void expectRejectedChanges(Preferences& prefs)
    {
        prefs.setNightTemperature(3000);
        QCOMPARE(prefs.nightTemperature(), 4500);
        prefs.setTearing(true);
        QVERIFY(!prefs.tearing());
        prefs.setVrr(QStringLiteral("always"));
        QCOMPARE(prefs.vrr(), QStringLiteral("never"));
        prefs.setDirectScanout(QStringLiteral("auto"));
        QCOMPARE(prefs.directScanout(), QStringLiteral("no"));
        prefs.setMagnifierStep(200);
        QCOMPARE(prefs.magnifierStep(), 150);
        prefs.setColorFilter(false);
        QVERIFY(prefs.colorFilter());
        prefs.setStickyKeys(false);
        QVERIFY(prefs.stickyKeys());
        prefs.setAnimationEffects(true);
        QVERIFY(!prefs.animationEffects());
        prefs.setMouseSpeed(3);
        QCOMPARE(prefs.mouseSpeed(), 12);
        prefs.setTouchpad(true);
        QVERIFY(!prefs.touchpad());
    }

private slots:
    void interfaceLanguages()
    {
        using namespace vela::language;
        const QStringList codes { QStringLiteral("en"), QStringLiteral("pt"), QStringLiteral("fr"),
            QStringLiteral("es_ES"), QStringLiteral("de") };
        const QLocale spain(QStringLiteral("es_ES"));
        const QStringList european { QStringLiteral("en"), QStringLiteral("es_150"), QStringLiteral("es") };
        QCOMPARE(systemLanguage(spain, european), QStringLiteral("es_150"));
        QCOMPARE(systemLanguage(spain, european + codes), QStringLiteral("es_ES"));
        QCOMPARE(systemLanguage(spain, { QStringLiteral("es-150") }), QStringLiteral("es-150"));
        QCOMPARE(systemLanguage(QLocale(QStringLiteral("es_MX")), european), QStringLiteral("es"));
        QCOMPARE(systemLanguage(QLocale(QStringLiteral("es_AR")), { QStringLiteral("es_150") }), QStringLiteral("en"));
        QCOMPARE(systemLanguage(QLocale(QStringLiteral("fr_CA")), codes), QStringLiteral("fr"));
        QCOMPARE(systemLanguage(QLocale(QStringLiteral("de_AT")), codes), QStringLiteral("de"));
        QCOMPARE(systemLanguage(QLocale(QStringLiteral("pt_BR")), codes), QStringLiteral("pt"));
        QCOMPARE(systemLanguage(QLocale(QStringLiteral("pt_PT")), codes), QStringLiteral("en"));
        QCOMPARE(localeFor(QStringLiteral("es_ES")).territory(), QLocale::Spain);
        QCOMPARE(inRegion(QLocale::English, QLocale::UnitedStates).name(), QStringLiteral("en_US"));
        QCOMPARE(inRegion(QLocale::English, QLocale::Italy).name(), QStringLiteral("en_IT"));
        QCOMPARE(inRegion(QLocale::English, QLocale::Russia).name(), QStringLiteral("en_001"));
        QCOMPARE(inRegion(QLocale::English, QLocale::AnyTerritory).name(), QStringLiteral("en_US"));
        QCOMPARE(inRegion(QLocale::Italian, QLocale::UnitedStates).name(), QStringLiteral("it_IT"));

        Preferences prefs;
        QStringList listed;
        const QVariantList entries = prefs.languages();
        for (const QVariant& entry : entries) {
            const QVariantMap item = entry.toMap();
            QVERIFY(!item.value(QStringLiteral("text")).toString().isEmpty());
            listed.append(item.value(QStringLiteral("code")).toString());
        }
        QCOMPARE(listed, available());
        QCOMPARE(listed.count(QStringLiteral("en")), 1);
    }

    void legacyLanguageFallbacks()
    {
        // Qt 6.7 and 6.8 return these lists without generic truncations.
        const auto choose = [](const QStringList& tags, const QStringList& codes) {
            return vela::language::languageForTags(vela::language::withLanguageFallbacks(tags), codes);
        };
        const QStringList codes { "de", "fr", "it", "es", "pt", "zh", "zh_Hant" };
        QCOMPARE(choose({ "de-Latn-AT", "de-AT" }, codes), "de");
        QCOMPARE(choose({ "fr-Latn-CA", "fr-CA" }, codes), "fr");
        QCOMPARE(choose({ "es-Latn-MX", "es-MX" }, codes), "es");
        QCOMPARE(choose({ "zh-Hant-HK", "zh-HK" }, codes), "zh_Hant");
        QCOMPARE(choose({ "de-AT", "it-IT", "it" }, codes), "it");
        QCOMPARE(choose({ "pt-Latn-PT", "pt-PT" }, codes), "en");
        QCOMPARE(choose({ "pt-Latn-BR", "pt-BR" }, codes), "pt");
    }

    void languageChoice()
    {
        Preferences prefs;
        QQmlEngine engine;
        vela::controls::install(engine, Appearance::Mode::Apps);
        engine.rootContext()->setContextProperty(QStringLiteral("Prefs"), &prefs);
        // The Settings module flattens pages/ next to Choice.qml.
        QFile page(QStringLiteral(SETTINGS_QML_DIR "/pages/TimeLanguagePage.qml"));
        QVERIFY(page.open(QIODevice::ReadOnly));
        QQmlComponent component(&engine);
        component.setData(
            page.readAll(), QUrl::fromLocalFile(QStringLiteral(SETTINGS_QML_DIR "/TimeLanguagePage.qml")));
        QScopedPointer<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto* choice = object->findChild<QQuickItem*>(QStringLiteral("languageChoice"));
        QVERIFY(choice);
        const QStringList& codes = vela::language::available();
        QCOMPARE(choice->property("count").toInt(), codes.size() + 1);
        for (int i = int(codes.size()); i >= 0; --i) {
            QVERIFY(QMetaObject::invokeMethod(choice, "chosen", Q_ARG(int, i)));
            engine.retranslate();
            QCOMPARE(choice->property("currentIndex").toInt(), i);
            QVERIFY(!choice->property("displayText").toString().isEmpty());
            QCOMPARE(vela::language::configured(), codes.value(i - 1));
        }
    }

    void taskbarSettings()
    {
        write("[appearance]\nappTheme=dark\n"
              "[taskbar]\nwindowsFrom=invalid\nappsOn=invalid\nclickActive=invalid\ntrayShown=discord,,discord\n"
              "attention=unknown\n");
        Preferences prefs;
        QCOMPARE(prefs.taskbarWindowsFrom(), QStringLiteral("desktop"));
        QCOMPARE(prefs.taskbarPosition(), QStringLiteral("bottom"));
        QCOMPARE(prefs.orbitPosition(), QStringLiteral("top"));
        QVERIFY(!prefs.orbitCompact());
        QCOMPARE(prefs.taskbarAppsOn(), QStringLiteral("all"));
        QCOMPARE(prefs.taskbarClickActive(), QStringLiteral("previews"));
        QCOMPARE(prefs.taskbarTrayShown(), QStringList { QStringLiteral("discord") });
        QVERIFY(prefs.taskbarAttention());

        prefs.setTaskbarWindowsFrom(QStringLiteral("all"));
        prefs.setTaskbarPosition(QStringLiteral("diagonal"));
        prefs.setTaskbarPosition(QStringLiteral("left"));
        prefs.setOrbitPosition(QStringLiteral("bottom"));
        prefs.setOrbitCompact(true);
        prefs.setTaskbarAppsOn(QStringLiteral("window"));
        prefs.setTaskbarClickActive(QStringLiteral("next"));
        prefs.setTrayIconShown(QStringLiteral("steam"), true);
        prefs.setTrayIconShown(QStringLiteral("discord"), false);
        prefs.setTrayIconShown(QStringLiteral("telegram"), true);
        prefs.setTaskbarAttention(false);
        prefs.setTaskbarBadges(false);
        prefs.setTaskbarProgress(false);
        prefs.setTaskbarNumberHints(false);
        expectFreshShell({
            { "taskbar/windowsFrom", "all" },
            { "taskbar/position", "left" },
            { "taskbar/orbitPosition", "bottom" },
            { "taskbar/orbitCompact", true },
            { "taskbar/appsOn", "window" },
            { "taskbar/clickActive", "next" },
            { "taskbar/trayShown", QStringList { QStringLiteral("steam"), QStringLiteral("telegram") } },
            { "taskbar/attention", false },
            { "taskbar/badges", false },
            { "taskbar/progress", false },
            { "taskbar/numberHints", false },
        });
        // Unknown values, and the values already chosen, write nothing.
        QSignalSpy taskbar(&prefs, &Preferences::taskbarChanged);
        prefs.setTaskbarPosition(QStringLiteral("left"));
        prefs.setOrbitPosition(QStringLiteral("bottom"));
        prefs.setOrbitPosition(QStringLiteral("right"));
        prefs.setOrbitCompact(true);
        prefs.setTaskbarWindowsFrom(QStringLiteral("all"));
        prefs.setTaskbarWindowsFrom(QStringLiteral("everywhere"));
        prefs.setTaskbarAppsOn(QStringLiteral("window"));
        prefs.setTaskbarAppsOn(QStringLiteral("nowhere"));
        prefs.setTaskbarClickActive(QStringLiteral("next"));
        prefs.setTaskbarClickActive(QStringLiteral("twice"));
        prefs.setTrayIconShown(QStringLiteral("steam"), true);
        prefs.setTrayIconShown(QStringLiteral("discord"), false);
        prefs.setTrayIconShown(QString(), true);
        prefs.setTaskbarAttention(false);
        prefs.setTaskbarBadges(false);
        prefs.setTaskbarProgress(false);
        prefs.setTaskbarNumberHints(false);
        prefs.setSuperNumberKeys(QStringLiteral("apps"));
        prefs.setSuperNumberKeys(QStringLiteral("letters"));
        QCOMPARE(taskbar.count(), 0);
        prefs.setSuperNumberKeys(QStringLiteral("desktops"));
        QCOMPARE(taskbar.count(), 1);
        Preferences reread;
        QCOMPARE(reread.superNumberKeys(), QStringLiteral("desktops"));
        QCOMPARE(reread.orbitPosition(), QStringLiteral("bottom"));
        QVERIFY(reread.orbitCompact());

        BlockedDirectory blocker;
        QVERIFY(blocker.block());
        prefs.setTrayIconShown(QStringLiteral("steam"), false);
        QCOMPARE(prefs.taskbarTrayShown(), (QStringList { QStringLiteral("steam"), QStringLiteral("telegram") }));
        QVERIFY(blocker.restore());
    }

    void orbitTaskbarPage()
    {
        QVERIFY(writeFile(QStringLiteral("config/vela/themes/taskbar/islands.conf"), "taskbar-variant=orbit\n"));
        Preferences prefs;
        prefs.setTaskbarPosition(QStringLiteral("right"));
        EmptyTray tray;
        QQmlEngine engine;
        vela::controls::install(engine, Appearance::Mode::Apps);
        engine.rootContext()->setContextProperty(QStringLiteral("Prefs"), &prefs);
        engine.rootContext()->setContextProperty(QStringLiteral("TrayIcons"), &tray);
        engine.rootContext()->setContextProperty(
            QStringLiteral("root"), QVariantMap { { QStringLiteral("reveal"), QString() } });
        QFile page(QStringLiteral(SETTINGS_QML_DIR "/pages/TaskbarPage.qml"));
        QVERIFY(page.open(QIODevice::ReadOnly));
        QQmlComponent component(&engine);
        component.setData(page.readAll(), QUrl::fromLocalFile(QStringLiteral(SETTINGS_QML_DIR "/TaskbarPage.qml")));
        QQuickWindow window;
        window.resize(900, 900);
        QScopedPointer<QObject> object(component.createWithInitialProperties(
            { { QStringLiteral("width"), 900 }, { QStringLiteral("height"), 900 } }));
        QVERIFY2(object, qPrintable(component.errorString()));
        qobject_cast<QQuickItem*>(object.data())->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto* position = object->findChild<QQuickItem*>(QStringLiteral("taskbarPosition"));
        auto* compact = object->findChild<QQuickItem*>(QStringLiteral("orbitCompact"));
        QVERIFY(position && compact);
        QCOMPARE(position->property("count").toInt(), 4);
        QCOMPARE(position->property("currentIndex").toInt(), 3);
        QVERIFY(!compact->isVisible());

        prefs.setSurfaceStyle(QStringLiteral("taskbar"), QStringLiteral("islands"));
        QVERIFY(position->isEnabled());
        QCOMPARE(position->property("count").toInt(), 2);
        QCOMPARE(position->property("currentIndex").toInt(), 1);
        QVERIFY(compact->isVisible());
        QVERIFY(!compact->property("checked").toBool());
        QVERIFY(QMetaObject::invokeMethod(position, "chosen", Q_ARG(int, 0)));
        compact->forceActiveFocus();
        QTest::keyClick(&window, Qt::Key_Space);
        QCOMPARE(prefs.orbitPosition(), QStringLiteral("bottom"));
        QVERIFY(prefs.orbitCompact());
        QCOMPARE(prefs.taskbarPosition(), QStringLiteral("right"));

        prefs.setSurfaceStyle(QStringLiteral("taskbar"), QString());
        QCOMPARE(position->property("currentIndex").toInt(), 3);
        QVERIFY(!compact->isVisible());
        QVERIFY(QMetaObject::invokeMethod(position, "chosen", Q_ARG(int, 2)));
        QCOMPARE(prefs.taskbarPosition(), QStringLiteral("left"));
        prefs.setSurfaceStyle(QStringLiteral("taskbar"), QStringLiteral("islands"));
        QCOMPARE(position->property("currentIndex").toInt(), 0);
        QVERIFY(compact->property("checked").toBool());
        prefs.setSurfaceStyle(QStringLiteral("taskbar"), QString());
    }

    /** Missing desktop helpers must produce a diagnostic without opening another app. */
    void missingFolderOpener()
    {
        const QByteArray originalPath = qgetenv("PATH");
        const auto restore = qScopeGuard([&] { qputenv("PATH", originalPath); });
        const QString bin = home().filePath(QStringLiteral("empty-bin"));
        QVERIFY(QDir().mkpath(bin));
        qputenv("PATH", bin.toUtf8());
        Preferences prefs;
        QTest::ignoreMessage(QtWarningMsg,
            "vela-settings: cannot open themes folder: xdg-open is unavailable (install xdg-utils)");
        prefs.openThemesFolder(QString());
        QVERIFY(QDir(home().filePath(QStringLiteral("config/vela/themes"))).exists());
    }

    /** An executable whose interpreter is unavailable must report its launch failure. */
    void brokenFolderOpener()
    {
        if (VELA_UNDER_VALGRIND()) {
            QSKIP("Valgrind ends a process whose execve fails instead of returning the error");
        }
        const QByteArray originalPath = qgetenv("PATH");
        const auto restore = qScopeGuard([&] { qputenv("PATH", originalPath); });
        const QString bin = home().filePath(QStringLiteral("broken-bin"));
        const QString opener = bin + QStringLiteral("/xdg-open");
        QVERIFY(writeFile(QStringLiteral("broken-bin/xdg-open"),
            "#!" + home().filePath(QStringLiteral("missing-interpreter")).toUtf8() + '\n'));
        QVERIFY(QFile::setPermissions(opener, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
        qputenv("PATH", bin.toUtf8());
        Preferences prefs;
        const QString directory = home().filePath(QStringLiteral("config/vela/themes"));
        const QByteArray warning = QStringLiteral("vela-settings: failed to start xdg-open for %1").arg(directory).toUtf8();
        QTest::ignoreMessage(QtWarningMsg, warning.constData());
        prefs.openThemesFolder(QString());
    }

    /** The external opener receives the requested surface directory as one argument. */
    void folderOpenerGetsRequestedDirectory()
    {
        const QByteArray originalPath = qgetenv("PATH");
        const auto restore = qScopeGuard([&] {
            qputenv("PATH", originalPath);
            qunsetenv("VELA_TEST_FOLDER_PROBE");
        });
        const QString bin = home().filePath(QStringLiteral("working-bin"));
        const QString opener = bin + QStringLiteral("/xdg-open");
        QVERIFY(writeFile(QStringLiteral("working-bin/xdg-open"),
            "#!/bin/sh\nprintf '%s' \"$1\" > \"$VELA_TEST_FOLDER_PROBE\"\n"));
        QVERIFY(QFile::setPermissions(opener, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
        qputenv("PATH", bin.toUtf8());
        const QString probe = home().filePath(QStringLiteral("folder-probe"));
        qputenv("VELA_TEST_FOLDER_PROBE", probe.toUtf8());
        Preferences prefs;
        prefs.openThemesFolder(QStringLiteral("taskbar"));
        const auto contents = [&] {
            QFile file(probe);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        QTRY_COMPARE_WITH_TIMEOUT(contents(),
            home().filePath(QStringLiteral("config/vela/themes/taskbar")).toUtf8(), 5000);
    }

    void init()
    {
        QDir().mkpath(QFileInfo(confPath()).absolutePath());
        // The apps' mode set: otherwise Preferences asks gsettings.
        write("[appearance]\nappTheme=dark\n");
    }

    void passwordManagerAvailabilityOnReload()
    {
        Preferences prefs;
        const QMetaProperty installed =
            prefs.metaObject()->property(prefs.metaObject()->indexOfProperty("installedSecretBackends"));
        QVERIFY(installed.hasNotifySignal());
        QSignalSpy changed(&prefs, installed.notifySignal());
        prefs.reload();
        QVERIFY(!changed.isEmpty());
        const auto available = installed.read(&prefs).toStringList();
        for (const auto& backend : { QStringLiteral("kwallet"), QStringLiteral("gnome") }) {
            QCOMPARE(available.contains(backend), prefs.isSecretBackendInstalled(backend));
        }
    }

    void passwordManagerChoices()
    {
        // Change the available providers while the real System page is open.
        struct TestPreferences : Preferences {
            QStringList installed;
            bool isSecretBackendInstalled(const QString& backend) const override { return installed.contains(backend); }
        } prefs;
        const auto previous = qgetenv("VELA_SECRET_BACKEND");
        const auto restore = qScopeGuard([&] {
            if (previous.isNull()) {
                qunsetenv("VELA_SECRET_BACKEND");
            } else {
                qputenv("VELA_SECRET_BACKEND", previous);
            }
        });
        qputenv("VELA_SECRET_BACKEND", "kwallet");
        const auto path = QStringLiteral("config/vela/vela.conf");
        QVERIFY(writeFile(path, ""));
        prefs.reload();
        const QUrl updates =
            QUrl::fromLocalFile(QStringLiteral(SETTINGS_QML_DIR "/../../common/updates/tests/FakeUpdates.qml"));
        qmlRegisterSingletonType(updates, "Vela.Updates", 1, 0, "Updates");
        QQmlEngine engine;
        vela::controls::install(engine, Appearance::Mode::Apps);
        const QVariantMap power { { "title", "Power" } };
        const QVariantMap pages { { "power", power } };
        engine.rootContext()->setContextProperty(QStringLiteral("root"), QVariantMap { { "pages", pages } });
        engine.rootContext()->setContextProperty(QStringLiteral("Status"), QVariantMap { { "batteryPresent", false } });
        engine.rootContext()->setContextProperty(QStringLiteral("Prefs"), &prefs);
        QFile page(QStringLiteral(SETTINGS_QML_DIR "/pages/SystemPage.qml"));
        QVERIFY(page.open(QIODevice::ReadOnly));
        QQmlComponent component(&engine);
        component.setData(page.readAll(), QUrl::fromLocalFile(QStringLiteral(SETTINGS_QML_DIR "/SystemPage.qml")));
        QQuickWindow window;
        window.resize(900, 720);
        QScopedPointer<QObject> object(component.createWithInitialProperties(
            { { QStringLiteral("width"), window.width() }, { QStringLiteral("height"), window.height() } }));
        QVERIFY2(object, qPrintable(component.errorString()));
        auto* system = qobject_cast<QQuickItem*>(object.data());
        QVERIFY(system);
        system->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto* choice = object->findChild<QQuickItem*>(QStringLiteral("secretBackend"));
        auto* label = object->findChild<QQuickItem*>(QStringLiteral("onlySecretBackend"));
        auto* card = object->findChild<QQuickItem*>(QStringLiteral("temporaryCredentials"));
        QVERIFY(choice && label && card);
        QCOMPARE(choice->property("count").toInt(), 0);
        QVERIFY(!choice->isVisible() && !label->isVisible());
        QVERIFY(card->property("description").toString().startsWith(QStringLiteral("No supported")));

        const auto kwallet = QStringLiteral("kwallet");
        const auto gnome = QStringLiteral("gnome");
        prefs.installed = { kwallet };
        prefs.reload();
        QCOMPARE(label->property("text").toString(), QStringLiteral("KWallet (KDE)"));
        QVERIFY(label->isVisible() && !choice->isVisible());
        QVERIFY(card->property("description").toString().startsWith(QStringLiteral("Vela uses the only")));
        prefs.installed = { gnome };
        prefs.reload();
        QCOMPARE(choice->property("count").toInt(), 1);
        QCOMPARE(label->property("text").toString(), QStringLiteral("GNOME (Keyring/oo7)"));
        QVERIFY(label->isVisible() && !choice->isVisible());
        QVERIFY(card->property("description").toString().contains(QStringLiteral("after signing out")));
        QVERIFY(!prefs.secretBackendConfigured());

        prefs.installed = { kwallet, gnome };
        prefs.reload();
        QCOMPARE(choice->property("count").toInt(), 2);
        QCOMPARE(choice->property("currentIndex").toInt(), -1);
        QVERIFY(choice->isVisible() && !label->isVisible() && prefs.secretBackendChoiceNeeded());
        const auto chooseFirst = [&] {
            // Let the trailing row place the newly visible control.
            QTRY_COMPARE(choice->parentItem()->width(), choice->width());
            const auto center = choice->mapToScene(choice->boundingRect().center());
            QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, center.toPoint());
            auto* popup = choice->property("popup").value<QObject*>();
            QVERIFY(popup);
            QTRY_VERIFY(popup->property("visible").toBool());
            QTest::keyClick(&window, Qt::Key_Home);
            QTest::keyClick(&window, Qt::Key_Return);
            QTRY_VERIFY(!popup->property("visible").toBool());
        };
        QLockFile busy(home().filePath(path) + QStringLiteral(".lock"));
        QVERIFY(busy.tryLock());
        chooseFirst();
        QVERIFY(!prefs.saveError().isEmpty());
        QVERIFY(!prefs.secretBackendConfigured());
        QCOMPARE(choice->property("currentIndex").toInt(), -1);
        busy.unlock();
        chooseFirst();
        QVERIFY(prefs.secretBackendConfigured());
        QCOMPARE(prefs.secretBackend(), kwallet);
        QCOMPARE(choice->property("currentIndex").toInt(), 0);

        // A saved choice disappearing must not silently switch stores.
        prefs.installed.clear();
        prefs.reload();
        QVERIFY(!choice->isVisible() && !label->isVisible());
        QVERIFY(card->property("description").toString().contains(QStringLiteral("KWallet (KDE)")));
        prefs.installed = { gnome };
        prefs.reload();
        QCOMPARE(prefs.secretBackend(), kwallet);
        QCOMPARE(choice->property("currentIndex").toInt(), -1);
        QVERIFY(choice->isVisible() && !label->isVisible());
        QVERIFY(card->property("description").toString().contains(QStringLiteral("not installed")));
        chooseFirst();
        prefs.reload();
        QCOMPARE(prefs.secretBackend(), gnome);
        QCOMPARE(choice->property("currentIndex").toInt(), 0);
        QVERIFY(!choice->isVisible() && label->isVisible());

        // A provider can disappear before the next refresh.
        prefs.installed = { kwallet, gnome };
        prefs.reload();
        QCOMPARE(choice->property("currentIndex").toInt(), 1);
        prefs.installed = { gnome };
        QVERIFY(QMetaObject::invokeMethod(choice, "chosen", Q_ARG(int, 0)));
        QCOMPARE(choice->property("count").toInt(), 1);
        prefs.reload();
        QCOMPARE(prefs.secretBackend(), gnome);
        QVERIFY(QFile::remove(home().filePath(path)));
    }

    void defaultsBeforeAnyChoice()
    {
        Preferences prefs;
        QVERIFY(prefs.desktopIcons());
        QVERIFY(prefs.startPinned());
        QVERIFY(prefs.clockDate());
        QVERIFY(prefs.clock24());
        QVERIFY(!prefs.clockSeconds());
        QVERIFY(prefs.notificationCount());
        QVERIFY(prefs.silenceWhileSharing());
        QCOMPARE(prefs.timeFormat(), QStringLiteral("HH:mm"));
        QCOMPARE(prefs.startIcon(), QStringLiteral("vela"));
        QCOMPARE(prefs.startIconSource(), QString());
        QCOMPARE(prefs.distributionName(), QStringLiteral("Test Linux 2"));
        QCOMPARE(prefs.distributionLogo(), home().filePath(QStringLiteral("data/pixmaps/test-logo.png")));
    }

    void lockScreenChoices()
    {
        Preferences prefs;
        QVERIFY(prefs.lockWallpaper().isEmpty());
        QVERIFY(!prefs.lockMediaControls());
        const QString desktop = makeFile(QStringLiteral("desktop.png"));
        const QString photo = makeFile(QStringLiteral("lock #1 %20.png"));
        prefs.setWallpaper(desktop);
        const QStringList recent = prefs.recentWallpapers();
        prefs.setLockWallpaper(QUrl::fromLocalFile(photo));
        QTRY_COMPARE(prefs.lockWallpaper(), photo);
        prefs.setLockMediaControls(true);
        QCOMPARE(prefs.wallpaper(), desktop);
        QCOMPARE(prefs.recentWallpapers(), recent);
        expectFreshShell({ { QStringLiteral("lock/wallpaper"), photo }, { QStringLiteral("lock/mediaControls"), true },
            { QStringLiteral("appearance/wallpaper"), desktop } });

        Preferences reopened;
        QCOMPARE(reopened.lockWallpaper(), photo);
        QVERIFY(reopened.lockMediaControls());
        QSignalSpy checked(&reopened, &Preferences::lockWallpaperChecked);
        reopened.setLockWallpaper(QUrl(QStringLiteral("https://example.org/photo.jpg")));
        QCOMPARE(checked.count(), 1);
        QVERIFY(!checked.takeFirst().constFirst().toBool());
        // Keep the PNG signature and complete IHDR, but none of the pixels.
        const QString truncated = makeFile(QStringLiteral("truncated.png"));
        QVERIFY(QFile::resize(truncated, 33));
        reopened.setLockWallpaper(QUrl::fromLocalFile(truncated));
        QTRY_COMPARE(checked.count(), 1);
        QVERIFY(!checked.takeFirst().constFirst().toBool());
        QCOMPARE(reopened.lockWallpaper(), photo);
        QCOMPARE(saved(QStringLiteral("lock/wallpaper")).toString(), photo);
        BlockedDirectory blocked;
        QVERIFY(blocked.block());
        reopened.setLockWallpaper({});
        QVERIFY(!reopened.saveError().isEmpty());
        QCOMPARE(reopened.lockWallpaper(), photo);
        QVERIFY(blocked.restore());
        reopened.setLockWallpaper({});
        QVERIFY(reopened.saveError().isEmpty());
        prefs.reload();
        QVERIFY(prefs.lockWallpaper().isEmpty());
        QCOMPARE(prefs.wallpaper(), desktop);
        QVERIFY(prefs.lockMediaControls());
        write("[lock]\nmediaControls=invalid\n");
        prefs.reload();
        QVERIFY(!prefs.lockMediaControls());
    }

    void latestLockWallpaperWins()
    {
        Preferences prefs;
        const QUrl first = QUrl::fromLocalFile(makeFile(QStringLiteral("first.png")));
        const QUrl last = QUrl::fromLocalFile(makeFile(QStringLiteral("last.png")));
        QSignalSpy checked(&prefs, &Preferences::lockWallpaperChecked);
        // Even a fast worker cannot deliver until the GUI processes events.
        prefs.setLockWallpaper(first);
        prefs.setLockWallpaper(QUrl::fromLocalFile(home().filePath(QStringLiteral("gone.png"))));
        prefs.setLockWallpaper(last);
        prefs.reload(); // Refocusing Settings with no external change keeps the latest request.
        QVERIFY(checked.isEmpty());
        QVERIFY(QThreadPool::globalInstance()->waitForDone(5000));
        QCoreApplication::processEvents();
        QCOMPARE(checked.count(), 1);
        QVERIFY(checked.takeFirst().constFirst().toBool());
        QCOMPARE(prefs.lockWallpaper(), last.toLocalFile());

        prefs.setLockWallpaper(first);
        prefs.setLockWallpaper({});
        {
            Preferences closing;
            closing.setLockWallpaper(last);
        }
        QVERIFY(QThreadPool::globalInstance()->waitForDone(5000));
        QCoreApplication::processEvents();
        QCOMPARE(checked.count(), 1);
        QVERIFY(prefs.lockWallpaper().isEmpty());
        QVERIFY(saved(QStringLiteral("lock/wallpaper")).toString().isEmpty());

        // A different picture observed on reload wins over an older decode.
        prefs.setLockWallpaper(first);
        write("[lock]\nwallpaper=" + last.toLocalFile().toUtf8() + "\n");
        prefs.reload();
        QCOMPARE(prefs.lockWallpaper(), last.toLocalFile());
        QVERIFY(QThreadPool::globalInstance()->waitForDone(5000));
        QCoreApplication::processEvents();
        QCOMPARE(checked.count(), 1);
        QCOMPARE(prefs.lockWallpaper(), last.toLocalFile());
        expectFreshShell({ { QStringLiteral("lock/wallpaper"), last.toLocalFile() } });
    }

    void lockWallpaperChangedBeforeDelivery()
    {
        Preferences prefs;
        const auto first = QUrl::fromLocalFile(makeFile(QStringLiteral("pending.png")));
        const auto later = makeFile(QStringLiteral("another-choice.png"));
        QSignalSpy checked(&prefs, &Preferences::lockWallpaperChecked);
        const auto key = QStringLiteral("lock/wallpaper");
        const auto chooseElsewhere = [&] {
            QProcess writer;
            writer.start(
                QCoreApplication::applicationFilePath(), { QStringLiteral("--write-shell"), confPath(), key, later });
            QVERIFY(writer.waitForFinished(5000));
            QCOMPARE(writer.exitStatus(), QProcess::NormalExit);
            QCOMPARE(writer.exitCode(), 0);
        };

        // A second writer commits while the decoded result is queued. The
        // first window stays active, so it has not reloaded the new choice.
        prefs.setLockWallpaper(first);
        QVERIFY(QThreadPool::globalInstance()->waitForDone(5000));
        chooseElsewhere();
        QTRY_VERIFY(!prefs.lockWallpaperPending());
        expectFreshShell({ { key, later } });
        QCOMPARE(prefs.lockWallpaper(), later);
        QVERIFY(checked.isEmpty());
        QVERIFY(prefs.saveError().isEmpty());

        // Resetting to the desktop also supersedes the pending selection.
        prefs.setLockWallpaper(first);
        write("[appearance]\nappTheme=dark\n");
        QTRY_VERIFY(!prefs.lockWallpaperPending());
        QVERIFY(prefs.lockWallpaper().isEmpty());
        QVERIFY(checked.isEmpty());
        expectFreshShell({}, { key });

        // A change to a different preference does not cancel the decode.
        prefs.setLockWallpaper(first);
        write("[appearance]\nappTheme=dark\n[lock]\nmediaControls=true\n");
        QTRY_COMPARE(checked.count(), 1);
        QCOMPARE(prefs.lockWallpaper(), first.toLocalFile());
        expectFreshShell({ { key, first.toLocalFile() }, { QStringLiteral("lock/mediaControls"), true } });

        // A failed decode must not show an error for an obsolete request.
        prefs.setLockWallpaper(QUrl::fromLocalFile(home().filePath(QStringLiteral("absent.png"))));
        chooseElsewhere();
        QTRY_VERIFY(!prefs.lockWallpaperPending());
        QCOMPARE(prefs.lockWallpaper(), later);
        QVERIFY(!prefs.lockWallpaperInvalid());
        QCOMPARE(checked.count(), 1);

        // An external reset before the local selection is older. The
        // selection still wins if the window regains focus mid-decode.
        write("[appearance]\nappTheme=dark\n");
        prefs.setLockWallpaper(first);
        prefs.reload();
        QTRY_COMPARE(checked.count(), 2);
        QCOMPARE(prefs.lockWallpaper(), first.toLocalFile());
        expectFreshShell({ { key, first.toLocalFile() } });
        chooseElsewhere();
        prefs.setLockWallpaper({});
        QCOMPARE(checked.count(), 3);
        QVERIFY(prefs.lockWallpaper().isEmpty());
        expectFreshShell({ { key, QString() } });

        // A busy writer at selection time prevents a safe baseline.
        QLockFile busy(confPath() + QStringLiteral(".lock"));
        QVERIFY(busy.tryLock());
        prefs.setLockWallpaper(first);
        QVERIFY(!prefs.lockWallpaperPending());
        QVERIFY(!prefs.saveError().isEmpty());
        QCOMPARE(checked.count(), 3);
        busy.unlock();
        prefs.setLockWallpaper({});
        QVERIFY(prefs.saveError().isEmpty());
        // Contention after validation starts fails at commit instead.
        // A later superseded request must not clear that save error.
        prefs.setLockWallpaper(first);
        QVERIFY(busy.tryLock());
        QTRY_COMPARE(checked.count(), 5);
        busy.unlock();
        const auto failed = prefs.saveError();
        QVERIFY(!failed.isEmpty());
        QVERIFY(prefs.lockWallpaper().isEmpty());
        prefs.setLockWallpaper(first);
        chooseElsewhere();
        QTRY_VERIFY(!prefs.lockWallpaperPending());
        QCOMPARE(checked.count(), 5);
        QCOMPARE(prefs.saveError(), failed);
        expectFreshShell({ { key, later } });
    }

    void lockWallpaperSelectedAfterSameSizeAndTimestampEdit()
    {
        const auto key = QStringLiteral("lock/wallpaper");
        const auto initial = makeFile(QStringLiteral("photo-a.png"));
        const auto external = makeFile(QStringLiteral("photo-b.png"));
        QVERIFY(paint(external, Qt::green));
        const auto latest = makeFile(QStringLiteral("my-choice.png"));
        const auto timestamp = QDateTime::fromSecsSinceEpoch(1700000000);
        const auto replace = [&](const QString& photo, bool remove = false) {
            QByteArray data = "[appearance]\nappTheme=dark\n[lock]\nwallpaper=" + photo.toUtf8() + '\n';
            if (remove) {
                data.replace("[lock]", "[misc]");
            }
            QSaveFile file(confPath());
            return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.flush()
                && file.setFileTime(timestamp, QFileDevice::FileModificationTime) && file.commit();
        };
        QVERIFY(replace(initial));
        Preferences prefs;
        LockPreview preview(prefs);
        QCOMPARE(prefs.lockWallpaper(), initial);
        // Keep Qt's shared reader cache alive across a replacement that
        // preserves both pieces of metadata used by QSettings::sync().
        QSettings cached(QStringLiteral("Vela"), QStringLiteral("vela-shell"));
        QCOMPARE(cached.value(key).toString(), initial);
        const auto size = QFileInfo(confPath()).size();
        QCOMPARE(QFileInfo(confPath()).lastModified(), timestamp);
        QVERIFY(replace(external));
        QCOMPARE(QFileInfo(confPath()).size(), size);
        QCOMPARE(QFileInfo(confPath()).lastModified(), timestamp);
        expectFreshShell({ { key, external } });

        QSignalSpy checked(&prefs, &Preferences::lockWallpaperChecked);
        prefs.setLockWallpaper(QUrl::fromLocalFile(latest));
        QCOMPARE(prefs.lockWallpaper(), external);
        QLockFile busy(confPath() + QStringLiteral(".lock"));
        QVERIFY(busy.tryLock());
        prefs.reload();
        busy.unlock();
        QVERIFY(prefs.lockWallpaperPending());
        prefs.reload();
        QVERIFY(prefs.lockWallpaperPending());
        QCOMPARE(prefs.lockWallpaper(), external);
        QTRY_VERIFY(!prefs.lockWallpaperPending());
        QCOMPARE(prefs.lockWallpaper(), latest);
        QCOMPARE(checked.count(), 1);
        QVERIFY(checked.constFirst().constFirst().toBool());
        QVERIFY(prefs.saveError().isEmpty());
        expectFreshShell({ { key, latest } });

        // A later edit with unchanged metadata must still win when the
        // pending result arrives, and stay visible on the next refocus.
        QVERIFY(replace(initial));
        prefs.reload();
        QCOMPARE(prefs.lockWallpaper(), initial);
        prefs.setLockWallpaper(QUrl::fromLocalFile(latest));
        QVERIFY(replace(external));
        QTRY_VERIFY(!prefs.lockWallpaperPending());
        QCOMPARE(prefs.lockWallpaper(), external);
        prefs.reload();
        QCOMPARE(prefs.lockWallpaper(), external);
        const auto image = preview.requestImage(QStringLiteral("dark/1"), nullptr, {});
        QVERIFY(image.pixelColor(20, 180).green() > 150);
        prefs.setLockWallpaper(QUrl::fromLocalFile(latest));
        QVERIFY(replace(external, true));
        QTRY_VERIFY(!prefs.lockWallpaperPending());
        QVERIFY(prefs.lockWallpaper().isEmpty());
        prefs.reload();
        QVERIFY(prefs.lockWallpaper().isEmpty());
        QCOMPARE(checked.count(), 1);
        expectFreshShell({}, { key });
    }

    void lockWallpaperResetOverridesInheritedPicture()
    {
        const auto key = QStringLiteral("lock/wallpaper");
        const auto inherited = makeFile(QStringLiteral("inherited.png"));
        QSettings defaults(QSettings::UserScope, QStringLiteral("Vela"));
        defaults.setValue(key, inherited);
        defaults.sync();
        const auto cleanup = qScopeGuard([&] {
            defaults.remove(key);
            defaults.sync();
        });
        Preferences prefs;
        QCOMPARE(prefs.lockWallpaper(), inherited);
        QSignalSpy checked(&prefs, &Preferences::lockWallpaperChecked);
        const auto photo = QUrl::fromLocalFile(makeFile(QStringLiteral("local.png")));
        prefs.setLockWallpaper(photo);
        Preferences other;
        other.setLockWallpaper({});
        QTRY_VERIFY(!prefs.lockWallpaperPending());
        QVERIFY(checked.isEmpty());
        QVERIFY(prefs.lockWallpaper().isEmpty());
        expectFreshShell({ { key, QString() } });

        // Removing the user override brings the inherited picture back.
        prefs.setLockWallpaper(photo);
        write("[appearance]\nappTheme=dark\n");
        QTRY_VERIFY(!prefs.lockWallpaperPending());
        QVERIFY(checked.isEmpty());
        QCOMPARE(prefs.lockWallpaper(), inherited);
        expectFreshShell({}, { key });
    }

    void lockScreenPage()
    {
        Preferences prefs;
        const QString desktop = makeFile(QStringLiteral("desktop-red.png"));
        const QString photo = home().filePath(QStringLiteral("lock-green.png"));
        QVERIFY(paint(photo, Qt::green));
        prefs.setWallpaper(desktop);
        // Keep the live file watchers local to this page.
        Appearance style;
        style.watch();
        QScopedValueRollback<Appearance*> restoreStyle(StyleForeign::instance, &style);
        QQmlEngine engine;
        vela::controls::install(engine, Appearance::Mode::Apps);
        engine.rootContext()->setContextProperty(QStringLiteral("Prefs"), &prefs);
        engine.addImageProvider(QStringLiteral("lockpreview"), new LockPreview(prefs));
        QQuickWindow window;
        window.resize(640, 600);
        QFile page(QStringLiteral(SETTINGS_QML_DIR "/pages/LockScreenPage.qml"));
        QVERIFY(page.open(QIODevice::ReadOnly));
        QQmlComponent component(&engine);
        component.setData(page.readAll(), QUrl::fromLocalFile(QStringLiteral(SETTINGS_QML_DIR "/LockScreenPage.qml")));
        const auto openPage = [&] {
            return component.createWithInitialProperties(
                { { QStringLiteral("width"), 640 }, { QStringLiteral("height"), 600 } });
        };
        QScopedPointer<QObject> object(openPage());
        QVERIFY2(object, qPrintable(component.errorString()));
        qobject_cast<QQuickItem*>(object.data())->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto* preview = object->findChild<QQuickItem*>(QStringLiteral("lockPreview"));
        auto* reset = object->findChild<QQuickItem*>(QStringLiteral("useDesktopBackground"));
        auto* media = object->findChild<QQuickItem*>(QStringLiteral("lockMediaControls"));
        QVERIFY(preview && reset && media);
        QVERIFY(!reset->isVisible());
        QVERIFY(!media->property("checked").toBool());
        const auto pixel = [&](QPointF position) {
            const QImage grab = window.grabWindow();
            return grab.pixelColor((preview->mapToScene(position) * grab.devicePixelRatio()).toPoint());
        };
        const QPointF wallpaper(10, 90);
        const QPointF betweenButtons(153, 145); // lock/drawing.h's mediaRect at quarter scale
        QTRY_VERIFY(pixel(wallpaper).red() > 150);
        const auto source = [preview] { return preview->property("source").toUrl(); };
        const auto dark = source();
        prefs.setShellTheme(QStringLiteral("light"));
        QTRY_VERIFY(source() != dark);
        QVERIFY(!style.light()); // The app is still dark.
        const auto light = source();
        QVERIFY(light.path().startsWith(QLatin1String("/light/")));
        prefs.reload();
        QCOMPARE(source(), light);
        // An external writer can change only the shell mode while the
        // window keeps focus. Style watches the file before Prefs reloads.
        QSettings settings(confPath(), QSettings::IniFormat);
        settings.setValue(QStringLiteral("appearance/shellTheme"), QStringLiteral("dark"));
        settings.sync();
        QTRY_COMPARE(source(), dark);
        prefs.reload();
        QCOMPARE(prefs.shellTheme(), QStringLiteral("dark"));
        QCOMPARE(source(), dark);

        // Opposite writes within one debounce interval leave the preview
        // in the original mode, with no intermediate image request.
        const auto* meta = preview->metaObject();
        QSignalSpy requests(preview, meta->property(meta->indexOfProperty("source")).notifySignal());
        QVERIFY(requests.isValid());
        prefs.setShellTheme(QStringLiteral("light"));
        settings.setValue(QStringLiteral("appearance/shellTheme"), QStringLiteral("dark"));
        settings.sync();
        style.watchAndReload();
        prefs.reload();
        QCOMPARE(requests.count(), 0);
        QCOMPARE(source(), dark);

        // The clock is painted into the image, so changing only the font
        // family must request a fresh image after the font is applied.
        {
            const QFont original = QGuiApplication::font();
            const QString path = QStringLiteral("config/kdeglobals");
            const auto restoreFont = qScopeGuard([&] {
                QFile::remove(home().filePath(path));
                style.watchAndReload();
                QGuiApplication::setFont(original);
            });
            style.watchAndReload();
            const auto beforeFont = source();
            const QFont chosen(QStringLiteral("Vela Preview Test"), 10);
            QVERIFY(writeFile(path, "[General]\nfont=" + chosen.toString().toUtf8() + "\n"));
            style.watchAndReload();
            QCOMPARE(QGuiApplication::font().family(), chosen.family());
            QVERIFY(source() != beforeFont);
            const auto afterFont = source();
            style.watchAndReload();
            QCOMPARE(source(), afterFont);
        }
        auto* dialog = object->findChild<QObject*>(QStringLiteral("lockPhotoDialog"));
        QVERIFY(dialog);
        // A previous write failure must not mask a later decoding error.
        BlockedDirectory blocked;
        QVERIFY(blocked.block());
        prefs.setLockMediaControls(true);
        QVERIFY(!prefs.saveError().isEmpty());
        QVERIFY(blocked.restore());
        // Deliver the dialog's result without opening a native file picker.
        const QString invalid = QStringLiteral("invalid-photo.png");
        QVERIFY(writeFile(invalid, "not a picture"));
        QVERIFY(dialog->setProperty("selectedFile", QUrl::fromLocalFile(home().filePath(invalid))));
        QVERIFY(QMetaObject::invokeMethod(dialog, "accepted"));
        QTRY_VERIFY(object->property("invalidPhoto").toBool());
        QVERIFY(!prefs.saveError().isEmpty());
        QVERIFY(dialog->setProperty("selectedFile", QUrl::fromLocalFile(photo)));
        QVERIFY(QMetaObject::invokeMethod(dialog, "accepted"));
        QVERIFY(!object->property("invalidPhoto").toBool());
        QVERIFY(object->property("pendingPhoto").toBool());
        QVERIFY(reset->isVisible());
        QTRY_VERIFY(!object->property("pendingPhoto").toBool());
        QVERIFY(prefs.saveError().isEmpty());
        QVERIFY(reset->isVisible());
        QTRY_VERIFY(pixel(wallpaper).green() > 150);
        QVERIFY(pixel(betweenButtons).green() > 150);
        media->forceActiveFocus();
        QTest::keyClick(&window, Qt::Key_Space);
        QVERIFY(prefs.lockMediaControls());
        QTRY_VERIFY(pixel(wallpaper).green() > 150 && pixel(betweenButtons).green() < 130);
        QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, reset->mapToScene({ 10, 10 }).toPoint());
        QVERIFY(!reset->isVisible());
        QVERIFY(prefs.lockWallpaper().isEmpty());
        QTRY_VERIFY(pixel(wallpaper).red() > 150);

        // Main's Loader destroys the page on navigation. Reopen it before
        // delivery and cancel the outstanding choice from the new page.
        QSignalSpy checked(&prefs, &Preferences::lockWallpaperChecked);
        QVERIFY(QMetaObject::invokeMethod(dialog, "accepted"));
        QVERIFY(object->property("pendingPhoto").toBool());
        QVERIFY(reset->isVisible());
        object.reset();
        object.reset(openPage());
        QVERIFY2(object, qPrintable(component.errorString()));
        QVERIFY(object->property("pendingPhoto").toBool());
        reset = object->findChild<QQuickItem*>(QStringLiteral("useDesktopBackground"));
        QVERIFY(reset && reset->isVisible());
        preview = object->findChild<QQuickItem*>(QStringLiteral("lockPreview"));
        QVERIFY(preview);
        const auto beforeReset = preview->property("source").toUrl();
        QVERIFY(QMetaObject::invokeMethod(reset, "clicked"));
        QVERIFY(!object->property("pendingPhoto").toBool());
        QVERIFY(!reset->isVisible());
        // Let the provider receive the new path before waking the image loader.
        QCOMPARE(preview->property("source").toUrl(), beforeReset);
        QTRY_VERIFY(preview->property("source").toUrl() != beforeReset);
        QVERIFY(QThreadPool::globalInstance()->waitForDone(5000));
        QCoreApplication::processEvents();
        QCOMPARE(checked.count(), 1);
        QVERIFY(prefs.lockWallpaper().isEmpty());

        // A failed decode delivered while away must still be visible on return.
        dialog = object->findChild<QObject*>(QStringLiteral("lockPhotoDialog"));
        QVERIFY(dialog);
        QVERIFY(dialog->setProperty("selectedFile", QUrl::fromLocalFile(home().filePath(invalid))));
        QVERIFY(QMetaObject::invokeMethod(dialog, "accepted"));
        object.reset();
        QTRY_COMPARE(checked.count(), 2);
        object.reset(openPage());
        QVERIFY2(object, qPrintable(component.errorString()));
        QVERIFY(object->property("invalidPhoto").toBool());
        QVERIFY(!object->property("pendingPhoto").toBool());
    }

    void readsTheFile()
    {
        write("[appearance]\nappTheme=dark\n[desktop]\nshowIcons=false\n[start]\nshowPinned=false\nicon=distribution\n"
              "[clock]\nhours=12\n[taskbar]\nshowDate=false\nclockSeconds=true\nnotificationCount=false\n"
              "[notifications]\nsilenceWhileSharing=false\n");
        Preferences prefs;
        QVERIFY(!prefs.silenceWhileSharing());
        QVERIFY(!prefs.desktopIcons());
        QVERIFY(!prefs.startPinned());
        QVERIFY(!prefs.clockDate());
        QVERIFY(!prefs.clock24());
        QVERIFY(prefs.clockSeconds());
        QVERIFY(!prefs.notificationCount());
        QCOMPARE(prefs.timeFormat(), QStringLiteral("h:mm AP"));
        QCOMPARE(prefs.startIcon(), QStringLiteral("distribution"));
        QCOMPARE(prefs.startIconSource(), prefs.distributionLogo());
        // Changed by another program (the desktop's menu), reread on reload().
        write("[appearance]\nappTheme=dark\n[desktop]\nshowIcons=true\n");
        QSignalSpy desktop(&prefs, &Preferences::desktopChanged);
        prefs.reload();
        QVERIFY(desktop.count() >= 1);
        QVERIFY(prefs.desktopIcons());
        QVERIFY(prefs.clock24());
    }

    // appearance/accentSource (common/src/accentsource.h): the theme decides
    // until the user chooses; only the three names are written, and a value
    // another program wrote is reread.
    void accentSource()
    {
        Preferences prefs;
        QCOMPARE(prefs.accentSource(), QStringLiteral("theme"));
        QSignalSpy accent(&prefs, &Preferences::accentChanged);
        prefs.setAccentSource(QStringLiteral("wallpaper"));
        QCOMPARE(prefs.accentSource(), QStringLiteral("wallpaper"));
        QCOMPARE(saved(QStringLiteral("appearance/accentSource")).toString(), QStringLiteral("wallpaper"));
        QCOMPARE(accent.count(), 1);
        prefs.setAccentSource(QStringLiteral("wallpaper")); // the same: nothing
        QCOMPARE(accent.count(), 1);
        prefs.setAccentSource(QStringLiteral("sunset")); // not a source: refused
        QCOMPARE(prefs.accentSource(), QStringLiteral("wallpaper"));
        QCOMPARE(saved(QStringLiteral("appearance/accentSource")).toString(), QStringLiteral("wallpaper"));
        prefs.setAccentSource(QStringLiteral("chosen"));
        QCOMPARE(saved(QStringLiteral("appearance/accentSource")).toString(), QStringLiteral("chosen"));
        // Choosing a color leaves the source as it is.
        prefs.setAccent(QColor(QStringLiteral("#ff8c00")));
        QCOMPARE(prefs.accentSource(), QStringLiteral("chosen"));
        QCOMPARE(saved(QStringLiteral("appearance/accent")).toString(), QStringLiteral("#ff8c00"));

        write("[appearance]\nappTheme=dark\naccentSource=wallpaper\n");
        prefs.reload();
        QCOMPARE(prefs.accentSource(), QStringLiteral("wallpaper"));
        write("[appearance]\nappTheme=dark\naccentSource=bogus\n");
        prefs.reload();
        QCOMPARE(prefs.accentSource(), QStringLiteral("theme"));
    }

    // Another program changing only the source: Colors hears it once (the
    // accent's signal), and not again for a reread that changes nothing; an
    // empty source is refused, a broken accent is Vela's.
    void accentSourceChangedElsewhere()
    {
        write("[appearance]\nappTheme=dark\naccent=#ff8c00\naccentSource=theme\n");
        Preferences prefs;
        QSignalSpy accent(&prefs, &Preferences::accentChanged);
        write("[appearance]\nappTheme=dark\naccent=#ff8c00\naccentSource=chosen\n");
        prefs.reload();
        QCOMPARE(prefs.accentSource(), QStringLiteral("chosen"));
        QCOMPARE(prefs.accent(), QColor(QStringLiteral("#ff8c00")));
        QCOMPARE(accent.count(), 1);
        prefs.reload();
        QCOMPARE(accent.count(), 1);
        prefs.setAccentSource(QString());
        QCOMPARE(prefs.accentSource(), QStringLiteral("chosen"));
        QCOMPARE(accent.count(), 1);
        write("[appearance]\nappTheme=dark\naccent=not a color\naccentSource=chosen\n");
        prefs.reload();
        QCOMPARE(prefs.accent(), vela::defaults::accent());
        QCOMPARE(accent.count(), 2);
    }

    // docs/battery-notifications.md §6.
    void batterySettings()
    {
        {
            Preferences prefs;
            QVERIFY(prefs.batteryNotify());
            QCOMPARE(prefs.batteryLowLevel(), 20);
            QVERIFY(prefs.deviceBatteryNotify());
            QCOMPARE(prefs.batteryLowLevels(), (QVariantList { 10, 15, 20, 25, 30, 40, 50 }));
            QSignalSpy battery(&prefs, &Preferences::batteryChanged);
            prefs.setBatteryNotify(false);
            QCOMPARE(saved(QStringLiteral("battery/notify")).toBool(), false);
            prefs.setBatteryLowLevel(30);
            QCOMPARE(saved(QStringLiteral("battery/lowLevel")).toInt(), 30);
            prefs.setBatteryLowLevel(2); // out of range: refused
            QCOMPARE(prefs.batteryLowLevel(), 30);
            prefs.setDeviceBatteryNotify(false);
            QCOMPARE(saved(QStringLiteral("battery/devices")).toBool(), false);
            QCOMPARE(battery.count(), 3);
            prefs.setDeviceBatteryNotify(false);
            QCOMPARE(battery.count(), 3);
        }
        // A level set by hand is offered among the others, in its place.
        // (Each file a different size: QSettings rereads by size and time.)
        write("[appearance]\nappTheme=dark\n[battery]\nlowLevel=12\n");
        Preferences prefs;
        QCOMPARE(prefs.batteryLowLevel(), 12);
        QCOMPARE(prefs.batteryLowLevels(), (QVariantList { 10, 12, 15, 20, 25, 30, 40, 50 }));
        write("[appearance]\nappTheme=dark\n[battery]\nlowLevel=8\n");
        prefs.reload();
        QCOMPARE(prefs.batteryLowLevels(), (QVariantList { 8, 10, 15, 20, 25, 30, 40, 50 }));
        write("[appearance]\nappTheme=dark\n[battery]\nlowLevel=80\nnotify=true\n");
        prefs.reload();
        QCOMPARE(prefs.batteryLowLevels().last().toInt(), 80);
        write("[appearance]\nappTheme=dark\n[battery]\nlowLevel=100\n\n");
        prefs.reload();
        QCOMPARE(prefs.batteryLowLevel(), 20);
    }

    void switchesWriteTheirKeys()
    {
        Preferences prefs;
        QSignalSpy clock(&prefs, &Preferences::clockChanged);
        QSignalSpy start(&prefs, &Preferences::startChanged);
        QSignalSpy desktop(&prefs, &Preferences::desktopChanged);

        prefs.setClock24(false);
        QCOMPARE(saved(QStringLiteral("clock/hours")).toInt(), 12);
        QCOMPARE(prefs.timeFormat(), QStringLiteral("h:mm AP"));
        prefs.setClock24(true);
        QCOMPARE(saved(QStringLiteral("clock/hours")).toInt(), 24);
        QCOMPARE(prefs.dateOrder(), QString());
        prefs.setDateOrder(QStringLiteral("ymd"));
        QCOMPARE(saved(QStringLiteral("clock/date")).toString(), QStringLiteral("ymd"));
        QCOMPARE(vela::dates::Dates::instance()->numeric(), QStringLiteral("yyyy-MM-dd"));
        prefs.setDateOrder(QStringLiteral("nonsense"));
        QCOMPARE(prefs.dateOrder(), QStringLiteral("ymd"));
        prefs.setDateOrder(QString());
        QVERIFY(vela::dates::Dates::instance()->numeric() != QStringLiteral("yyyy-MM-dd"));
        prefs.setClockSeconds(true);
        QCOMPARE(saved(QStringLiteral("taskbar/clockSeconds")).toBool(), true);
        prefs.setClockDate(false);
        QCOMPARE(saved(QStringLiteral("taskbar/showDate")).toBool(), false);
        prefs.setNotificationCount(false);
        QCOMPARE(saved(QStringLiteral("taskbar/notificationCount")).toBool(), false);
        QCOMPARE(clock.count(), 7);
        prefs.setStartPinned(false);
        QCOMPARE(saved(QStringLiteral("start/showPinned")).toBool(), false);
        QCOMPARE(start.count(), 1);
        prefs.setDesktopIcons(false);
        QCOMPARE(saved(QStringLiteral("desktop/showIcons")).toBool(), false);
        QCOMPARE(desktop.count(), 1);
        QSignalSpy dnd(&prefs, &Preferences::doNotDisturbChanged);
        prefs.setSilenceWhileSharing(false);
        QCOMPARE(saved(QStringLiteral("notifications/silenceWhileSharing")).toBool(), false);
        QCOMPARE(dnd.count(), 1);
        prefs.setSilenceWhileSharing(false);
        QCOMPARE(dnd.count(), 1);

        // The same value again: nothing written, nothing said.
        prefs.setClock24(true);
        prefs.setClockSeconds(true);
        prefs.setClockDate(false);
        prefs.setNotificationCount(false);
        prefs.setStartPinned(false);
        prefs.setDesktopIcons(false);
        QCOMPARE(clock.count(), 7);
        QCOMPARE(start.count(), 1);
        QCOMPARE(desktop.count(), 1);
    }

    // Personalization > Context menu: menus/hidden holds the hidden keys; a
    // group hides and shows at once; "Show all" empties it.
    void hiddenMenuEntries()
    {
        write("[appearance]\nappTheme=dark\n[menus]\nhidden=file.copy\n");
        Preferences prefs;
        QCOMPARE(prefs.hiddenMenuEntries(), QStringList { QStringLiteral("file.copy") });
        prefs.setMenuEntriesHidden({ QStringLiteral("taskbar.recent"), QStringLiteral("taskbar.recentHeader") }, true);
        const QStringList three { QStringLiteral("file.copy"), QStringLiteral("taskbar.recent"),
            QStringLiteral("taskbar.recentHeader") };
        QCOMPARE(prefs.hiddenMenuEntries(), three);
        QCOMPARE(saved(QStringLiteral("menus/hidden")).toStringList(), three);
        prefs.setMenuEntriesHidden({ QStringLiteral("file.copy") }, false);
        QCOMPARE(saved(QStringLiteral("menus/hidden")).toStringList(), three.mid(1));
        prefs.showAllMenuEntries();
        QVERIFY(prefs.hiddenMenuEntries().isEmpty());
        QVERIFY(!saved(QStringLiteral("menus/hidden")).isValid());
        Preferences again;
        QVERIFY(again.hiddenMenuEntries().isEmpty());
    }

    // Another writer hid Cut after Settings read the file: hiding Copy keeps
    // Cut hidden, and "Show all" brings back every key, the other writer's too.
    void hiddenMenuEntriesKeepOtherWritersKeys()
    {
        write("[appearance]\nappTheme=dark\n");
        Preferences prefs;
        QVERIFY(prefs.hiddenMenuEntries().isEmpty());
        write("[appearance]\nappTheme=dark\n[menus]\nhidden=file.cut\n");
        prefs.setMenuEntriesHidden({ QStringLiteral("file.copy") }, true);
        const QStringList both { QStringLiteral("file.cut"), QStringLiteral("file.copy") };
        QCOMPARE(saved(QStringLiteral("menus/hidden")).toStringList(), both);
        QCOMPARE(prefs.hiddenMenuEntries(), both);
        write("[appearance]\nappTheme=dark\n[menus]\nhidden=file.cut, file.copy, file.rename\n");
        prefs.showAllMenuEntries();
        QVERIFY(!saved(QStringLiteral("menus/hidden")).isValid());
        QVERIFY(prefs.hiddenMenuEntries().isEmpty());
        QCOMPARE(saved(QStringLiteral("appearance/appTheme")).toString(), QStringLiteral("dark"));
    }

    void orbitStartFollowsTheEffectiveStyle()
    {
        QVERIFY(writeFile(QStringLiteral("config/vela/themes/startmenu/ring.conf"), "startmenu-variant=orbit\n"));
        QVERIFY(writeFile(QStringLiteral("config/vela/themes/at-night.conf"), "dark.startmenu-variant=orbit\n"));
        write("[appearance]\nappTheme=dark\n[start]\nhidden=a.desktop\norbitHidden=b.desktop\n");
        Preferences prefs;
        const auto restore = qScopeGuard([&prefs, theme = prefs.visualTheme()] {
            prefs.setSurfaceStyle(QStringLiteral("startmenu"), QString());
            prefs.setVisualTheme(theme);
        });
        QVERIFY(!prefs.orbitStart());
        prefs.setStartShortcut(QStringLiteral("files"), false);
        prefs.setStartPinned(false);
        prefs.setSurfaceStyle(QStringLiteral("startmenu"), QStringLiteral("ring"));
        QVERIFY(prefs.orbitStart());
        QVERIFY(prefs.startPinned());
        QCOMPARE(prefs.startHidden(), QStringList { QStringLiteral("b.desktop") });
        QVERIFY(prefs.startShortcuts().contains(QStringLiteral("files")));
        Preferences other;
        other.setStartShortcut(QStringLiteral("music"), true);
        prefs.setStartShortcut(QStringLiteral("home"), true);
        QVERIFY(prefs.startShortcuts().contains(QStringLiteral("music")));
        prefs.showInStart(QStringLiteral("b.desktop"));
        QVERIFY(!saved(QStringLiteral("start/orbitHidden")).isValid());
        QCOMPARE(saved(QStringLiteral("start/hidden")).toStringList(), QStringList { QStringLiteral("a.desktop") });
        prefs.setSurfaceStyle(QStringLiteral("startmenu"), QString());
        QVERIFY(!prefs.orbitStart());
        QVERIFY(!prefs.startPinned());
        QVERIFY(!prefs.startShortcuts().contains(QStringLiteral("home")));
        prefs.showInStart(QStringLiteral("a.desktop"));

        prefs.setVisualTheme(QStringLiteral("at-night"));
        QVERIFY(prefs.orbitStart());
        QVERIFY(prefs.startShortcuts().contains(QStringLiteral("home")));
        prefs.setShellTheme(QStringLiteral("light"));
        QVERIFY(!prefs.orbitStart());
        QVERIFY(prefs.startHidden().isEmpty());
        prefs.setShellTheme(QStringLiteral("dark"));
        Preferences again;
        QVERIFY(again.orbitStart());
        QVERIFY(again.startPinned());
        QVERIFY(again.startHidden().isEmpty());
        again.setStartPinned(false);
        QCOMPARE(saved(QStringLiteral("start/orbitShowPinned")), QVariant(false));
        again.setStartPinned(true);
        QCOMPARE(saved(QStringLiteral("start/showPinned")), QVariant(false));
    }

    // Personalization > Start (docs/start-menu.md §10): the shortcuts beside
    // Power in their fixed order, the hidden apps shown again, the usage
    // history turned off and cleared.
    void startMenuSettings()
    {
        write("[appearance]\nappTheme=dark\n[start]\nhidden=a.desktop, b.desktop\n");
        Preferences prefs;
        QCOMPARE(prefs.startShortcuts(), (QStringList { QStringLiteral("settings"), QStringLiteral("files") }));
        prefs.setStartShortcut(QStringLiteral("trash"), true);
        prefs.setStartShortcut(QStringLiteral("documents"), true);
        prefs.setStartShortcut(QStringLiteral("files"), false);
        prefs.setStartShortcut(QStringLiteral("nonsense"), true);
        const QStringList chosen { QStringLiteral("settings"), QStringLiteral("documents"), QStringLiteral("trash") };
        QCOMPARE(prefs.startShortcuts(), chosen);
        QCOMPARE(saved(QStringLiteral("start/shortcuts")).toStringList(), chosen);

        // The ways to a letter of All apps: all but the keyboard's, then
        // as chosen, in their fixed order; all off is still a choice.
        QCOMPARE(prefs.startLetterFilter(), vela::start::defaultLetterFilter());
        prefs.setStartLetterOption(QStringLiteral("keyboard"), true);
        prefs.setStartLetterOption(QStringLiteral("swipe"), false);
        prefs.setStartLetterOption(QStringLiteral("nonsense"), true);
        QStringList ways = vela::start::letterFilterIds();
        ways.removeAll(QStringLiteral("swipe"));
        QCOMPARE(prefs.startLetterFilter(), ways);
        QCOMPARE(saved(QStringLiteral("start/letterFilter")).toStringList(), ways);
        for (const QString& id : vela::start::letterFilterIds()) {
            prefs.setStartLetterOption(id, false);
        }
        QVERIFY(prefs.startLetterFilter().isEmpty());
        QVERIFY(Preferences().startLetterFilter().isEmpty());
        prefs.setStartLetterOption(QStringLiteral("chip"), true);
        QCOMPARE(Preferences().startLetterFilter(), QStringList { QStringLiteral("chip") });

        QCOMPARE(prefs.startHidden(), (QStringList { QStringLiteral("a.desktop"), QStringLiteral("b.desktop") }));
        prefs.showInStart(QStringLiteral("a.desktop"));
        QCOMPARE(saved(QStringLiteral("start/hidden")).toStringList(), QStringList { QStringLiteral("b.desktop") });
        prefs.showInStart(QStringLiteral("b.desktop"));
        QVERIFY(prefs.startHidden().isEmpty());
        QVERIFY(!saved(QStringLiteral("start/hidden")).isValid()); // no key, not an empty list

        QVERIFY(prefs.rememberAppUsage());
        const qint64 before = QDateTime::currentSecsSinceEpoch();
        prefs.clearAppUsage();
        QVERIFY(saved(QStringLiteral("start/usageClearedAt")).toLongLong() >= before);
        // Pressed again at once: still a new request.
        const qint64 first = saved(QStringLiteral("start/usageClearedAt")).toLongLong();
        prefs.clearAppUsage();
        QVERIFY(saved(QStringLiteral("start/usageClearedAt")).toLongLong() != first);
        prefs.setRememberAppUsage(false);
        QCOMPARE(saved(QStringLiteral("start/rememberUsage")).toBool(), false);
        Preferences again;
        QVERIFY(!again.rememberAppUsage());
        QCOMPARE(again.startShortcuts(), chosen);
    }

    void findsTheLogoOnceTheIconThemeIsSet()
    {
        // Vela.Controls sets the icon theme after Preferences starts
        // (main.cpp): a logo only there is offered once refreshStartIcon()
        // looks again.
        const QByteArray release = qgetenv("VELA_OS_RELEASE");
        qputenv("VELA_OS_RELEASE", themedOsRelease().toUtf8());
        QIcon::setThemeSearchPaths({});
        write("[appearance]\nappTheme=dark\n[start]\nicon=distribution\n");
        Preferences prefs;
        QCOMPARE(prefs.distributionLogo(), QString());
        QCOMPARE(prefs.startIcon(), QStringLiteral("vela"));
        QSignalSpy start(&prefs, &Preferences::startChanged);
        QIcon::setThemeSearchPaths({ home().filePath(QStringLiteral("themes")) });
        QIcon::setThemeName(QStringLiteral("test"));
        prefs.refreshStartIcon();
        QCOMPARE(start.count(), 1);
        QCOMPARE(prefs.distributionName(), QStringLiteral("Themed"));
        QCOMPARE(prefs.distributionLogo(), QStringLiteral("themed-logo"));
        QCOMPARE(prefs.startIcon(), QStringLiteral("distribution"));
        QCOMPARE(prefs.startIconSource(), QStringLiteral("themed-logo"));
        prefs.refreshStartIcon();
        QCOMPARE(start.count(), 1);
        QIcon::setThemeSearchPaths({});
        qputenv("VELA_OS_RELEASE", release);
    }

    void startIcon()
    {
        Preferences prefs;
        QSignalSpy start(&prefs, &Preferences::startChanged);

        prefs.setStartIcon(QStringLiteral("orb")); // not a kind
        QCOMPARE(saved(QStringLiteral("start/icon")), QVariant());
        prefs.setStartIcon(QStringLiteral("vela")); // what it shows already
        QCOMPARE(start.count(), 0);

        prefs.setStartIcon(QStringLiteral("distribution"));
        QCOMPARE(prefs.startIcon(), QStringLiteral("distribution"));
        QCOMPARE(prefs.startIconSource(), prefs.distributionLogo());
        QCOMPARE(start.count(), 1);

        // A picture, as the file dialog gives it (a URL) or as a path.
        const QString picture = makeFile(QStringLiteral("sail.png"));
        prefs.setStartIcon(QStringLiteral("picture"), QUrl::fromLocalFile(picture).toString());
        QCOMPARE(prefs.startIcon(), QStringLiteral("picture"));
        QCOMPARE(prefs.startIconSource(), picture);
        QCOMPARE(saved(QStringLiteral("start/iconPicture")).toString(), picture);
        QCOMPARE(start.count(), 2);

        // Another picture: the same kind, a new source.
        const QString other = makeFile(QStringLiteral("other.png"));
        prefs.setStartIcon(QStringLiteral("picture"), other);
        QCOMPARE(prefs.startIconSource(), other);
        QCOMPARE(start.count(), 3);
        prefs.setStartIcon(QStringLiteral("picture"), picture);
        QCOMPARE(start.count(), 4);

        // One that isn't there, isn't a path or isn't a picture: ignored.
        const QString text = home().filePath(QStringLiteral("notes.png"));
        QFile notes(text);
        QVERIFY(notes.open(QIODevice::WriteOnly));
        notes.write("not a picture");
        notes.close();
        prefs.setStartIcon(QStringLiteral("picture"), text);
        QCOMPARE(prefs.startIconSource(), picture);
        QCOMPARE(saved(QStringLiteral("start/iconPicture")).toString(), picture);
        prefs.setStartIcon(QStringLiteral("picture"), home().filePath(QStringLiteral("nowhere.png")));
        prefs.setStartIcon(QStringLiteral("picture"), QStringLiteral("relative.png"));
        QCOMPARE(prefs.startIconSource(), picture);
        QCOMPARE(start.count(), 4);

        // Back to the sail, then "Picture" without a file: the one before.
        prefs.setStartIcon(QStringLiteral("vela"));
        QCOMPARE(prefs.startIconSource(), QString());
        QCOMPARE(saved(QStringLiteral("start/iconPicture")).toString(), picture);
        prefs.setStartIcon(QStringLiteral("picture"));
        QCOMPARE(prefs.startIconSource(), picture);
        QCOMPARE(start.count(), 6);

        // The picture gone: what the taskbar shows, the sail.
        QFile::remove(picture);
        prefs.reload();
        QCOMPARE(prefs.startIcon(), QStringLiteral("vela"));
        QCOMPARE(prefs.startIconSource(), QString());
    }

    void shellWriteFailure_data()
    {
        QTest::addColumn<QByteArray>("property");
        QTest::addColumn<QString>("key");
        QTest::addColumn<QVariant>("value");
        QTest::addColumn<bool>("present");
        struct Choice {
            const char* property = nullptr;
            const char* key = nullptr;
            QVariant value;
        };
        const QList<Choice> choices {
            { "accent", "appearance/accent", QColor(Qt::red) },
            { "accentSource", "appearance/accentSource", QStringLiteral("chosen") },
            { "shellTheme", "appearance/shellTheme", QStringLiteral("light") },
            { "taskbarAlignment", "taskbar/alignment", QStringLiteral("left") },
            { "endTask", "taskbar/endTask", false },
            { "taskView", "taskbar/taskView", false },
            { "taskbarAllScreens", "taskbar/allScreens", false },
            { "showDesktopCorner", "taskbar/showDesktopCorner", false },
            { "taskbarPosition", "taskbar/position", QStringLiteral("top") },
            { "orbitPosition", "taskbar/orbitPosition", QStringLiteral("bottom") },
            { "orbitCompact", "taskbar/orbitCompact", true },
            { "taskbarWindowsFrom", "taskbar/windowsFrom", QStringLiteral("all") },
            { "taskbarAppsOn", "taskbar/appsOn", QStringLiteral("window") },
            { "taskbarClickActive", "taskbar/clickActive", QStringLiteral("next") },
            { "taskbarAttention", "taskbar/attention", false },
            { "taskbarBadges", "taskbar/badges", false },
            { "taskbarProgress", "taskbar/progress", false },
            { "taskbarNumberHints", "taskbar/numberHints", false },
            { "desktopIcons", "desktop/showIcons", false },
            { "lockMediaControls", "lock/mediaControls", true },
            { "startPinned", "start/showPinned", false },
            { "clockDate", "taskbar/showDate", false },
            { "clock24", "clock/hours", false },
            { "clockSeconds", "taskbar/clockSeconds", true },
            { "notificationCount", "taskbar/notificationCount", false },
            { "doNotDisturb", "notifications/doNotDisturb", true },
            { "silenceWhileSharing", "notifications/silenceWhileSharing", false },
            { "batteryNotify", "battery/notify", false },
            { "batteryLowLevel", "battery/lowLevel", 10 },
            { "deviceBatteryNotify", "battery/devices", false },
            { "clipboardHistory", "clipboard/history", true },
        };
        for (const auto& choice : choices) {
            for (bool present : { false, true }) {
                const QByteArray name = QByteArray(choice.property) + (present ? "-existing" : "-absent");
                QTest::newRow(name.constData()) << QByteArray(choice.property) << QString::fromLatin1(choice.key)
                    << choice.value << present;
            }
        }
    }

    void shellWriteFailure()
    {
        QFETCH(QByteArray, property);
        QFETCH(QString, key);
        QFETCH(QVariant, value);
        QFETCH(bool, present);
        Preferences prefs;
        const QMetaProperty member = prefs.metaObject()->property(prefs.metaObject()->indexOfProperty(property));
        QVERIFY(member.isWritable());
        const QVariant original = member.read(&prefs);
        QVERIFY(original != value);
        if (present) {
            QSettings initial(confPath(), QSettings::IniFormat);
            initial.setValue(key, property == "clock24" ? QVariant(24) : original.toString());
            initial.sync();
            QCOMPARE(initial.status(), QSettings::NoError);
        }
        const QVariant previous = saved(key);
        QSignalSpy changed(&prefs, member.notifySignal());
        BlockedDirectory blocked;
        QVERIFY(blocked.block());
        QVERIFY(member.write(&prefs, value));
        QCOMPARE(member.read(&prefs), original);
        QVERIFY(prefs.saveError().contains(confPath()));
        QVERIFY(!prefs.saveError().contains(QStringLiteral("/vela/vela.conf")));
        QVERIFY(changed.count() >= 1); // re-evaluate a control even when the value stayed put
        QVERIFY(blocked.restore());
        // A different writer and deferred syncs must not resurrect the failed value.
        {
            QSettings other(confPath(), QSettings::IniFormat);
            other.setValue(QStringLiteral("test/probe"), true);
            other.sync();
            QCOMPARE(other.status(), QSettings::NoError);
            QCOMPARE(other.contains(key), present);
            QCOMPARE(other.value(key).toString(), previous.toString());
        }
        QCoreApplication::processEvents();
        prefs.reload();
        QCOMPARE(member.read(&prefs), original);
        changed.clear();
        QVERIFY(member.write(&prefs, value));
        QCOMPARE(member.read(&prefs), value);
        QCOMPARE(prefs.saveError(), QString());
        QCOMPARE(changed.count(), 1);
        Preferences reloaded;
        QCOMPARE(member.read(&reloaded), value);
    }

    void startIconFailureDoesNotQueueEitherKey_data()
    {
        QTest::addColumn<bool>("pictureBefore");
        QTest::newRow("absent-keys") << false;
        QTest::newRow("existing-picture") << true;
    }

    void startIconFailureDoesNotQueueEitherKey()
    {
        QFETCH(bool, pictureBefore);
        const QString oldPicture = makeFile(QStringLiteral("saved-start.png"));
        const QString newPicture = makeFile(QStringLiteral("rejected-start.png"));
        Preferences prefs;
        if (pictureBefore) prefs.setStartIcon(QStringLiteral("picture"), oldPicture);
        const QString kind = prefs.startIcon();
        const QString source = prefs.startIconSource();
        BlockedDirectory blocked;
        QVERIFY(blocked.block());
        prefs.setStartIcon(QStringLiteral("picture"), newPicture);
        QCOMPARE(prefs.startIcon(), kind);
        QCOMPARE(prefs.startIconSource(), source);
        QVERIFY(!prefs.saveError().isEmpty());
        QVERIFY(blocked.restore());
        prefs.setDesktopIcons(false); // includes a sync after the path became writable
        prefs.refreshStartIcon();
        prefs.reload();
        QCOMPARE(prefs.startIcon(), kind);
        QCOMPARE(prefs.startIconSource(), source);
        if (pictureBefore) {
            expectFreshShell({ { QStringLiteral("start/icon"), QStringLiteral("picture") },
                { QStringLiteral("start/iconPicture"), oldPicture } });
        } else {
            expectFreshShell({}, { QStringLiteral("start/icon"), QStringLiteral("start/iconPicture") });
        }
        prefs.setStartIcon(QStringLiteral("picture"), newPicture);
        QCOMPARE(prefs.startIconSource(), newPicture);
        QCOMPARE(prefs.saveError(), QString());
        expectFreshShell({ { QStringLiteral("start/icon"), QStringLiteral("picture") },
            { QStringLiteral("start/iconPicture"), newPicture } });
    }

    void wallpaperFailureKeepsThePictureAndHistoryTogether()
    {
        const QString oldPicture = makeFile(QStringLiteral("saved-wallpaper.png"));
        const QString newPicture = makeFile(QStringLiteral("rejected-wallpaper.png"));
        Preferences prefs;
        prefs.setWallpaper(oldPicture);
        const QStringList recent = prefs.recentWallpapers();
        QSignalSpy changed(&prefs, &Preferences::wallpaperChanged);
        BlockedDirectory blocked;
        QVERIFY(blocked.block());
        prefs.setWallpaper(newPicture);
        QCOMPARE(prefs.wallpaper(), oldPicture);
        QCOMPARE(prefs.recentWallpapers(), recent);
        QVERIFY(changed.count() >= 1);
        QVERIFY(blocked.restore());
        prefs.setClockSeconds(true);
        expectFreshShell({ { QStringLiteral("appearance/wallpaper"), oldPicture },
            { QStringLiteral("appearance/recentWallpapers"), recent },
            { QStringLiteral("taskbar/clockSeconds"), true } });
        prefs.reload();
        QCOMPARE(prefs.wallpaper(), oldPicture);
        prefs.setWallpaper(newPicture);
        QCOMPARE(prefs.wallpaper(), newPicture);
        QCOMPARE(prefs.recentWallpapers().first(), newPicture);
        QCOMPARE(prefs.saveError(), QString());
    }

    void shellAndCompositorErrorsStayIndependent_data()
    {
        QTest::addColumn<bool>("shellFirst");
        QTest::newRow("repair-shell-first") << true;
        QTest::newRow("repair-compositor-first") << false;
    }

    void shellAndCompositorErrorsStayIndependent()
    {
        QFETCH(bool, shellFirst);
        QVERIFY(writeFile(QStringLiteral("config/vela/vela.conf"), "screen-off=10\n"));
        Preferences prefs;
        BlockedDirectory shell;
        BlockedDirectory compositor(home().filePath(QStringLiteral("config/vela")));
        QVERIFY(shell.block());
        QVERIFY(compositor.block());
        prefs.setClockSeconds(true);
        prefs.setScreenOffMinutes(3);
        QVERIFY(prefs.saveError().contains(confPath()));
        QVERIFY(prefs.saveError().contains(QStringLiteral("/vela/vela.conf")));
        prefs.reload(); // the compositor reload must not replace the shell error
        QVERIFY(prefs.saveError().contains(confPath()));
        if (shellFirst) {
            QVERIFY(shell.restore());
            prefs.setClockSeconds(true);
            QVERIFY(!prefs.saveError().contains(confPath()));
            QVERIFY(prefs.saveError().contains(QStringLiteral("/vela/vela.conf")));
            QVERIFY(compositor.restore());
            prefs.setScreenOffMinutes(3);
        } else {
            QVERIFY(compositor.restore());
            prefs.setScreenOffMinutes(3);
            QVERIFY(prefs.saveError().contains(confPath()));
            QVERIFY(!prefs.saveError().contains(QStringLiteral("/vela/vela.conf")));
            QVERIFY(shell.restore());
            prefs.setClockSeconds(true);
        }
        QCOMPARE(prefs.saveError(), QString());
    }

    void appModeFailureDoesNotLaunchAppearanceHelpers()
    {
        const QByteArray originalPath = qgetenv("PATH");
        const QString originalIcons = QIcon::themeName();
        const QStringList originalSearch = QIcon::themeSearchPaths();
        const QPalette originalPalette = QGuiApplication::palette();
        const auto restore = qScopeGuard([&] {
            qputenv("PATH", originalPath);
            qunsetenv("VELA_TEST_MODE_PROBE");
            QIcon::setThemeName(originalIcons);
            QIcon::setThemeSearchPaths(originalSearch);
            QGuiApplication::setPalette(originalPalette);
        });
        const QString bin = home().filePath(QStringLiteral("mode-bin"));
        const QString probe = home().filePath(QStringLiteral("mode-probe"));
        QVERIFY(QFile::remove(probe) || !QFileInfo::exists(probe));
        for (const QString& helper : { QStringLiteral("gsettings"), QStringLiteral("plasma-apply-colorscheme"),
                 QStringLiteral("kwriteconfig6") }) {
            const QString relative = QStringLiteral("mode-bin/") + helper;
            QVERIFY(writeFile(relative, "#!/bin/sh\nprintf '%s\\n' \"$*\" >> \"$VELA_TEST_MODE_PROBE\"\n"));
            QVERIFY(QFile::setPermissions(home().filePath(relative),
                QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
        }
        qputenv("PATH", bin.toUtf8());
        qputenv("VELA_TEST_MODE_PROBE", probe.toUtf8());
        // No light/dark variants exist for this private icon theme, so a
        // successful test cannot launch the absolute plasma-changeicons helper.
        QIcon::setThemeName(QStringLiteral("preferences-test-icons"));
        QIcon::setThemeSearchPaths({ home().filePath(QStringLiteral("private-icons")) });
        Preferences prefs;
        BlockedDirectory blocked;
        QVERIFY(blocked.block());
        prefs.setAppTheme(QStringLiteral("light"));
        QCOMPARE(prefs.appTheme(), QStringLiteral("dark"));
        QVERIFY(!prefs.saveError().isEmpty());
        QCOMPARE(QIcon::themeName(), QStringLiteral("preferences-test-icons"));
        QCOMPARE(QGuiApplication::palette(), originalPalette);
        QTest::qWait(100);
        QVERIFY(!QFileInfo::exists(probe));
        QVERIFY(blocked.restore());
        prefs.setAppTheme(QStringLiteral("light"));
        QCOMPARE(prefs.appTheme(), QStringLiteral("light"));
        QCOMPARE(prefs.saveError(), QString());
        const auto calls = [&] {
            QFile file(probe);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        QTRY_VERIFY_WITH_TIMEOUT(calls().contains("set org.gnome.desktop.interface color-scheme prefer-light"), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(calls().contains("BreezeLight"), 5000);
        expectFreshShell({ { QStringLiteral("appearance/appTheme"), QStringLiteral("light") } });
    }

    // Without KDE (no kwriteconfig6 on PATH): every font key in KDE's own
    // format, the real [General] section, commas and no quotes, each key
    // keeping its size and weight.
    void systemFontWithoutKde()
    {
        const QByteArray originalPath = qgetenv("PATH");
        const auto restore = qScopeGuard([&] {
            qputenv("PATH", originalPath);
            QFile::remove(home().filePath(QStringLiteral("config/kdeglobals")));
        });
        const QString bin = home().filePath(QStringLiteral("no-kde-bin"));
        QVERIFY(QDir().mkpath(bin));
        qputenv("PATH", bin.toUtf8());

        const QStringList families = QFontDatabase::families();
        if (families.size() < 2) QSKIP("Two font families are needed.");
        const QString before = families[0];
        const QString chosen = families[1];
        // As Plasma 6 writes them (QFont::toString()).
        const QByteArray bold = QFont(before, 14, QFont::Bold).toString().toUtf8();
        const QByteArray title = QFont(before, 11, QFont::Normal).toString().toUtf8();
        QVERIFY(writeFile(QStringLiteral("config/kdeglobals"),
            "[General]\nColorScheme=BreezeDark\nfont=" + bold + "\n\n[WM]\nactiveFont=" + title + "\n"));

        Preferences prefs;
        QCOMPARE(prefs.systemFont(), before);
        QSignalSpy changed(&prefs, &Preferences::desktopThemesChanged);
        prefs.setSystemFont(chosen);
        QCOMPARE(changed.count(), 1);
        QCOMPARE(prefs.systemFont(), chosen);
        QCOMPARE(prefs.saveError(), QString());

        const QString path = home().filePath(QStringLiteral("config/kdeglobals"));
        const auto font = [&](const QString& group, const QString& key) {
            QFont font;
            const std::optional<QString> value = vela::kde::read(path, group, key);
            return value && font.fromString(*value) ? std::optional(font) : std::nullopt;
        };
        const std::optional<QFont> general = font(QStringLiteral("General"), QStringLiteral("font"));
        QVERIFY(general);
        QCOMPARE(general->family(), chosen);
        QCOMPARE(general->pointSize(), 14);
        QCOMPARE(general->weight(), QFont::Bold);
        const std::optional<QFont> titleFont = font(QStringLiteral("WM"), QStringLiteral("activeFont"));
        QVERIFY(titleFont);
        QCOMPARE(titleFont->family(), chosen);
        QCOMPARE(titleFont->pointSize(), 11);
        QCOMPARE(titleFont->weight(), QFont::Normal);
        for (const QString& key : { QStringLiteral("menuFont"), QStringLiteral("toolBarFont") }) {
            const std::optional<QFont> other = font(QStringLiteral("General"), key);
            QVERIFY2(other, qPrintable(key));
            QCOMPARE(other->family(), chosen);
            QCOMPARE(other->pointSize(), 14); // from the general font
        }
        // KDE's smallest readable font is 8 points, not the general size.
        const std::optional<QFont> smallest = font(QStringLiteral("General"), QStringLiteral("smallestReadableFont"));
        QVERIFY(smallest);
        QCOMPARE(smallest->family(), chosen);
        QCOMPARE(smallest->pointSize(), 8);
        // As KDE writes it: unquoted, in the real [General], the rest kept.
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray text = file.readAll();
        QVERIFY(text.startsWith("[General]\nColorScheme=BreezeDark\nfont=" + chosen.toUtf8() + ",14,"));
        QVERIFY(!text.contains('"'));
        QVERIFY(!text.contains("%General"));
    }

    // The font list: every installed family, sorted as people read it, and
    // a family KDE names but that isn't installed first, so the list can
    // show it. Only an installed family, and only a new one, is written.
    void systemFontList()
    {
        const auto restore = qScopeGuard([&] { QFile::remove(home().filePath(QStringLiteral("config/kdeglobals"))); });
        QStringList sorted = QFontDatabase::families();
        sorted.sort(Qt::CaseInsensitive);
        QVERIFY(writeFile(
            QStringLiteral("config/kdeglobals"), "[General]\nfont=Vela Missing Family,10,-1,5,400,0,0,0,0,0\n"));
        Preferences prefs;
        QCOMPARE(prefs.systemFont(), QStringLiteral("Vela Missing Family"));
        QCOMPARE(prefs.systemFonts(), QStringList { QStringLiteral("Vela Missing Family") } + sorted);

        const auto readFile = [&](const QString& relative) {
            QFile file(home().filePath(relative));
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        const QByteArray before = readFile(QStringLiteral("config/kdeglobals"));
        QSignalSpy changed(&prefs, &Preferences::desktopThemesChanged);
        prefs.setSystemFont(QStringLiteral("Vela Missing Family")); // already it
        prefs.setSystemFont(QStringLiteral("Vela Other Missing Family")); // not installed
        QCOMPARE(changed.count(), 0);
        QCOMPARE(readFile(QStringLiteral("config/kdeglobals")), before);

        // An installed family is listed once, where it sorts.
        if (!sorted.isEmpty()) {
            QVERIFY(writeFile(QStringLiteral("config/kdeglobals"),
                "[General]\nfont=" + QFont(sorted.constFirst(), 10).toString().toUtf8() + "\n"));
            QCOMPARE(prefs.systemFonts(), sorted);
            prefs.setSystemFont(sorted.constFirst()); // already it
            QCOMPARE(changed.count(), 0);
        }
    }

    // A theme named in Settings is the theme written, also in the dark mode
    // where Vela shows its -dark variant; a cursor theme (index.theme with
    // no icon directories) is offered only as a cursor theme.
    void iconAndCursorThemes()
    {
        const auto restore = qScopeGuard([&] {
            QFile::remove(home().filePath(QStringLiteral("config/kdeglobals")));
            QFile::remove(home().filePath(QStringLiteral("config/kcminputrc")));
        });
        const QByteArray icons = "[Icon Theme]\nName=Test\nDirectories=16x16/apps\n[16x16/apps]\nSize=16\n";
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-test/index.theme"), icons));
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-test-dark/index.theme"), icons));
        QVERIFY(writeFile(QStringLiteral("home/.icons/vela-legacy/index.theme"), icons));
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-pointer/index.theme"), "[Icon Theme]\nName=Pointer\n"));
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-pointer/cursors/left_ptr"), "x"));

        CompositorSocket compositor;
        QVERIFY(compositor.listening());
        Preferences prefs;
        QVERIFY(!prefs.light());
        QVERIFY(prefs.iconThemes().contains(QStringLiteral("vela-test")));
        QVERIFY(prefs.iconThemes().contains(QStringLiteral("vela-legacy")));
        QVERIFY(!prefs.iconThemes().contains(QStringLiteral("vela-pointer")));
        QVERIFY(prefs.cursorThemes().contains(QStringLiteral("vela-pointer")));
        QVERIFY(!prefs.cursorThemes().contains(QStringLiteral("vela-test")));

        prefs.setIconTheme(QStringLiteral("vela-test"));
        QCOMPARE(vela::kde::read(home().filePath(QStringLiteral("config/kdeglobals")), QStringLiteral("Icons"),
                     QStringLiteral("Theme")),
            QStringLiteral("vela-test"));
        QCOMPARE(prefs.iconTheme(), QStringLiteral("vela-test"));
        QCOMPARE(QIcon::themeName(), QStringLiteral("vela-test-dark"));
        QTRY_VERIFY(compositor.commands().contains("reload-icons")); // the title bars
        // Not installed: nothing written.
        prefs.setIconTheme(QStringLiteral("vela-missing"));
        QCOMPARE(prefs.iconTheme(), QStringLiteral("vela-test"));

        prefs.setCursorTheme(QStringLiteral("vela-pointer"));
        QCOMPARE(vela::kde::read(home().filePath(QStringLiteral("config/kcminputrc")), QStringLiteral("Mouse"),
                     QStringLiteral("cursorTheme")),
            QStringLiteral("vela-pointer"));
        QCOMPARE(prefs.cursorTheme(), QStringLiteral("vela-pointer"));
        QCOMPARE(prefs.saveError(), QString());
        QTRY_VERIFY(compositor.commands().contains("reload-cursor"));
        // Its "cursor" is no Xcursor file: no sizes to snap to.
        QCOMPARE(prefs.cursorSizes(), QList<int>());
        // The theme already chosen: nothing written, nothing to tell.
        QSignalSpy changed(&prefs, &Preferences::desktopThemesChanged);
        prefs.setCursorTheme(QStringLiteral("vela-pointer"));
        QCOMPARE(changed.count(), 0);
    }

    // "System default" for the font and the cursor size: the user's keys
    // removed (the font's five), the files below then decide.
    void fontAndSizeGoBackToTheSystems()
    {
        const auto restore = qScopeGuard([&] {
            QFile::remove(home().filePath(QStringLiteral("config/kdeglobals")));
            QFile::remove(home().filePath(QStringLiteral("config/kdedefaults/kdeglobals")));
            QFile::remove(home().filePath(QStringLiteral("config/kcminputrc")));
            QFile::remove(home().filePath(QStringLiteral("config/kdedefaults/kcminputrc")));
        });
        const QStringList families = QFontDatabase::families();
        if (families.size() < 2) QSKIP("Two font families are needed.");
        const QByteArray mine = QFont(families[0], 10).toString().toUtf8();
        const QByteArray theirs = QFont(families[1], 10).toString().toUtf8();
        QVERIFY(writeFile(QStringLiteral("config/kdeglobals"),
            "[General]\nColorScheme=x\nfont=" + mine + "\nmenuFont=" + mine + "\nsmallestReadableFont=" + mine
                + "\ntoolBarFont=" + mine + "\n[WM]\nactiveFont=" + mine + "\n"));
        QVERIFY(writeFile(QStringLiteral("config/kdedefaults/kdeglobals"), "[General]\nfont=" + theirs + "\n"));
        QVERIFY(writeFile(QStringLiteral("config/kcminputrc"), "[Mouse]\ncursorSize=48\n"));
        QVERIFY(writeFile(QStringLiteral("config/kdedefaults/kcminputrc"), "[Mouse]\ncursorSize=36\n"));
        CompositorSocket compositor;
        QVERIFY(compositor.listening());
        Preferences prefs;
        QCOMPARE(prefs.systemFontChoice(), families[0]);
        QCOMPARE(prefs.defaultSystemFont(), families[1]);
        prefs.setSystemFont(QString());
        QCOMPARE(prefs.systemFontChoice(), QString());
        QCOMPARE(prefs.systemFont(), families[1]);
        const QString path = home().filePath(QStringLiteral("config/kdeglobals"));
        for (const auto& [group, key] : { std::pair { "General", "font" }, std::pair { "General", "menuFont" },
                 std::pair { "General", "smallestReadableFont" }, std::pair { "General", "toolBarFont" },
                 std::pair { "WM", "activeFont" } }) {
            QCOMPARE(vela::kde::read(path, QLatin1String(group), QLatin1String(key)), std::nullopt);
        }
        QCOMPARE(vela::kde::read(path, QStringLiteral("General"), QStringLiteral("ColorScheme")), QStringLiteral("x"));
        QTRY_VERIFY(compositor.commands().contains("reload-font"));

        QVERIFY(prefs.cursorSizeChosen());
        QCOMPARE(prefs.cursorSize(), 48);
        prefs.resetCursorSize();
        QVERIFY(!prefs.cursorSizeChosen());
        QCOMPARE(prefs.cursorSize(), 36);
        QTRY_VERIFY(compositor.commands().contains("reload-cursor"));
    }

    // A choice made in KDE while Settings is open shows at once; a change
    // of the files that leaves what the page shows as it was says nothing.
    void kdeChangesShowWhileOpen()
    {
        const auto restore = qScopeGuard([&] { QFile::remove(home().filePath(QStringLiteral("config/kcminputrc"))); });
        QVERIFY(writeFile(QStringLiteral("config/kcminputrc"), "[Mouse]\ncursorSize=24\n"));
        Preferences prefs;
        QSignalSpy changed(&prefs, &Preferences::desktopThemesChanged);
        QSaveFile file(home().filePath(QStringLiteral("config/kcminputrc")));
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write("[Mouse]\ncursorSize=48\n") > 0 && file.commit());
        QTRY_COMPARE(changed.count(), 1);
        QCOMPARE(prefs.cursorSize(), 48);
        QSaveFile same(home().filePath(QStringLiteral("config/kcminputrc")));
        QVERIFY(same.open(QIODevice::WriteOnly) && same.write("[Mouse]\ncursorSize=48\n[Other]\nx=1\n") > 0
            && same.commit());
        QTest::qWait(500);
        QCOMPARE(changed.count(), 1);
        // Shown again (reload()): nothing new, nothing said.
        prefs.reload();
        QCOMPARE(changed.count(), 1);
    }

    // The lists as KDE's settings show them: each theme by its name, a
    // hidden one (hicolor) only when chosen, a -dark variant as its plain
    // theme (Vela shows the mode's variant of either), and "System default"
    // first, naming what it is, which removes the user's own choice.
    void themeListsAsKdeShowsThem()
    {
        const auto restore = qScopeGuard([&] {
            QFile::remove(home().filePath(QStringLiteral("config/kdeglobals")));
            QFile::remove(home().filePath(QStringLiteral("config/kdedefaults/kdeglobals")));
            QFile::remove(home().filePath(QStringLiteral("config/kcminputrc")));
            QFile::remove(home().filePath(QStringLiteral("config/kdedefaults/kcminputrc")));
        });
        const auto icons = [](const QByteArray& name, bool hidden = false) {
            return "[Icon Theme]\nName=" + name + "\nDirectories=16x16/apps\n" + (hidden ? "Hidden=true\n" : "")
                + "[16x16/apps]\nSize=16\n";
        };
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-shade/index.theme"), icons("Shade")));
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-shade-dark/index.theme"), icons("Shade Dark")));
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-alone-dark/index.theme"), icons("Alone Dark")));
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-fallback/index.theme"), icons("Fallback", true)));
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-twin-a/index.theme"), icons("Twin")));
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-twin-b/index.theme"), icons("Twin")));
        QVERIFY(writeFile(QStringLiteral("config/kdedefaults/kdeglobals"), "[Icons]\nTheme=vela-shade-dark\n"));
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-arrow/index.theme"), "[Icon Theme]\nName=Arrow\n"));
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-arrow/cursors/left_ptr"), "x"));
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-nameless/cursors/default"), "x"));
        QVERIFY(writeFile(QStringLiteral("config/kdedefaults/kcminputrc"), "[Mouse]\ncursorTheme=vela-arrow\n"));

        CompositorSocket compositor;
        QVERIFY(compositor.listening());
        Preferences prefs;
        const auto texts = [](const QVariantList& choices) {
            QStringList out;
            for (const QVariant& entry : choices) {
                out.append(entry.toMap().value(QStringLiteral("text")).toString());
            }
            return out;
        };
        const auto values = [](const QVariantList& choices) {
            QStringList out;
            for (const QVariant& entry : choices) {
                out.append(entry.toMap().value(QStringLiteral("value")).toString());
            }
            return out;
        };
        // Only the test's themes: the list is sorted by name.
        QStringList iconTexts = texts(prefs.iconThemeChoices());
        QCOMPARE(iconTexts.constFirst(), QStringLiteral("System default (Shade)"));
        QCOMPARE(values(prefs.iconThemeChoices()).constFirst(), QString());
        QVERIFY(iconTexts.contains(QStringLiteral("Shade")));
        QVERIFY(!iconTexts.contains(QStringLiteral("Shade Dark")));
        QVERIFY(iconTexts.contains(QStringLiteral("Alone Dark"))); // no plain theme to stand for it
        QVERIFY(!iconTexts.contains(QStringLiteral("Fallback")));
        QVERIFY(iconTexts.contains(QStringLiteral("Twin (vela-twin-a)")));
        QVERIFY(iconTexts.contains(QStringLiteral("Twin (vela-twin-b)")));
        QCOMPARE(prefs.iconThemeChoice(), QString());
        QCOMPARE(prefs.iconTheme(), QStringLiteral("vela-shade-dark"));

        // The hidden one, chosen elsewhere: listed, as chosen.
        QVERIFY(writeFile(QStringLiteral("config/kdeglobals"), "[Icons]\nTheme=vela-fallback\n"));
        QCOMPARE(prefs.iconThemeChoice(), QStringLiteral("vela-fallback"));
        QVERIFY(texts(prefs.iconThemeChoices()).contains(QStringLiteral("Fallback")));
        // "vela-shade-dark" as the user's own (as an earlier Vela wrote it):
        // the list's Shade, and choosing Shade writes nothing.
        QVERIFY(writeFile(QStringLiteral("config/kdeglobals"), "[Icons]\nTheme=vela-shade-dark\n"));
        QCOMPARE(prefs.iconThemeChoice(), QStringLiteral("vela-shade"));
        QSignalSpy changed(&prefs, &Preferences::desktopThemesChanged);
        prefs.setIconTheme(QStringLiteral("vela-shade"));
        QCOMPARE(changed.count(), 0);
        // Back to the system's default: the user's key goes.
        prefs.setIconTheme(QString());
        QCOMPARE(changed.count(), 1);
        QCOMPARE(vela::kde::read(home().filePath(QStringLiteral("config/kdeglobals")), QStringLiteral("Icons"),
                     QStringLiteral("Theme")),
            std::nullopt);
        QCOMPARE(prefs.iconThemeChoice(), QString());
        QTRY_VERIFY(compositor.commands().contains("reload-icons"));

        // Cursors: by name (a theme without index.theme by its directory),
        // no Hidden or variant rule, the Global Theme's as the default.
        const QStringList cursorTexts = texts(prefs.cursorThemeChoices());
        QCOMPARE(cursorTexts.constFirst(), QStringLiteral("System default (Arrow)"));
        QVERIFY(cursorTexts.contains(QStringLiteral("Arrow")));
        QVERIFY(cursorTexts.contains(QStringLiteral("vela-nameless")));
        QCOMPARE(prefs.cursorTheme(), QStringLiteral("vela-arrow"));
        prefs.setCursorTheme(QStringLiteral("vela-nameless"));
        QCOMPARE(prefs.cursorThemeChoice(), QStringLiteral("vela-nameless"));
        prefs.setCursorTheme(QString());
        QCOMPARE(prefs.cursorThemeChoice(), QString());
        QCOMPARE(prefs.cursorTheme(), QStringLiteral("vela-arrow"));
        QCOMPARE(vela::kde::read(home().filePath(QStringLiteral("config/kcminputrc")), QStringLiteral("Mouse"),
                     QStringLiteral("cursorTheme")),
            std::nullopt);
    }

    // A new cursor theme not drawn at the size in use: the size goes to its
    // nearest, in the same write; one it is drawn at stays.
    void cursorSizeFollowsTheTheme()
    {
        const auto restore = qScopeGuard([&] { QFile::remove(home().filePath(QStringLiteral("config/kcminputrc"))); });
        const auto xcursor = [](std::initializer_list<quint32> sizes) {
            QByteArray data("Xcur");
            const auto word = [&](quint32 value) {
                const quint32 little = qToLittleEndian(value);
                data.append(reinterpret_cast<const char*>(&little), 4);
            };
            word(16);
            word(0x10000);
            word(quint32(sizes.size()));
            for (const quint32 size : sizes) {
                word(0xfffd0002u);
                word(size);
                word(0);
            }
            return data;
        };
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-small/index.theme"), "[Icon Theme]\nName=Small\n"));
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-small/cursors/default"), xcursor({ 24, 36 })));
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-large/index.theme"), "[Icon Theme]\nName=Large\n"));
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-large/cursors/default"), xcursor({ 32, 48, 64 })));
        QVERIFY(writeFile(QStringLiteral("config/kcminputrc"), "[Mouse]\ncursorTheme=vela-small\ncursorSize=36\n"));
        Preferences prefs;
        prefs.setCursorTheme(QStringLiteral("vela-large"));
        QCOMPARE(prefs.cursorTheme(), QStringLiteral("vela-large"));
        QCOMPARE(prefs.cursorSize(), 32);
        QCOMPARE(vela::kde::read(home().filePath(QStringLiteral("config/kcminputrc")), QStringLiteral("Mouse"),
                     QStringLiteral("cursorSize")),
            QStringLiteral("32"));
        prefs.setCursorSize(48);
        prefs.setCursorTheme(QStringLiteral("vela-small"));
        QCOMPARE(prefs.cursorSize(), 36);
        prefs.setCursorSize(24);
        prefs.setCursorTheme(QStringLiteral("vela-large"));
        QCOMPARE(prefs.cursorSize(), 32); // the nearest to 24
        prefs.setCursorSize(48);
        QCOMPARE(prefs.cursorSize(), 48);
        prefs.setCursorTheme(QStringLiteral("vela-small"));
        QCOMPARE(prefs.cursorSize(), 36);
    }

    // The sizes a cursor theme is drawn at, from its Xcursor file (or the
    // theme it inherits): − and + step through them, a typed size goes to
    // the nearest, and only those are written to kcminputrc.
    void cursorSizes()
    {
        const auto restore = qScopeGuard([&] { QFile::remove(home().filePath(QStringLiteral("config/kcminputrc"))); });
        // A table of contents with images at 36, 24 and 48 (a comment chunk
        // at 99 too, which is no size) and no pixels: only the table is read.
        QByteArray xcursor("Xcur");
        const auto word = [&](quint32 value) {
            const quint32 little = qToLittleEndian(value);
            xcursor.append(reinterpret_cast<const char*>(&little), 4);
        };
        word(16);
        word(0x10000);
        word(4);
        for (const auto& [type, size] : { std::pair { 0xfffd0002u, 36u }, std::pair { 0xfffd0002u, 24u },
                 std::pair { 0xfffe0001u, 99u }, std::pair { 0xfffd0002u, 48u } }) {
            word(type);
            word(size);
            word(0);
        }
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-sized/index.theme"), "[Icon Theme]\nName=Sized\n"));
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-sized/cursors/default"), xcursor));
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-heir/index.theme"),
            "[Icon Theme]\nName=Heir\nInherits=vela-missing, vela-sized\n"));
        QVERIFY(writeFile(QStringLiteral("config/kcminputrc"), "[Mouse]\ncursorTheme=vela-sized\n"));
        // The same table behind another magic: no Xcursor file, no sizes.
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-not-xcursor/index.theme"), "[Icon Theme]\nName=Not\n"));
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-not-xcursor/cursors/default"), "Nope" + xcursor.mid(4)));

        Preferences prefs;
        QCOMPARE(prefs.cursorSize(), 24);
        QCOMPARE(prefs.cursorSizes(), (QList<int> { 24, 36, 48 }));
        // − and + go to the theme's sizes, and stop at its ends.
        QCOMPARE(prefs.steppedCursorSize(24, 1), 36);
        QCOMPARE(prefs.steppedCursorSize(36, 1), 48);
        QCOMPARE(prefs.steppedCursorSize(48, 1), 48);
        QCOMPARE(prefs.steppedCursorSize(48, -1), 36);
        QCOMPARE(prefs.steppedCursorSize(24, -1), 24);
        QCOMPARE(prefs.steppedCursorSize(30, 1), 36); // from a size set elsewhere
        QCOMPARE(prefs.steppedCursorSize(30, -1), 24);
        // A typed size goes to the nearest; halfway, the smaller (as wlroots).
        QCOMPARE(prefs.nearestCursorSize(25), 24);
        QCOMPARE(prefs.nearestCursorSize(31), 36);
        QCOMPARE(prefs.nearestCursorSize(30), 24);
        QCOMPARE(prefs.nearestCursorSize(4096), 48);
        QCOMPARE(prefs.nearestCursorSize(-3), 24);

        QSignalSpy changed(&prefs, &Preferences::desktopThemesChanged);
        prefs.setCursorSize(44); // typed: written as the theme's 48
        QCOMPARE(changed.count(), 1);
        QCOMPARE(prefs.cursorSize(), 48);
        QCOMPARE(vela::kde::read(home().filePath(QStringLiteral("config/kcminputrc")), QStringLiteral("Mouse"),
                     QStringLiteral("cursorSize")),
            QStringLiteral("48"));
        QCOMPARE(vela::kde::read(home().filePath(QStringLiteral("config/kcminputrc")), QStringLiteral("Mouse"),
                     QStringLiteral("cursorTheme")),
            QStringLiteral("vela-sized"));
        // Already that size: nothing written, but the field is told to show it.
        prefs.setCursorSize(4096);
        QCOMPARE(prefs.cursorSize(), 48);
        QCOMPARE(changed.count(), 2);

        // No cursors of its own: the sizes of the theme it inherits.
        QVERIFY(writeFile(QStringLiteral("config/kcminputrc"), "[Mouse]\ncursorTheme=vela-heir\ncursorSize=30\n"));
        QCOMPARE(prefs.cursorSize(), 30); // as written elsewhere
        QCOMPARE(prefs.cursorSizes(), (QList<int> { 24, 36, 48 }));
        QCOMPARE(prefs.nearestCursorSize(prefs.cursorSize()), 24); // what the field shows
        QVERIFY(writeFile(QStringLiteral("config/kcminputrc"), "[Mouse]\ncursorTheme=vela-not-xcursor\n"));
        QCOMPARE(prefs.cursorSizes(), QList<int>());
        // Nothing readable: every size from 8 to 256, one by one.
        QVERIFY(writeFile(QStringLiteral("config/kcminputrc"), "[Mouse]\ncursorTheme=vela-missing\ncursorSize=999\n"));
        QCOMPARE(prefs.cursorSize(), 24);
        QCOMPARE(prefs.cursorSizes(), QList<int>());
        QCOMPARE(prefs.nearestCursorSize(25), 25);
        QCOMPARE(prefs.nearestCursorSize(300), 256);
        QCOMPARE(prefs.nearestCursorSize(2), 8);
        QCOMPARE(prefs.steppedCursorSize(24, 1), 25);
        QCOMPARE(prefs.steppedCursorSize(8, -1), 8);
        QCOMPARE(prefs.steppedCursorSize(256, 1), 256);

        // XCURSOR_SIZE only within the same range, as the compositor takes it.
        const QByteArray originalSize = qgetenv("XCURSOR_SIZE");
        const auto restoreSize = qScopeGuard([&] {
            if (originalSize.isNull()) {
                qunsetenv("XCURSOR_SIZE");
            } else {
                qputenv("XCURSOR_SIZE", originalSize);
            }
        });
        qputenv("XCURSOR_SIZE", "32");
        QCOMPARE(prefs.cursorSize(), 32);
        qputenv("XCURSOR_SIZE", "1000");
        QCOMPARE(prefs.cursorSize(), 24);
        qputenv("XCURSOR_SIZE", "4");
        QCOMPARE(prefs.cursorSize(), 24);
    }

    // KDE's immutable mark: nothing written, the choice shown as it is, and
    // Settings says which file it could not write.
    void lockedKdeChoiceIsReported()
    {
        const auto restore = qScopeGuard([&] { QFile::remove(home().filePath(QStringLiteral("config/kcminputrc"))); });
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-pointer/index.theme"), "[Icon Theme]\nName=Pointer\n"));
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-pointer/cursors/left_ptr"), "x"));
        QVERIFY(writeFile(QStringLiteral("config/kcminputrc"), "[Mouse][$i]\ncursorTheme=locked\n"));
        Preferences prefs;
        QSignalSpy changed(&prefs, &Preferences::desktopThemesChanged);
        prefs.setCursorTheme(QStringLiteral("vela-pointer"));
        QCOMPARE(changed.count(), 1);
        QCOMPARE(prefs.cursorTheme(), QStringLiteral("locked"));
        QVERIFY(prefs.saveError().contains(home().filePath(QStringLiteral("config/kcminputrc"))));
        QVERIFY(writeFile(QStringLiteral("config/kcminputrc"), "[Mouse]\ncursorTheme=locked\n"));
        prefs.setCursorTheme(QStringLiteral("vela-pointer"));
        QCOMPARE(prefs.cursorTheme(), QStringLiteral("vela-pointer"));
        QCOMPARE(prefs.saveError(), QString());
    }

    // KDE's cascade: a Global Theme's cursor (kdedefaults) when the user's
    // file names none, and a choice the system makes immutable refused (KDE
    // would ignore it), with the user's file named.
    void kdeChoicesFollowTheCascade()
    {
        const auto restore = qScopeGuard([&] {
            QFile::remove(home().filePath(QStringLiteral("config/kcminputrc")));
            QFile::remove(home().filePath(QStringLiteral("config/kdedefaults/kcminputrc")));
            QFile::remove(home().filePath(QStringLiteral("system-config/kcminputrc")));
        });
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-pointer/index.theme"), "[Icon Theme]\nName=Pointer\n"));
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-pointer/cursors/left_ptr"), "x"));
        QVERIFY(writeFile(
            QStringLiteral("config/kdedefaults/kcminputrc"), "[Mouse]\ncursorTheme=vela-global\ncursorSize=36\n"));
        QVERIFY(writeFile(QStringLiteral("config/kcminputrc"), "[Mouse]\ncursorSize=32\n"));
        Preferences prefs;
        QCOMPARE(prefs.cursorTheme(), QStringLiteral("vela-global"));
        QCOMPARE(prefs.cursorSize(), 32);

        QVERIFY(writeFile(QStringLiteral("system-config/kcminputrc"), "[Mouse]\ncursorTheme[$i]=vela-admin\n"));
        QCOMPARE(prefs.cursorTheme(), QStringLiteral("vela-admin"));
        QSignalSpy changed(&prefs, &Preferences::desktopThemesChanged);
        prefs.setCursorTheme(QStringLiteral("vela-pointer"));
        QCOMPARE(changed.count(), 1);
        QCOMPARE(prefs.cursorTheme(), QStringLiteral("vela-admin"));
        QVERIFY(prefs.saveError().contains(home().filePath(QStringLiteral("config/kcminputrc"))));
        QVERIFY(!vela::kde::read(home().filePath(QStringLiteral("config/kcminputrc")), QStringLiteral("Mouse"),
            QStringLiteral("cursorTheme")));
    }

    // A new cursor for the session's other apps (systemd, D-Bus, GTK 3's
    // GNOME settings), only in Vela's own session: the hook's mark for this
    // display.
    void cursorReachesTheSession()
    {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (!bus.isConnected()) QSKIP("No session bus (the test runs under dbus-run-session in ctest).");
        FakeSystemd systemd;
        QVERIFY(
            bus.registerObject(QStringLiteral("/org/freedesktop/systemd1"), &systemd, QDBusConnection::ExportAllSlots));
        QVERIFY(bus.registerService(QStringLiteral("org.freedesktop.systemd1")));
        const QString mark =
            home().filePath(QStringLiteral("runtime/vela-session-") + qEnvironmentVariable("WAYLAND_DISPLAY"));
        const QString calls = home().filePath(QStringLiteral("gsettings-calls"));
        const QByteArray originalPath = qgetenv("PATH");
        const auto restore = qScopeGuard([&] {
            qputenv("PATH", originalPath);
            bus.unregisterService(QStringLiteral("org.freedesktop.systemd1"));
            bus.unregisterObject(QStringLiteral("/org/freedesktop/systemd1"));
            QFile::remove(mark);
            QFile::remove(calls);
            QFile::remove(home().filePath(QStringLiteral("config/kcminputrc")));
        });
        QVERIFY(writeFile(
            QStringLiteral("gsettings-bin/gsettings"), "#!/bin/sh\necho \"$*\" >> '" + calls.toUtf8() + "'\n"));
        QVERIFY(QFile::setPermissions(home().filePath(QStringLiteral("gsettings-bin/gsettings")),
            QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
        qputenv("PATH", home().filePath(QStringLiteral("gsettings-bin")).toUtf8());
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-pointer/index.theme"), "[Icon Theme]\nName=Pointer\n"));
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-pointer/cursors/left_ptr"), "x"));
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-other-pointer/index.theme"), "[Icon Theme]\nName=Other\n"));
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-other-pointer/cursors/left_ptr"), "x"));
        QVERIFY(writeFile(QStringLiteral("config/kcminputrc"), "[Mouse]\ncursorSize=32\n"));

        CompositorSocket compositor;
        QVERIFY(compositor.listening());
        Preferences prefs;
        // Not Vela's session: only the compositor and KDE apps hear of it.
        prefs.setCursorTheme(QStringLiteral("vela-pointer"));
        QTRY_VERIFY(compositor.commands().contains("reload-cursor"));
        QTest::qWait(100);
        QCOMPARE(systemd.environment, QStringList());
        QVERIFY(!QFile::exists(calls));

        QVERIFY(writeFile(QStringLiteral("runtime/vela-session-") + qEnvironmentVariable("WAYLAND_DISPLAY"), ""));
        prefs.setCursorTheme(QStringLiteral("vela-other-pointer"));
        QTRY_COMPARE(systemd.environment,
            (QStringList { QStringLiteral("XCURSOR_THEME=vela-other-pointer"), QStringLiteral("XCURSOR_SIZE=32") }));
        const auto gsettings = [&] {
            QFile file(calls);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        // Two processes: in either order.
        QTRY_COMPARE(gsettings().count('\n'), 2);
        QVERIFY(gsettings().contains("set org.gnome.desktop.interface cursor-theme vela-other-pointer\n"));
        QVERIFY(gsettings().contains("set org.gnome.desktop.interface cursor-size 32\n"));
    }

    // The same for the cursor size, the icon theme and the font: the choice
    // shown again as the file has it (no root needed: KDE's mark, not the
    // file's mode).
    void lockedKdeAppearanceIsReported()
    {
        const auto restore = qScopeGuard([&] {
            QFile::remove(home().filePath(QStringLiteral("config/kcminputrc")));
            QFile::remove(home().filePath(QStringLiteral("config/kdeglobals")));
        });
        const QByteArray icons = "[Icon Theme]\nName=Test\nDirectories=16x16/apps\n[16x16/apps]\nSize=16\n";
        QVERIFY(writeFile(QStringLiteral("data/icons/vela-test/index.theme"), icons));
        QVERIFY(writeFile(QStringLiteral("config/kcminputrc"), "[Mouse][$i]\ncursorSize=24\n"));
        const QStringList families = QFontDatabase::families();
        const QByteArray font =
            families.isEmpty() ? QByteArray() : QFont(families.constFirst(), 10).toString().toUtf8();
        QVERIFY(writeFile(QStringLiteral("config/kdeglobals"), "[$i]\n[General]\nfont=" + font + "\n"));

        CompositorSocket compositor;
        QVERIFY(compositor.listening());
        Preferences prefs;
        QSignalSpy changed(&prefs, &Preferences::desktopThemesChanged);
        prefs.setCursorSize(40);
        QCOMPARE(changed.count(), 1);
        QCOMPARE(prefs.cursorSize(), 24);
        QVERIFY(prefs.saveError().contains(home().filePath(QStringLiteral("config/kcminputrc"))));

        const QString iconsBefore = QIcon::themeName();
        prefs.setIconTheme(QStringLiteral("vela-test"));
        QCOMPARE(changed.count(), 2);
        QVERIFY(prefs.iconTheme() != QStringLiteral("vela-test"));
        QCOMPARE(QIcon::themeName(), iconsBefore);
        QVERIFY(prefs.saveError().contains(home().filePath(QStringLiteral("config/kdeglobals"))));

        // Nor is the compositor told to load anything again.
        QTest::qWait(50);
        QVERIFY(!compositor.commands().join('\n').contains("reload-"));

        // A family that is neither the configured one nor the app's, so
        // that applying it would show.
        const QFont appFont = QGuiApplication::font();
        const auto other = std::find_if(families.cbegin(), families.cend(),
            [&](const QString& family) { return family != families.constFirst() && family != appFont.family(); });
        if (other == families.cend()) QSKIP("Three font families are needed.");
        prefs.setSystemFont(*other);
        QCOMPARE(changed.count(), 3);
        QCOMPARE(prefs.systemFont(), families.constFirst());
        QCOMPARE(QGuiApplication::font(), appFont);
        QVERIFY(prefs.saveError().contains(home().filePath(QStringLiteral("config/kdeglobals"))));
        QTest::qWait(50);
        QVERIFY(!compositor.commands().join('\n').contains("reload-"));
    }

    void failedWriteReloadsNewerPersistedShellValues()
    {
        if (geteuid() == 0) QSKIP("Root bypasses Unix write permissions; path blockers cover failed writes in CI.");
        Preferences prefs;
        QCOMPARE(prefs.accentSource(), QStringLiteral("theme"));
        // Another writer changed the file before this attempt, while this
        // Preferences object still shows the previous value.
        write("[appearance]\nappTheme=dark\naccentSource=wallpaper\n");
        const QString directory = QFileInfo(confPath()).absolutePath();
        const auto permissions = QFile::permissions(directory);
        const auto filePermissions = QFile::permissions(confPath());
        const auto restore = qScopeGuard([&] {
            QFile::setPermissions(directory, permissions);
            QFile::setPermissions(confPath(), filePermissions);
        });
        QVERIFY(QFile::setPermissions(directory, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        QVERIFY(QFile::setPermissions(confPath(), QFileDevice::ReadOwner));
        prefs.setAccentSource(QStringLiteral("chosen"));
        QCOMPARE(prefs.accentSource(), QStringLiteral("wallpaper"));
        QVERIFY(prefs.saveError().contains(confPath()));
        expectFreshShell({ { QStringLiteral("appearance/accentSource"), QStringLiteral("wallpaper") } });
    }

    void failedWritesRestoreBoundSwitchAndChoice()
    {
        Preferences prefs;
        QQmlEngine engine;
        vela::controls::install(engine, Appearance::Mode::Apps);
        engine.rootContext()->setContextProperty(QStringLiteral("Prefs"), &prefs);
        QQmlComponent component(&engine);
        component.setData(R"(
            import QtQuick
            import Vela.Controls
            import "."
            Window {
                width: 480; height: 180; visible: true
                Switch {
                    objectName: "desktopSwitch"
                    x: 20; y: 20
                    checked: Prefs.desktopIcons
                    onToggled: Prefs.desktopIcons = checked
                }
                Choice {
                    objectName: "alignmentChoice"
                    x: 200; y: 20
                    model: ["Center", "Left"]
                    currentIndex: Prefs.taskbarAlignment === "left" ? 1 : 0
                    onChosen: index => Prefs.taskbarAlignment = index === 1 ? "left" : "center"
                }
            }
        )", QUrl::fromLocalFile(QStringLiteral(SETTINGS_QML_DIR "/PreferencesProbe.qml")));
        QScopedPointer<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto* window = qobject_cast<QQuickWindow*>(object.data());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto* toggle = window->findChild<QQuickItem*>(QStringLiteral("desktopSwitch"));
        auto* choice = window->findChild<QQuickItem*>(QStringLiteral("alignmentChoice"));
        QVERIFY(toggle && choice);
        const auto click = [window](QQuickItem* item) {
            const QPointF center = item->mapToScene(QPointF(item->width() / 2, item->height() / 2));
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, center.toPoint());
        };
        const auto chooseLeft = [&] {
            click(choice);
            auto* popup = choice->property("popup").value<QObject*>();
            QVERIFY(popup);
            QTRY_VERIFY(popup->property("visible").toBool());
            QTest::keyClick(window, Qt::Key_End);
            QTest::keyClick(window, Qt::Key_Return);
        };
        BlockedDirectory blocked;
        QVERIFY(blocked.block());
        click(toggle);
        QVERIFY(prefs.desktopIcons());
        QVERIFY(toggle->property("checked").toBool());
        QVERIFY(!prefs.saveError().isEmpty());
        chooseLeft();
        QCOMPARE(prefs.taskbarAlignment(), QStringLiteral("center"));
        QCOMPARE(choice->property("currentIndex").toInt(), 0);
        QVERIFY(blocked.restore());
        click(toggle);
        QVERIFY(!prefs.desktopIcons());
        QVERIFY(!toggle->property("checked").toBool());
        chooseLeft();
        QCOMPARE(prefs.taskbarAlignment(), QStringLiteral("left"));
        QCOMPARE(choice->property("currentIndex").toInt(), 1);
        QCOMPARE(prefs.saveError(), QString());
    }

    void failedWritesDoNotOverrideALaterExternalWriter_data()
    {
        QTest::addColumn<bool>("present");
        QTest::newRow("key-was-absent") << false;
        QTest::newRow("key-existed") << true;
    }

    void failedWritesDoNotOverrideALaterExternalWriter()
    {
        QFETCH(bool, present);
        if (present) write("[appearance]\nappTheme=dark\n[taskbar]\nalignment=center\n");
        Preferences prefs;
        BlockedDirectory blocked;
        QVERIFY(blocked.block());
        prefs.setTaskbarAlignment(QStringLiteral("left"));
        QCOMPARE(prefs.taskbarAlignment(), QStringLiteral("center"));
        QVERIFY(!prefs.saveError().isEmpty());
        QVERIFY(blocked.restore());
        QProcess writer;
        writer.start(QCoreApplication::applicationFilePath(), { QStringLiteral("--write-shell"), confPath(),
            QStringLiteral("taskbar/alignment"), QStringLiteral("left") });
        QVERIFY(writer.waitForFinished(5000));
        QCOMPARE(writer.exitStatus(), QProcess::NormalExit);
        QCOMPARE(writer.exitCode(), 0);
        // Neither a deferred flush nor a later sync may replay the failed
        // update or a queued rollback over this legitimate external choice.
        QCoreApplication::processEvents();
        prefs.reload();
        QCOMPARE(prefs.taskbarAlignment(), QStringLiteral("left"));
        expectFreshShell({ { QStringLiteral("taskbar/alignment"), QStringLiteral("left") } });
    }

    void busyWriterLeavesTheConfigurationUntouched()
    {
        Preferences prefs;
        QLockFile otherWriter(confPath() + QStringLiteral(".lock"));
        QVERIFY(otherWriter.tryLock());
        prefs.setDesktopIcons(false);
        QVERIFY(prefs.desktopIcons());
        QVERIFY(prefs.saveError().contains(confPath()));
        otherWriter.unlock();
        expectFreshShell({}, { QStringLiteral("desktop/showIcons") });
        prefs.setDesktopIcons(false);
        QVERIFY(!prefs.desktopIcons());
        QCOMPARE(prefs.saveError(), QString());
    }

    void malformedShellFileIsNotOverwritten()
    {
        Preferences prefs;
        const QByteArray broken = "[appearance]\nappTheme=dark\n[broken\nvalue=1\n";
        write(broken);
        prefs.setDesktopIcons(false);
        QVERIFY(prefs.desktopIcons());
        QVERIFY(prefs.saveError().contains(confPath()));
        QFile file(confPath());
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), broken);
    }

    void compositorSaveFailureRestoresTheValue()
    {
        // A file where the config directory should be: the write cannot commit.
        const QString blocker = home().filePath(QStringLiteral("config/vela"));
        QDir(blocker).removeRecursively();
        QVERIFY(writeFile(QStringLiteral("config/vela"), "not a directory\n"));
        Preferences prefs;
        QCOMPARE(prefs.screenOffMinutes(), 10);
        QCOMPARE(prefs.saveError(), QString());
        QSignalSpy idle(&prefs, &Preferences::idleChanged);
        QSignalSpy error(&prefs, &Preferences::saveErrorChanged);
        prefs.setScreenOffMinutes(3);
        QCOMPARE(prefs.screenOffMinutes(), 10);
        QVERIFY(prefs.saveError().contains(home().filePath(QStringLiteral("config/vela/vela.conf"))));
        QCOMPARE(idle.count(), 1);
        QCOMPARE(error.count(), 1);

        QVERIFY(QFile::remove(blocker));
        QVERIFY(QDir().mkpath(home().filePath(QStringLiteral("config/vela"))));
        prefs.setScreenOffMinutes(3);
        QCOMPARE(prefs.screenOffMinutes(), 3);
        QCOMPARE(prefs.saveError(), QString());
        QFile file(home().filePath(QStringLiteral("config/vela/vela.conf")));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(QString::fromUtf8(file.readAll()).contains(QStringLiteral("screen-off=3")));
    }

    void keyChoicesRewriteOnlyTheirOptions()
    {
        const QString dir = home().filePath(QStringLiteral("config/vela"));
        QDir(dir).removeRecursively();
        QVERIFY(writeFile(
            QStringLiteral("config/vela/vela.conf"), "keyboard-options=terminate:ctrl_alt_bksp,ctrl:swapcaps\n"));
        Preferences prefs;
        QCOMPARE(prefs.capsKey(), QStringLiteral("custom"));
        QCOMPARE(prefs.composeKey(), QStringLiteral("none"));
        QSignalSpy changed(&prefs, &Preferences::keyboardChanged);
        prefs.setCapsKey(QStringLiteral("escape"));
        QCOMPARE(prefs.capsKey(), QStringLiteral("escape"));
        QCOMPARE(changed.count(), 1);
        const auto conf = [&] {
            QFile file(dir + QStringLiteral("/vela.conf"));
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        QVERIFY(conf().contains("keyboard-options=terminate:ctrl_alt_bksp,caps:escape\n"));
        // Compose on Caps Lock takes the key from Caps Lock.
        prefs.setComposeKey(QStringLiteral("caps"));
        QCOMPARE(prefs.composeKey(), QStringLiteral("caps"));
        QCOMPARE(prefs.capsKey(), QStringLiteral("capslock"));
        prefs.setCornerKeys(QStringLiteral("alt-win"));
        prefs.setNumpadKeys(QStringLiteral("digits"));
        QCOMPARE(prefs.keyboardOptions(),
            QStringLiteral("terminate:ctrl_alt_bksp,compose:caps,altwin:swap_lalt_lwin,numpad:mac"));
        // The same value again, or one no control offers: nothing written.
        const int before = changed.count();
        prefs.setNumpadKeys(QStringLiteral("digits"));
        prefs.setCornerKeys(QStringLiteral("custom"));
        QCOMPARE(changed.count(), before);
        // Back to the defaults: the key stays, empty of what Settings owns.
        prefs.setComposeKey(QStringLiteral("none"));
        prefs.setCornerKeys(QStringLiteral("standard"));
        prefs.setNumpadKeys(QStringLiteral("default"));
        QVERIFY(conf().contains("keyboard-options=terminate:ctrl_alt_bksp\n"));
        // Num Lock when Vela starts.
        QCOMPARE(prefs.numLock(), QStringLiteral("off"));
        prefs.setNumLock(QStringLiteral("last"));
        QVERIFY(conf().contains("numlock=last\n"));
        prefs.setNumLock(QStringLiteral("sometimes"));
        QCOMPARE(prefs.numLock(), QStringLiteral("last"));
        // The Caps Lock display: on until turned off.
        QVERIFY(prefs.capsLockOsd());
        QVERIFY(!conf().contains("caps-lock-osd="));
        prefs.setCapsLockOsd(false);
        QVERIFY(conf().contains("caps-lock-osd=no\n"));
        // The Win key alone: opens Start until turned off (§10).
        QVERIFY(prefs.superOpensStart());
        QVERIFY(!conf().contains("super-opens-start="));
        prefs.setSuperOpensStart(false);
        QVERIFY(conf().contains("super-opens-start=no\n"));
        // A fresh read gives the same.
        Preferences again;
        QCOMPARE(again.numLock(), QStringLiteral("last"));
        QVERIFY(!again.capsLockOsd());
        QVERIFY(!again.superOpensStart());
        QCOMPARE(again.keyboardOptions(), QStringLiteral("terminate:ctrl_alt_bksp"));
        QCOMPARE(again.capsKey(), QStringLiteral("capslock"));
    }

    void aKeyChoiceKeepsAnOptionAddedMeanwhile()
    {
        const QString dir = home().filePath(QStringLiteral("config/vela"));
        QDir(dir).removeRecursively();
        QVERIFY(writeFile(QStringLiteral("config/vela/vela.conf"), "keyboard-options=ctrl:swapcaps\n"));
        Preferences prefs;
        // Another writer adds an option before Settings reloads the file.
        QVERIFY(writeFile(
            QStringLiteral("config/vela/vela.conf"), "keyboard-options=ctrl:swapcaps,terminate:ctrl_alt_bksp\n"));
        prefs.setCapsKey(QStringLiteral("escape"));
        QFile file(dir + QStringLiteral("/vela.conf"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(file.readAll().contains("keyboard-options=terminate:ctrl_alt_bksp,caps:escape\n"));
        QCOMPARE(prefs.keyboardOptions(), QStringLiteral("terminate:ctrl_alt_bksp,caps:escape"));
    }

    void atMostFourKeyboardLayouts()
    {
        const QString dir = home().filePath(QStringLiteral("config/vela"));
        QDir(dir).removeRecursively();
        QVERIFY(QDir().mkpath(dir));
        Preferences prefs;
        for (const char* layout : { "it", "us", "de", "fr", "es" }) {
            prefs.addKeyboardLayout(QString::fromLatin1(layout), QString());
        }
        // XKB's v1 keymaps hold four (docs/keyboard.md §5.1): the fifth is
        // refused, not saved to be ignored.
        QCOMPARE(prefs.keyboardLayouts().size(), 4);
        QFile file(dir + QStringLiteral("/vela.conf"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(file.readAll().contains("keyboard-layout=it,us,de,fr\n"));
        prefs.removeKeyboardLayout(3);
        prefs.addKeyboardLayout(QStringLiteral("es"), QString());
        QCOMPARE(prefs.keyboardLayouts().size(), 4);
    }

    void touchscreenDefaultsAndLimits()
    {
        const auto path = QStringLiteral("config/vela/vela.conf");
        QVERIFY(writeFile(path,
            "touchscreen=\ntouch-hold=\ntouchscreen-edge-right=typo\n"
            "touchscreen-edge-left=typo\ntouchscreen-edge-bottom=typo\n"
            "touchscreen-edge-top=typo\ntouchscreen-edge-fullscreen=typo\n"
            "touchscreen-three-fingers=typo\ntouchscreen-four-fingers=typo\n"));
        Preferences prefs;
        QVERIFY(prefs.touchscreen());
        QVERIFY(prefs.touchscreenOutput().isEmpty());
        QVERIFY(prefs.touchHold());
        QCOMPARE(prefs.touchHoldTime(), 500);
        QCOMPARE(prefs.touchDoubleTapTime(), 500);
        QCOMPARE(prefs.touchTolerance(), 8);
        QVERIFY(!prefs.touchIndicator());
        const QVariantMap defaults {
            { QStringLiteral("touchscreen-edge-right"), QStringLiteral("notifications") },
            { QStringLiteral("touchscreen-edge-left"), QStringLiteral("task-view") },
            { QStringLiteral("touchscreen-edge-bottom"), QStringLiteral("start") },
            { QStringLiteral("touchscreen-edge-top"), QStringLiteral("no") },
            { QStringLiteral("touchscreen-edge-fullscreen"), QStringLiteral("tab") },
            { QStringLiteral("touchscreen-three-fingers"), QStringLiteral("app") },
            { QStringLiteral("touchscreen-four-fingers"), QStringLiteral("desktop") },
        };
        QCOMPARE(prefs.touchGestures(), defaults);
        prefs.setTouchGesture(QStringLiteral("touchscreen-edge-left"), QStringLiteral("invalid"));
        prefs.setTouchGesture(QStringLiteral("keyboard-layout"), QStringLiteral("no"));
        prefs.setTouchscreenOutput(QStringLiteral("DP-1\ntouchscreen=no"));
        QCOMPARE(prefs.touchGestures(), defaults);
        QVERIFY(prefs.touchscreenOutput().isEmpty());
        QVERIFY(writeFile(path,
            "touch-hold-time=3\ntouch-double-tap-time=2100\ntouch-tolerance=12x\n"
            "touchscreen-edge-top=keyboard\ntouchscreen-output="
                + QByteArray(64, 'x') + '\n'));
        prefs.reload();
        QCOMPARE(prefs.touchHoldTime(), 300);
        QCOMPARE(prefs.touchDoubleTapTime(), 1500);
        QCOMPARE(prefs.touchTolerance(), 8);
        QCOMPARE(
            prefs.touchGestures().value(QStringLiteral("touchscreen-edge-top")).toString(), QStringLiteral("keyboard"));
        QVERIFY(prefs.touchscreenOutput().isEmpty());
    }

    void touchscreenRoundTrip()
    {
        const auto path = QStringLiteral("config/vela/vela.conf");
        QVERIFY(writeFile(path, "mouse-speed=12\ntouchpad-three-fingers=no\n"));
        Preferences prefs;
        prefs.setTouchscreen(false);
        prefs.setTouchscreenOutput(QStringLiteral("DP-2"));
        prefs.setTouchHold(false);
        prefs.setTouchHoldTime(2500);
        prefs.setTouchDoubleTapTime(1);
        prefs.setTouchTolerance(36);
        prefs.setTouchIndicator(true);
        const QVariantMap actions {
            { QStringLiteral("touchscreen-edge-right"), QStringLiteral("quick-settings") },
            { QStringLiteral("touchscreen-edge-left"), QStringLiteral("desktop") },
            { QStringLiteral("touchscreen-edge-bottom"), QStringLiteral("no") },
            { QStringLiteral("touchscreen-edge-top"), QStringLiteral("start") },
            { QStringLiteral("touchscreen-edge-fullscreen"), QStringLiteral("yes") },
            { QStringLiteral("touchscreen-three-fingers"), QStringLiteral("desktop") },
            { QStringLiteral("touchscreen-four-fingers"), QStringLiteral("no") },
        };
        for (auto it = actions.cbegin(); it != actions.cend(); ++it) {
            prefs.setTouchGesture(it.key(), it.value().toString());
        }
        QCOMPARE(prefs.touchGestures(), actions);
        QVERIFY(prefs.saveError().isEmpty());

        Preferences again;
        QVERIFY(!again.touchscreen());
        QCOMPARE(again.touchscreenOutput(), QStringLiteral("DP-2"));
        QVERIFY(!again.touchHold());
        QCOMPARE(again.touchHoldTime(), 2000);
        QCOMPARE(again.touchDoubleTapTime(), 200);
        QCOMPARE(again.touchTolerance(), 32);
        QVERIFY(again.touchIndicator());
        QCOMPARE(again.touchGestures(), actions);
        QCOMPARE(again.mouseSpeed(), 12);
        QCOMPARE(again.threeFingers(), QStringLiteral("no"));
        again.setTouchHold(true);
        QCOMPARE(again.touchHoldTime(), 2000);
        again.setTouchscreenOutput({});
        again.reload();
        QVERIFY(again.touchscreenOutput().isEmpty());

        BlockedDirectory blocked(home().filePath(QStringLiteral("config/vela")));
        QVERIFY(blocked.block());
        again.setTouchscreen(true);
        again.setTouchHoldTime(600);
        again.setTouchscreenOutput(QStringLiteral("DP-3"));
        again.setTouchGesture(QStringLiteral("touchscreen-edge-left"), QStringLiteral("start"));
        QVERIFY(!again.saveError().isEmpty());
        QVERIFY(!again.touchscreen());
        QCOMPARE(again.touchHoldTime(), 2000);
        QVERIFY(again.touchscreenOutput().isEmpty());
        QCOMPARE(again.touchGestures(), actions);
    }

    void compositorSettingsRoundTrip()
    {
        const QString dir = home().filePath(QStringLiteral("config/vela"));
        QDir(dir).removeRecursively();
        QVERIFY(QDir().mkpath(dir));
        Preferences prefs;
        prefs.setScreenOffMinutes(4);
        prefs.setLockOnIdle(false);
        prefs.setLanguage(QStringLiteral("it"));
        prefs.setVisualTheme(QStringLiteral("Pill"));
        prefs.setSurfaceStyle(QStringLiteral("taskbar"), QStringLiteral("Dock"));
        prefs.resetThemes();
        prefs.setThemeAndStyles(QStringLiteral("Pill"), { { QStringLiteral("taskbar"), QStringLiteral("Dock") } });
        prefs.addKeyboardLayout(QStringLiteral("us"), QString());
        prefs.addKeyboardLayout(QStringLiteral("it"), QStringLiteral("nodeadkeys"));
        prefs.moveKeyboardLayoutUp(1);
        prefs.removeKeyboardLayout(0);
        prefs.setRepeatDelay(500);
        prefs.setRepeatRate(40);
        prefs.setNightLight(true);
        prefs.setNightTemperature(4500);
        prefs.setNightNvidiaFix(true);
        prefs.setNightSchedule(QStringLiteral("yes"));
        prefs.setNightFrom(QStringLiteral("20:15"));
        prefs.setNightTo(QStringLiteral("06:45"));
        prefs.setTearing(false);
        prefs.setVrr(QStringLiteral("never"));
        prefs.setDirectScanout(QStringLiteral("no"));
        prefs.setMagnifierStep(150);
        prefs.setColorFilter(true);
        prefs.setColorFilterKind(QStringLiteral("inverted"));
        prefs.setColorFilterShortcut(true);
        prefs.setStickyKeys(true);
        prefs.setAnimationEffects(false);
        prefs.setAnimationDuration(80);
        prefs.setMouseSpeed(12);
        prefs.setMousePrecision(false);
        prefs.setMouseLeftHanded(true);
        prefs.setWheelLines(5);
        prefs.setTouchpad(false);
        prefs.setTouchpadWithMouse(false);
        prefs.setTouchpadSpeed(12);
        prefs.setTouchpadTap(false);
        prefs.setTouchpadNatural(false);
        prefs.setThreeFingers(QStringLiteral("desktop"));
        prefs.setFourFingers(QStringLiteral("none"));
        QCOMPARE(prefs.saveError(), QString());
        QCOMPARE(prefs.screenOffMinutes(), 4);
        QCOMPARE(prefs.visualTheme(), QStringLiteral("Pill"));
        QCOMPARE(prefs.surfaceStyles().value(QStringLiteral("taskbar")).toString(), QStringLiteral("Dock"));
        QCOMPARE(prefs.keyboardLayouts().size(), 1);
        QCOMPARE(prefs.nightLight(), true);
        QCOMPARE(prefs.directScanout(), QStringLiteral("no"));
        QFile conf(dir + QStringLiteral("/vela.conf"));
        QVERIFY(conf.open(QIODevice::ReadOnly));
        const QString text = QString::fromUtf8(conf.readAll());
        conf.close();
        QVERIFY(text.contains(QStringLiteral("language=it")));
        QVERIFY(text.contains(QStringLiteral("keyboard-layout=us")));
        QVERIFY(text.contains(QStringLiteral("night-light=yes")));
        QVERIFY(text.contains(QStringLiteral("mouse-primary-button=right")));

        // An immutable file still reads, but QSaveFile cannot replace it.
        // That is the reload path. chattr is optional; the file-blocker below
        // covers the same setters when the file cannot be reread.
        const bool frozen = geteuid() == 0
            && QProcess::execute(QStringLiteral("chattr"), { QStringLiteral("+i"), conf.fileName() }) == 0;
        const auto thaw = qScopeGuard([frozen, path = conf.fileName()] {
            if (frozen) {
                QProcess::execute(QStringLiteral("chattr"), { QStringLiteral("-i"), path });
            }
        });
        if (frozen) {
            prefs.setScreenOffMinutes(9);
            QCOMPARE(prefs.screenOffMinutes(), 4);
            QVERIFY(!prefs.saveError().isEmpty());
            prefs.setLockOnIdle(true);
            QVERIFY(!prefs.lockOnIdle());
            prefs.setLanguage(QStringLiteral("en"));
            QCOMPARE(prefs.language(), QStringLiteral("it"));
            prefs.setVisualTheme(QStringLiteral("Fluent"));
            QCOMPARE(prefs.visualTheme(), QStringLiteral("Pill"));
            prefs.setNightLight(false);
            QVERIFY(prefs.nightLight());
            expectRejectedChanges(prefs);
        }

        // A file where the config directory should be. Root can still write
        // into a mode-0555 directory, which is what the CI runners are, so
        // the block has to be the path itself.
        const QString saved = text;
        QVERIFY(QDir(dir).removeRecursively());
        QVERIFY(writeFile(QStringLiteral("config/vela"), "not a directory\n"));
        prefs.setScreenOffMinutes(9);
        QCOMPARE(prefs.screenOffMinutes(), 4);
        QVERIFY(!prefs.saveError().isEmpty());
        prefs.setNightLight(false);
        QVERIFY(prefs.nightLight());
        prefs.setLanguage(QStringLiteral("en"));
        QCOMPARE(prefs.language(), QStringLiteral("it"));
        prefs.addKeyboardLayout(QStringLiteral("de"), QString());
        QCOMPARE(prefs.keyboardLayouts().size(), 1);
        prefs.setVisualTheme(QStringLiteral("Fluent"));
        QCOMPARE(prefs.visualTheme(), QStringLiteral("Pill"));
        prefs.resetThemes();
        QCOMPARE(prefs.visualTheme(), QStringLiteral("Pill"));
        prefs.setLockOnIdle(true);
        QVERIFY(!prefs.lockOnIdle());
        expectRejectedChanges(prefs);

        QVERIFY(QFile::remove(dir));
        QVERIFY(QDir().mkpath(dir));
        QVERIFY(writeFile(QStringLiteral("config/vela/vela.conf"), saved.toUtf8()));
        prefs.setLanguage(QStringLiteral("en"));
        QCOMPARE(prefs.language(), QStringLiteral("en"));
        QCOMPARE(prefs.saveError(), QString());
    }

    void deferredWatchingReconcilesDesktopChanges()
    {
        const QString path = QStringLiteral("config/kcminputrc");
        const auto restore = qScopeGuard([&] { QFile::remove(home().filePath(path)); });
        QVERIFY(writeFile(path, "[Mouse]\ncursorSize=24\n"));
        Preferences prefs(nullptr, Preferences::WatchMode::Deferred);
        prefs.refreshDesktopThemes();
        QCOMPARE(prefs.cursorSize(), 24);
        QSignalSpy desktop(&prefs, &Preferences::desktopThemesChanged);
        QVERIFY(writeFile(path, "[Mouse]\ncursorSize=48\n"));
        prefs.startWatching();
        QCOMPARE(desktop.count(), 1);
        QCOMPARE(prefs.cursorSize(), 48);
        prefs.startWatching();
        prefs.reload();
        QCOMPARE(desktop.count(), 1);
    }

    void deferredWatchingInvalidatesResolvedThemesOnce()
    {
        const QString path = QStringLiteral("config/vela/themes/vela-deferred-test.conf");
        QVERIFY(writeFile(path, "# Test theme\n"));
        Preferences prefs(nullptr, Preferences::WatchMode::Deferred);
        const auto installed = [&] {
            return prefs.resolveTheme(QStringLiteral("vela-deferred-test")).value(QStringLiteral("installed")).toBool();
        };
        QVERIFY(installed());
        const int before = prefs.themesRevision();
        QSignalSpy themes(&prefs, &Preferences::themesChanged);
        QSignalSpy desktop(&prefs, &Preferences::desktopThemesChanged);
        QVERIFY(QFile::remove(home().filePath(path)));
        prefs.startWatching();
        prefs.startWatching();
        QCOMPARE(prefs.themesRevision(), before + 1);
        QCOMPARE(themes.count(), 1);
        QCOMPARE(desktop.count(), 0);
        QVERIFY(!installed());
    }

    void deferredWatchingAttachesOnStartWatching()
    {
        Preferences prefs(nullptr, Preferences::WatchMode::Deferred);
        QSignalSpy themesChanged(&prefs, &Preferences::themesChanged);
        QVERIFY(writeFile(QStringLiteral("data/vela/themes/deferred-a.conf"), "name = Deferred A\n"));
        QTest::qWait(250);
        QCOMPARE(themesChanged.count(), 0);

        prefs.startWatching();
        themesChanged.clear();
        QVERIFY(writeFile(QStringLiteral("data/vela/themes/deferred-b.conf"), "name = Deferred B\n"));
        QTRY_VERIFY_WITH_TIMEOUT(themesChanged.count() >= 1, 1500);
    }
};

int main(int argc, char** argv)
{
    if (argc == 5 && QByteArray(argv[1]) == "--write-shell") {
        QCoreApplication app(argc, argv);
        QSettings settings(QString::fromLocal8Bit(argv[2]), QSettings::IniFormat);
        settings.setValue(QString::fromLocal8Bit(argv[3]), QString::fromLocal8Bit(argv[4]));
        settings.sync();
        return settings.status() == QSettings::NoError ? 0 : 1;
    }
    if (argc == 2 && QByteArray(argv[1]) == "--read-shell") {
        QCoreApplication app(argc, argv);
        QSettings settings(QStringLiteral("Vela"), QStringLiteral("vela-shell"));
        settings.setFallbacksEnabled(false);
        settings.sync();
        QVariantMap values;
        for (const QString& key : settings.allKeys()) values.insert(key, settings.value(key));
        QTextStream(stdout) << QJsonDocument::fromVariant(values).toJson(QJsonDocument::Compact);
        return settings.status() == QSettings::NoError ? 0 : 1;
    }

    // A distribution whose logo is a loose file in pixmaps/.
    if (!isolate()
        || !writeFile(QStringLiteral("os-release"), "NAME=Test\nPRETTY_NAME=\"Test Linux 2\"\nLOGO=test-logo\n")
        || !writeFile(QStringLiteral("data/pixmaps/test-logo.png"), "png")) {
        return 1;
    }

    qputenv("QT_QUICK_BACKEND", "software");
    QGuiApplication app(argc, argv);
    QGuiApplication::setApplicationName(QStringLiteral("vela-settings"));
    QGuiApplication::setOrganizationName(QStringLiteral("Vela"));
    PreferencesTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "preferences_test.moc"
