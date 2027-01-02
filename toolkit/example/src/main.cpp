// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "controls.h"
#include "notebook.h"
#include "renderingpolicy.h"

#include <QCommandLineParser>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QtQml/QQmlExtensionPlugin>

Q_IMPORT_QML_PLUGIN(Vela_ControlsPlugin)
Q_IMPORT_QML_PLUGIN(Vela_JournalPlugin)

int main(int argc, char** argv)
{
    vela::rendering::configureApplication();
    QGuiApplication app(argc, argv);
    QGuiApplication::setApplicationName(QStringLiteral("vela-notebook"));
    vela::rendering::selectVulkan();
    auto& ui = vela::controls::Application::start(QStringLiteral("vela-notebook"));
    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addOption({ QStringLiteral("two"), QCoreApplication::translate("Notebook", "Open two independent views") });
    parser.addOption(
        { QStringLiteral("empty"), QCoreApplication::translate("Notebook", "Start with an empty journal") });
    parser.process(app);
    Notebook book;
    QQmlApplicationEngine engine;
    auto* appearance = ui.attach(engine);
    engine.setInitialProperties({ { QStringLiteral("book"), QVariant::fromValue(&book) } });
    const auto open = [&] {
        auto* window = ui.loadWindow(engine, QStringLiteral("Vela.Journal"), QStringLiteral("NotebookWindow"));
        if (!window) {
            return false;
        }
        // A platform window also hides during display recovery. Only
        // retire the document view after an accepted close request.
        QObject::connect(window, SIGNAL(retire()), window, SLOT(deleteLater()));
        window->show();
        return true;
    };
    QObject::connect(&book, &Notebook::newWindow, &engine, open);
    if (!open() || (parser.isSet(QStringLiteral("two")) && !open())) {
        return 1;
    }
    appearance->watchAndReload();
    book.refresh(parser.isSet(QStringLiteral("empty")) ? 0 : 10000);
    return app.exec();
}
