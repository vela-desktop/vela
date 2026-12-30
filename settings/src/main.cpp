// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// vela-settings: Vela's Settings, like Windows 11's.
//
//   vela-settings [--page <name>]
//
// A single window: if it's already open, a second call only asks it to show
// the page and come to the front (that's how the shell opens "Display
// settings", "Personalize" and the other menu entries).

#include "alloc/new_handler.h"
#include "renderingpolicy.h"
#include "about.h"
#include "appmodel.h"
#include "audio.h"
#include "audioapps.h"
#include "bluetooth/bluetooth.h"
#include "updates/updates.h"
#include "brightness.h"
#include "backgroundeffects.h"
#include "controls.h"
#include "customshortcuts.h"
#include "dates.h"
#include "datetime.h"
#include "defaultapps.h"
#include "displays.h"
#include "iconprovider.h"
#include "keyboardlayouts.h"
#include "keyboardpreview.h"
#include "language.h"
#include "levelmeter.h"
#include "lockpreview.h"
#include "network.h"
#include "preferences.h"
#include "powerpanel.h"
#include "settingspages.h"
#include "touchscreenwatch.h"
#include "trayicons.h"
#include "servicemenus.h"
#include "systemactions.h"
#include "systemstatus.h"
#include "windowrecovery.h"

#include <QCommandLineParser>
#include <QGuiApplication>
#include <QIcon>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTimer>
#include <QtQml/QQmlExtensionPlugin>

#include <memory>

Q_IMPORT_QML_PLUGIN(Vela_ControlsPlugin)
Q_IMPORT_QML_PLUGIN(Vela_Bluetooth_UiPlugin)

namespace {

QString socketPath()
{
    return QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation) + QStringLiteral("/vela-settings-")
        + qEnvironmentVariable("WAYLAND_DISPLAY", QStringLiteral("wayland-0")) + QStringLiteral(".sock");
}

// A window is already open: it gets the page (and the token to come to the
// front) and we exit.
bool forwardToRunningInstance(const QString& page)
{
    QLocalSocket socket;
    socket.connectToServer(socketPath());
    if (!socket.waitForConnected(300)) {
        return false;
    }
    socket.write("page " + page.toUtf8() + ' ' + qgetenv("XDG_ACTIVATION_TOKEN") + '\n');
    socket.waitForBytesWritten(300);
    return true;
}

// Receives the "page <name> [token]" of later calls.
class PageRouter : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString initialPage READ initialPage CONSTANT)

public:
    explicit PageRouter(QString initialPage, QObject* parent = nullptr)
        : QObject(parent)
        , m_initialPage(std::move(initialPage))
    {
    }

    QString initialPage() const { return m_initialPage; }

    bool listen()
    {
        QLocalServer::removeServer(socketPath());
        connect(&m_server, &QLocalServer::newConnection, this, [this] {
            while (QLocalSocket* client = m_server.nextPendingConnection()) {
                connect(client, &QLocalSocket::readyRead, this, [this, client] {
                    while (client->canReadLine()) {
                        const QList<QByteArray> words = client->readLine().trimmed().split(' ');
                        if (words.value(0) == "page") {
                            if (words.size() > 2 && !words[2].isEmpty()) {
                                qputenv("XDG_ACTIVATION_TOKEN", words[2]); // requestActivate() uses it
                            }
                            emit pageRequested(QString::fromUtf8(words.value(1)));
                        }
                    }
                });
                connect(client, &QLocalSocket::disconnected, client, &QObject::deleteLater);
            }
        });
        return m_server.listen(socketPath());
    }

signals:
    void pageRequested(const QString& page);

private:
    QString m_initialPage;
    QLocalServer m_server;
};

} // namespace

/** Configure text before Qt startup and run Settings with its single-instance request handler. */
int main(int argc, char* argv[])
{
    vela::install_new_handler("vela-settings");
    vela::rendering::configureApplication();
    QGuiApplication app(argc, argv);
    vela::rendering::selectVulkan();
    QGuiApplication::setApplicationName(QStringLiteral("vela-settings"));
    QQmlApplicationEngine* qmlEngine = nullptr;
    KeyboardLayouts* keyboardLayouts = nullptr;
    vela::language::install(QStringLiteral("vela-settings"), [&qmlEngine, &keyboardLayouts] {
        QGuiApplication::setApplicationDisplayName(QCoreApplication::translate("Settings", "Settings"));
        if (keyboardLayouts) {
            keyboardLayouts->setLanguage(vela::language::effective());
        }
        vela::dates::Dates::instance()->refresh();
        if (qmlEngine) {
            qmlEngine->retranslate();
        }
    });
    QGuiApplication::setApplicationDisplayName(QCoreApplication::translate("Settings", "Settings"));
    QGuiApplication::setOrganizationName(QStringLiteral("Vela"));
    QGuiApplication::setDesktopFileName(QStringLiteral("vela-settings"));
    QGuiApplication::setWindowIcon(QIcon::fromTheme(QStringLiteral("preferences-system")));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Vela Settings"));
    parser.addHelpOption();
    // Every page of the catalogue (common/src/settingscatalog.h), as Start's
    // search opens them.
    QStringList pageIds;
    for (const SettingsCatalog::Page& page : SettingsCatalog::pages()) {
        pageIds.append(QString::fromLatin1(page.id));
    }
    const QCommandLineOption pageOption(QStringLiteral("page"),
        QStringLiteral("The page to open: %1.").arg(pageIds.join(QStringLiteral(", "))), QStringLiteral("name"));
    parser.addOption(pageOption);
    parser.process(app);
    const QString page = parser.value(pageOption);

    if (forwardToRunningInstance(page)) {
        return 0;
    }

    QIcon::setFallbackThemeName(QStringLiteral("hicolor"));
    // KDE's platform theme has just selected its own style, whose Kirigami
    // plugin would replace the text renderer of the whole process. Qt's file
    // dialogs (QtQuick.Dialogs) load whichever style is selected here.
    QQuickStyle::setStyle(QStringLiteral("Basic"));

    PageRouter router(page);
    router.listen();

    AppModel apps;
    SystemActions system;
    Preferences preferences(nullptr, Preferences::WatchMode::Deferred);
    Displays displays;
    // Bluetooth (docs/bluetooth.md §9.1): Settings is Vela's UI, and draws
    // the questions of its own Adds.
    vela::bluetooth::Bluetooth bluetooth(true);
    // The sound (docs/audio.md): the same library as the shell's.
    vela::audio::Audio audio;
    audio.setAppResolver(audioAppResolver(apps));
    QObject::connect(&apps, &AppModel::catalogRevisionChanged, &audio,
        [&audio, &apps] { audio.setAppResolver(audioAppResolver(apps)); });
    audio.setBluetooth(&bluetooth); // headsets' batteries
    // Updates (docs/updates.md §9.1).
    vela::updates::Updates updates;
    Network network;
    About about;
    DateTime dateTime;
    DefaultApps defaultApps(&apps);
    KeyboardLayouts layouts;
    // Keyboard > Custom shortcuts: the layouts in use name the keys, and the
    // modes say which of Vela's combinations are taken.
    CustomShortcuts shortcuts(
        [&apps] {
            apps.ensureLoaded();
            QVariantList out;
            for (const AppModel::Entry& entry : apps.all()) {
                out.append(QVariantMap { { QStringLiteral("id"), entry.id }, { QStringLiteral("name"), entry.name },
                    { QStringLiteral("icon"), entry.icon },
                    { QStringLiteral("keys"), entry.genericName + u' ' + entry.keywords } });
            }
            return out;
        },
        [&preferences, &layouts] {
            const QVariantList own = preferences.keyboardLayouts();
            return own.isEmpty() ? layouts.source().value(QStringLiteral("layouts")).toList() : own;
        },
        [&preferences] {
            return CustomShortcuts::Modes { preferences.colorFilterShortcut(), preferences.superNumberKeys(),
                qEnvironmentVariable("VELA_NESTED") == QLatin1String("1") };
        },
        [] { sendToCompositor("reload-config"); }, nullptr, false);
    // Apps installed or removed: their names and icons.
    QObject::connect(&apps, &AppModel::catalogRevisionChanged, &shortcuts, &CustomShortcuts::refreshItems);
    layouts.setLanguage(vela::language::effective());
    keyboardLayouts = &layouts;
    KeyboardPreview preview; // Keyboard > Layouts: a layout tried before it is added
    SystemStatus status(&bluetooth);
    PowerPanel powerPanel;
    Brightness brightness;
    ServiceMenus serviceMenus; // read when Personalization > Context menu opens
    TrayIcons trayIcons(nullptr, false); // Personalization > Taskbar > Notification area
    SettingsPages catalog; // the pages and the search index, shared with Start
    TouchscreenWatch touchscreen;
    QObject::connect(&touchscreen, &TouchscreenWatch::availableChanged, &catalog, &SettingsPages::setHasTouchscreen);

    QQmlApplicationEngine engine;
    qmlEngine = &engine;
    // Theme, Button, TextBox and Style (the apps' mode, accent, Mica, icons):
    // Vela.Controls.
    Appearance* style = vela::controls::install(engine, Appearance::Mode::Apps);
    QObject::connect(&apps, &AppModel::applicationIconPathsChanged, style, &Appearance::setApplicationIconPaths);
    style->watch();
    // The distribution's logo may be in the icon theme only: look again now
    // that it is set, and when it changes with the mode.
    preferences.refreshStartIcon();
    QObject::connect(style, &Appearance::changed, &preferences, &Preferences::refreshStartIcon);
    engine.addImageProvider(QStringLiteral("fileicon"), new IconProvider(32));
    engine.addImageProvider(QStringLiteral("lockpreview"), new LockPreview(preferences));
    QQmlContext* context = engine.rootContext();
    context->setContextProperty(QStringLiteral("Router"), &router);
    context->setContextProperty(QStringLiteral("Catalog"), &catalog);
    context->setContextProperty(QStringLiteral("Apps"), &apps);
    context->setContextProperty(QStringLiteral("System"), &system);
    context->setContextProperty(QStringLiteral("Prefs"), &preferences);
    context->setContextProperty(QStringLiteral("TrayIcons"), &trayIcons);
    context->setContextProperty(QStringLiteral("ServiceMenus"), &serviceMenus);
    context->setContextProperty(QStringLiteral("Displays"), &displays);
    context->setContextProperty(QStringLiteral("Audio"), &audio);
    qmlRegisterType<vela::audio::LevelMeter>("Vela.Audio", 1, 0, "LevelMeter");
    context->setContextProperty(QStringLiteral("Network"), &network);
    qmlRegisterSingletonInstance("Vela.Bluetooth", 1, 0, "Bluetooth", &bluetooth);
    qmlRegisterSingletonInstance("Vela.Updates", 1, 0, "Updates", &updates);
    context->setContextProperty(QStringLiteral("About"), &about);
    context->setContextProperty(QStringLiteral("DateTime"), &dateTime);
    context->setContextProperty(QStringLiteral("DefaultApps"), &defaultApps);
    context->setContextProperty(QStringLiteral("Layouts"), &layouts);
    context->setContextProperty(QStringLiteral("Shortcuts"), &shortcuts);
    context->setContextProperty(QStringLiteral("Preview"), &preview);
    context->setContextProperty(QStringLiteral("Status"), &status);
    context->setContextProperty(QStringLiteral("PowerPanel"), &powerPanel);
    context->setContextProperty(QStringLiteral("Brightness"), &brightness);
    engine.loadFromModule("Vela.Settings", "Main");
    if (engine.rootObjects().isEmpty()) {
        return 1;
    }
    // Attach external theme/KDE directory watchers after the first frame is
    // presented so they never delay startup.
    if (auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().constFirst())) {
        vela::rendering::requireVulkan(window);
        vela::controls::recoverAfterReconnect(window);
        vela::controls::effects()->registerWindow(window);
        auto connection = std::make_shared<QMetaObject::Connection>();
        *connection = QObject::connect(
            window, &QQuickWindow::frameSwapped, &preferences,
            [&preferences, connection] {
                QObject::disconnect(*connection);
                preferences.startWatching();
            },
            Qt::QueuedConnection);
        window->show();
    }
    QTimer::singleShot(100, &preferences, &Preferences::startWatching);
    return app.exec();
}

#include "main.moc"
