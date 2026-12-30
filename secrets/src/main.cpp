// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "alloc/new_handler.h"
#include "backgroundeffects.h"
#include "controls.h"
#include "language.h"
#include "renderingpolicy.h"
#include "store.h"
#include "vault.h"
#include "windowrecovery.h"

#include <QGuiApplication>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QtQml/QQmlExtensionPlugin>

#include <cstring>
#include <sys/prctl.h>

Q_IMPORT_QML_PLUGIN(Vela_ControlsPlugin)

int main(int argc, char** argv)
{
    vela::install_new_handler("vela-secrets");
    // Neither the UI nor a short-lived worker should leave a core with input.
    if (prctl(PR_SET_DUMPABLE, 0) != 0) return 1;
    if (argc == 2 && std::strcmp(argv[1], "--worker") == 0) {
        QCoreApplication worker(argc, argv);
        return vela::secrets::runWorker();
    }
    vela::rendering::configureApplication();
    QGuiApplication app(argc, argv);
    vela::rendering::selectVulkan();
    QGuiApplication::setApplicationName(QStringLiteral("vela-secrets"));
    QGuiApplication::setOrganizationName(QStringLiteral("Vela"));
    QGuiApplication::setDesktopFileName(QStringLiteral("vela-secrets"));
    QGuiApplication::setWindowIcon(
        QIcon::fromTheme(QStringLiteral("vela-secrets"), QIcon::fromTheme(QStringLiteral("dialog-password"))));
    QQuickStyle::setStyle(QStringLiteral("Basic"));

    Vault vault;
    QQmlApplicationEngine engine;
    vela::language::install(QStringLiteral("vela-secrets"), [&engine] { engine.retranslate(); });
    auto* appearance = vela::controls::install(engine, Appearance::Mode::Apps);
    appearance->watch();
    engine.setInitialProperties({ { QStringLiteral("vault"), QVariant::fromValue(&vault) } });
    engine.loadFromModule(QStringLiteral("Vela.Secrets"), QStringLiteral("Main"));
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().value(0));
    if (!window) return 1;
    vela::rendering::requireVulkan(window);
    vela::controls::recoverAfterReconnect(window);
    vela::controls::effects()->registerWindow(window);
    window->show();
    vault.refresh();
    return app.exec();
}
