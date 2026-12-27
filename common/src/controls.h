// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Vela.Controls' C++ singletons: the look (Style: light or dark, accent, Mica,
// icons), the compositor's blur (Effects), side-button navigation (Navigation)
// and the date formats (Dates). The app creates them with install(), before
// loading QML.

#include "appearance.h"
#include "backgroundeffects.h"
#include "dates.h"
#include "navigationbuttons.h"

#include <QQmlEngine>

class QQmlApplicationEngine;
class QQuickWindow;

namespace vela::controls {

// Mode::Shell for system UI (the shell, the polkit dialog), Mode::Apps for
// apps. Also registers the icons (image://icon/...). Returns Style: call its
// watch() to follow Settings live (after the first frame, if startup counts).
// Rendering is configured explicitly by each Vela UI app, not by linking
// the controls library.
Appearance* install(QQmlEngine& engine, Appearance::Mode mode);

// Process ownership is separate from the engines, which may be replaced
// without interrupting the language watcher or the application's models.
class Application final : public QObject {
    Q_OBJECT

public:
    static Application& start(const QString& catalog, Appearance::Mode mode = Appearance::Mode::Apps);
    Appearance* attach(QQmlEngine& engine, const QStringList& iconPaths = {});
    // Load one hidden root and install its Vulkan check and effect watch.
    // The owner connects any startup work, then calls show().
    QQuickWindow* loadWindow(QQmlApplicationEngine& engine, const QString& uri, const QString& component);

signals:
    void languageChanged();
    // Discard any borrowed handles and unfinished interactions on the
    // old display. New per-display services can bind after Qt reconnects.
    void displayLost();
    void displayRestored();

private:
    void watchDisplay();
    void checkDisplay();
    void restoreWindows();
    bool m_reconnecting = false;
    bool m_quitting = false;
    QList<QPointer<QQuickWindow>> m_windows;
    QList<QPair<QPointer<QQuickWindow>, QWindow::Visibility>> m_restore;
    Application(const QString& catalog, Appearance::Mode mode);
    QString m_catalog;
    Appearance::Mode m_mode;
};

} // namespace vela::controls

struct StyleForeign {
    Q_GADGET
    QML_FOREIGN(Appearance)
    QML_NAMED_ELEMENT(Style)
    QML_SINGLETON
public:
    inline static Appearance* instance = nullptr;
    static Appearance* create(QQmlEngine*, QJSEngine* engine);
};

struct EffectsForeign {
    Q_GADGET
    QML_FOREIGN(BackgroundEffects)
    QML_NAMED_ELEMENT(Effects)
    QML_SINGLETON
public:
    inline static BackgroundEffects* instance = nullptr;
    static BackgroundEffects* create(QQmlEngine*, QJSEngine* engine);
};

struct RouteForeign {
    Q_GADGET
    QML_FOREIGN(vela::navigation::Route)
    QML_ANONYMOUS
};

struct NavigationForeign {
    Q_GADGET
    QML_FOREIGN(vela::navigation::Buttons)
    QML_NAMED_ELEMENT(Navigation)
    QML_SINGLETON
public:
    static vela::navigation::Buttons* create(QQmlEngine*, QJSEngine* engine);
};

struct DatesForeign {
    Q_GADGET
    QML_FOREIGN(vela::dates::Dates)
    QML_NAMED_ELEMENT(Dates)
    QML_SINGLETON
public:
    static vela::dates::Dates* create(QQmlEngine*, QJSEngine* engine);
};
