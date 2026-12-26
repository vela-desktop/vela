// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "controls.h"
#include "fixtures.h"
#include "renderingpolicy.h"
#include "testconfig.h"

#include <QColor>
#include <QCommandLineParser>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaProperty>
#include <QGuiApplication>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QSettings>
#include <QTextStream>
#include <QtQml/QQmlExtensionPlugin>

#include <csignal>
#include <sys/prctl.h>
#include <unistd.h>

Q_IMPORT_QML_PLUGIN(Vela_ControlsPlugin)
Q_IMPORT_QML_PLUGIN(Vela_GalleryPlugin)

namespace {

bool prepare(const QTemporaryDir& home)
{
    if (!home.isValid()) {
        return false;
    }
    const auto path = [&](const char* key, const char* dir) {
        const auto sub = home.filePath(QLatin1String(dir));
        return QDir().mkpath(sub) && qputenv(key, QFile::encodeName(sub));
    };
    // Preserve the caller's Wayland socket when moving the runtime dir.
    const auto display = qgetenv("WAYLAND_DISPLAY");
    const auto runtime = qgetenv("XDG_RUNTIME_DIR");
    if (!runtime.isEmpty() && !display.startsWith('/')) {
        qputenv("WAYLAND_DISPLAY", runtime + '/' + (display.isEmpty() ? QByteArray("wayland-0") : display));
    }
    qunsetenv("VELA_CONFIG");
    qunsetenv("DBUS_STARTER_ADDRESS");
    qunsetenv("DBUS_STARTER_BUS_TYPE");
    qputenv("DBUS_SYSTEM_BUS_ADDRESS", "unix:path=/nonexistent");
    qputenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent");
    qputenv("QT_NO_XDG_DESKTOP_PORTAL", "1");
    qputenv("PIPEWIRE_REMOTE", "vela-nonexistent");
    if (!path("HOME", "home") || !path("XDG_CONFIG_HOME", "config") || !path("XDG_CONFIG_DIRS", "defaults")
        || !path("XDG_CACHE_HOME", "cache") || !path("XDG_DATA_HOME", "data") || !path("XDG_STATE_HOME", "state")
        || !path("XDG_RUNTIME_DIR", "run")) {
        return false;
    }
    return QFile::setPermissions(
               home.filePath(QStringLiteral("run")), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner)
        && vela::test::writeConfig(home, false);
}

// Ask the actual singleton for the current values, including bindings
// to the process appearance, before creating any native window.
int tokens(QQmlEngine& engine)
{
    auto* theme = engine.singletonInstance<QObject*>("Vela.Controls", "Theme");
    if (!theme) {
        qCritical("Cannot read the Vela.Controls theme");
        return 1;
    }
    const auto* meta = theme->metaObject();
    QJsonObject values;
    for (int i = meta->propertyOffset(); i < meta->propertyCount(); ++i) {
        const auto property = meta->property(i);
        auto value = property.read(theme);
        if (value.metaType() == QMetaType::fromType<QJSValue>()) {
            value = value.value<QJSValue>().toVariant();
        }
        if (value.metaType() == QMetaType::fromType<QColor>()) {
            value = value.value<QColor>().name(QColor::HexArgb);
        }
        values.insert(QLatin1String(property.name()), QJsonValue::fromVariant(value));
    }
    QTextStream(stdout) << QString::fromUtf8(QJsonDocument(values).toJson());
    return values.isEmpty() ? 1 : 0;
}

} // namespace

int main(int argc, char** argv)
{
    QTemporaryDir home;
    if (!prepare(home)) {
        qCritical("Cannot prepare the private gallery home");
        return 1;
    }
    QProcess bus;
    bus.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    bus.setChildProcessModifier([parent = getpid()] {
        if (prctl(PR_SET_PDEATHSIG, SIGTERM) == -1 || getppid() != parent) {
            _exit(1);
        }
    });
    bus.start(QStringLiteral("dbus-daemon"),
        { QStringLiteral("--session"), QStringLiteral("--nofork"), QStringLiteral("--print-address=1") });
    const auto stop = qScopeGuard([&bus] {
        if (bus.state() == QProcess::Running) {
            bus.terminate();
            bus.waitForFinished(2000);
        }
    });
    if (!bus.waitForStarted(3000) || !bus.waitForReadyRead(3000) || !bus.canReadLine()) {
        qCritical("A private session bus is required for the gallery");
        return 1;
    }
    const auto address = bus.readLine().trimmed();
    if (address.isEmpty() || !qputenv("DBUS_SESSION_BUS_ADDRESS", address)) {
        return 1;
    }

    vela::rendering::configureApplication();
    QGuiApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("vela-gallery"));
    QCommandLineParser parser;
    const auto help = parser.addHelpOption();
    parser.addOption({ QStringLiteral("case"), Fixtures::cases().join(QStringLiteral(", ")), QStringLiteral("name"),
        QStringLiteral("text") });
    parser.addOption({ QStringLiteral("shell"), QStringLiteral("Use the Shell appearance fixture") });
    parser.addOption({ QStringLiteral("light"), QStringLiteral("Use the light palette for --tokens") });
    parser.addOption({ QStringLiteral("tokens"), QStringLiteral("Print the resolved theme as JSON and exit") });
    parser.addOption({ QStringLiteral("compact"), QStringLiteral("Start in a narrow window") });
    // QCommandLineParser::process exits directly for help and parse
    // errors. Unwind the temporary home and private bus on every path.
    const bool parsed = parser.parse(app.arguments());
    const auto name = parser.value(QStringLiteral("case"));
    if (!parsed || (parser.isSet(QStringLiteral("light")) && !parser.isSet(QStringLiteral("tokens")))
        || !Fixtures::cases().contains(name) || !parser.positionalArguments().isEmpty()) {
        QTextStream(stderr) << parser.errorText() << '\n' << parser.helpText();
        return 2;
    }
    if (parser.isSet(help)) {
        QTextStream(stdout) << parser.helpText();
        return 0;
    }
    const bool shell = parser.isSet(QStringLiteral("shell"));
    Fixtures::setShellMode(shell);
    if (parser.isSet(QStringLiteral("light"))) {
        QSettings settings(QStringLiteral("Vela"), QStringLiteral("vela-shell"));
        settings.setValue(shell ? QStringLiteral("appearance/shellTheme") : QStringLiteral("appearance/appTheme"),
            QStringLiteral("light"));
        settings.sync();
    }
    vela::rendering::selectVulkan();
    auto& ui = vela::controls::Application::start(
        QStringLiteral("vela-gallery"), shell ? Appearance::Mode::Shell : Appearance::Mode::Apps);
    QQmlApplicationEngine engine;
    auto* appearance = ui.attach(engine);
    if (parser.isSet(QStringLiteral("tokens"))) {
        return tokens(engine);
    }
    engine.setInitialProperties({ { QStringLiteral("current"), name } });
    auto* window = ui.loadWindow(engine, QStringLiteral("Vela.Gallery"), QStringLiteral("GalleryWindow"));
    if (!window) {
        return 1;
    }
    if (parser.isSet(QStringLiteral("compact"))) {
        window->setWidth(432);
    }
    window->show();
    appearance->watchAndReload();
    return app.exec();
}
