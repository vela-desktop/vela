// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "controls.h"

#include "iconprovider.h"
#include "language.h"
#include "renderingpolicy.h"
#include "waylandpresence.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSaveFile>
#include <QScreen>
#include <QtGui/qguiapplication_platform.h>
#include <wayland-client.h>
#include <QTimer>

#include <algorithm>
#include <utility>

namespace {

// A fresh Wayland toplevel can start maximized, but its compositor
// has no previous windowed size to restore. Keep that size on the
// client across a reconnect. Never resize during a normal maximize.
class WindowSize final : public QObject {
public:
    WindowSize(QQuickWindow* window, vela::controls::Application* application)
        : QObject(window)
        , m_window(window)
        , m_normal(window->size())
    {
        const auto resized = [this] {
            if (!m_recover && m_window->visibility() == QWindow::Windowed) {
                m_normal = m_window->size();
            }
        };
        // At configure time the state and the size can arrive in either order.
        connect(window, &QWindow::widthChanged, this, resized, Qt::QueuedConnection);
        connect(window, &QWindow::heightChanged, this, resized, Qt::QueuedConnection);
        connect(application, &vela::controls::Application::displayLost, this, [this] {
            const auto view = m_window->visibility();
            m_recover = view == QWindow::Maximized || view == QWindow::FullScreen;
        });
        connect(
            window, &QWindow::windowStateChanged, this,
            [this] {
                if (!m_recover || m_window->visibility() != QWindow::Windowed) {
                    return;
                }
                m_recover = false;
                if (!m_normal.isEmpty()) {
                    const auto* screen = m_window->screen();
                    m_window->resize(screen ? m_normal.boundedTo(screen->availableSize()) : m_normal);
                }
            },
            Qt::QueuedConnection);
    }

private:
    QQuickWindow* const m_window;
    QSize m_normal;
    bool m_recover = false;
};

// VELA_ROUNDED_DUMP=<directory>: a development aid for the corners' check
// (scripts/check-corners.py, docs/visual-coherence.md): twice a second, every
// shown item with a radius in every window of this program, with where it is
// and its corners, as <directory>/<program>-<pid>.json. Off unless asked.
void roundedItems(QQuickItem* item, double opacity, QRectF shown, QJsonArray& out)
{
    if (!item->isVisible()) {
        return;
    }
    opacity *= item->opacity();
    // What a clipping ancestor cuts away is not there.
    if (item->clip()) {
        shown = shown.intersected(item->mapRectToScene(QRectF(0, 0, item->width(), item->height())));
        if (shown.isEmpty()) {
            return;
        }
    }
    QVariant radius = item->property("radius");
    // A picture is a shape with square corners: what it shows, in its box.
    const bool picture = item->inherits("QQuickImage") && item->property("status").toInt() == 1;
    QRectF local(0, 0, item->width(), item->height());
    if (picture) {
        radius = 0.0;
        const double w = std::min(item->width(), item->property("paintedWidth").toDouble());
        const double h = std::min(item->height(), item->property("paintedHeight").toDouble());
        local = QRectF((item->width() - w) / 2, (item->height() - h) / 2, w, h);
    }
    if (radius.isValid() && radius.canConvert<double>() && local.width() > 0 && local.height() > 0
        && shown.intersects(item->mapRectToScene(local))) {
        const QRectF box = item->mapRectToScene(local);
        const double r = radius.toDouble();
        const auto corner = [item, r](const char* name) {
            const QVariant value = item->property(name);
            return value.isValid() ? value.toDouble() : r;
        };
        const QColor color = item->property("color").value<QColor>();
        const QObject* border = item->property("border").value<QObject*>();
        const QQmlContext* context = qmlContext(item);
        QString id;
        QString file;
        for (const QQmlContext* c = context; c && id.isEmpty(); c = c->parentContext()) {
            id = c->nameForObject(item);
            file = c->baseUrl().fileName();
        }
        if (file.isEmpty() && context) {
            file = context->baseUrl().fileName();
        }
        // The file that uses it: the nearest ancestor from another file.
        QString owner;
        for (QQuickItem* up = item->parentItem(); up && owner.isEmpty(); up = up->parentItem()) {
            const QQmlContext* c = qmlContext(up);
            if (c && !c->baseUrl().fileName().isEmpty() && c->baseUrl().fileName() != file) {
                owner = c->baseUrl().fileName() + u'#' + c->nameForObject(up) + u'/' + up->objectName();
            }
        }
        out.append(QJsonObject {
            { QStringLiteral("type"), QString::fromLatin1(item->metaObject()->className()) },
            { QStringLiteral("id"), id },
            { QStringLiteral("name"), item->objectName() },
            { QStringLiteral("file"), file },
            { QStringLiteral("owner"), owner },
            { QStringLiteral("x"), box.x() },
            { QStringLiteral("y"), box.y() },
            { QStringLiteral("w"), box.width() },
            { QStringLiteral("h"), box.height() },
            { QStringLiteral("radii"), QJsonArray { corner("topLeftRadius"), corner("topRightRadius"),
                    corner("bottomLeftRadius"), corner("bottomRightRadius") } },
            { QStringLiteral("picture"), picture },
            { QStringLiteral("alpha"), picture ? 1.0 : color.isValid() ? color.alphaF() : 0.0 },
            // A Rectangle's unset border reads 1 wide and black, and is not drawn.
            { QStringLiteral("border"), border && !(border->property("width").toDouble() == 1.0
                    && border->property("color").value<QColor>() == QColor(Qt::black))
                    ? border->property("width").toDouble() : 0.0 },
            { QStringLiteral("borderAlpha"), border ? border->property("color").value<QColor>().alphaF() : 0.0 },
            { QStringLiteral("opacity"), opacity },
        });
    }
    const QList<QQuickItem*> children = item->childItems();
    for (QQuickItem* child : children) {
        roundedItems(child, opacity, shown, out);
    }
}

void dumpRounded(const QString& directory)
{
    QJsonArray windows;
    const QWindowList all = QGuiApplication::topLevelWindows();
    for (QWindow* window : all) {
        auto* quick = qobject_cast<QQuickWindow*>(window);
        if (!quick || !quick->isVisible()) {
            continue;
        }
        QJsonArray items;
        roundedItems(quick->contentItem(), 1.0, QRectF(0, 0, quick->width(), quick->height()), items);
        windows.append(QJsonObject {
            { QStringLiteral("title"), quick->title() },
            { QStringLiteral("class"), QString::fromLatin1(quick->metaObject()->className()) },
            { QStringLiteral("name"), quick->objectName() },
            { QStringLiteral("w"), quick->width() },
            { QStringLiteral("h"), quick->height() },
            { QStringLiteral("items"), items },
        });
    }
    QSaveFile file(QDir(directory).filePath(QCoreApplication::applicationName() + u'-'
        + QString::number(QCoreApplication::applicationPid()) + QStringLiteral(".json")));
    if (file.open(QIODevice::WriteOnly)) {
        file.write(QJsonDocument(windows).toJson(QJsonDocument::Compact));
        file.commit();
    }
}

} // namespace

namespace vela::controls {

Appearance* install(QQmlEngine& engine, Appearance::Mode mode)
{
    if (!StyleForeign::instance) {
        StyleForeign::instance = new Appearance(QCoreApplication::instance(), mode);
    }
    if (!EffectsForeign::instance) {
        EffectsForeign::instance = new BackgroundEffects(QCoreApplication::instance());
    }
    // Ensure the application-wide side-button filter is installed even if QML
    // never accesses the Navigation singleton.
    vela::navigation::Buttons::instance();
    if (!engine.imageProvider(QStringLiteral("icon"))) {
        engine.addImageProvider(QStringLiteral("icon"), new IconProvider);
    }
    const QString dump = qEnvironmentVariable("VELA_ROUNDED_DUMP");
    static QPointer<QTimer> timer;
    if (!dump.isEmpty() && !timer && qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        timer = new QTimer(QCoreApplication::instance());
        QObject::connect(timer, &QTimer::timeout, timer, [dump] { dumpRounded(dump); });
        timer->start(500);
    }
    return StyleForeign::instance;
}

Application& Application::start(const QString& catalog, Appearance::Mode mode)
{
    static QPointer<Application> process;
    if (!process) {
        process = new Application(catalog, mode);
    } else if (process->m_catalog != catalog || process->m_mode != mode) {
        qFatal("Vela.Controls requires a single application catalog and appearance mode");
    }
    return *process;
}

Application::Application(const QString& catalog, Appearance::Mode mode)
    : QObject(QCoreApplication::instance())
    , m_catalog(catalog)
    , m_mode(mode)
{
    navigation::Buttons::instance()->useRegisteredWindows();
    if (qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>()) {
        connect(qGuiApp, &QGuiApplication::screenRemoved, this, &Application::checkDisplay);
        // Qt has only a placeholder screen after the last output goes
        // away. In that case reconnect removes no QScreen. Qt still
        // retires the compositor global before resetting its windows.
        auto* compositor = new WaylandPresence(&wl_compositor_interface, this);
        connect(compositor, &QWaylandClientExtension::activeChanged, this, [this, compositor] {
            if (!compositor->isActive()) {
                checkDisplay();
            }
        });
    }
    connect(qGuiApp, &QCoreApplication::aboutToQuit, this, [this] { m_quitting = true; });
    language::install(catalog, [this] {
        dates::Dates::instance()->refresh();
        emit languageChanged();
    });
}

Appearance* Application::attach(QQmlEngine& engine, const QStringList& iconPaths)
{
    Appearance* style = install(engine, m_mode);
    if (!engine.imageProvider(QStringLiteral("fileicon"))) {
        engine.addImageProvider(QStringLiteral("fileicon"), new IconProvider(32));
        if (!iconPaths.isEmpty()) {
            style->setApplicationIconPaths(iconPaths);
        }
    }
    connect(this, &Application::languageChanged, &engine, &QQmlEngine::retranslate, Qt::UniqueConnection);
    return style;
}

QQuickWindow* Application::loadWindow(QQmlApplicationEngine& engine, const QString& uri, const QString& component)
{
    attach(engine);
    const auto index = engine.rootObjects().size();
    engine.loadFromModule(uri, component);
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().value(index));
    if (!window || window->isVisible()) {
        qWarning() << "Expected a hidden root window for" << uri << component;
        return nullptr;
    }
    rendering::requireVulkan(window);
    EffectsForeign::instance->registerWindow(window);
    m_windows.removeAll(nullptr);
    m_windows.append(window);
    new WindowSize(window, this);
    return window;
}

void Application::checkDisplay()
{
    auto* wayland = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
    auto* display = wayland ? wayland->display() : nullptr;
    if (m_quitting || m_reconnecting || !display || !wl_display_get_error(display)) {
        return; // an ordinary monitor change keeps the connection and the swapchains
    }

    // QtWayland removes the screens before it replaces the connection.
    // The scene graph can otherwise reuse a Vulkan swapchain pointing at
    // the old display. Release the platform windows on this side of the
    // change, retaining the engines, QML items and application models.
    m_reconnecting = true;
    emit displayLost();
    if (EffectsForeign::instance) {
        EffectsForeign::instance->shutdown();
    }
    auto windows = m_windows;
    // Qt Quick Dialogs can have a Vulkan window of their own. Retire
    // these before the native parent can send its transients a close.
    const auto topLevels = QGuiApplication::topLevelWindows();
    for (QWindow* candidate : topLevels) {
        auto* child = qobject_cast<QQuickWindow*>(candidate);
        if (child && !windows.contains(child)) {
            windows.prepend(child);
        }
    }
    auto* active = QGuiApplication::focusWindow();
    for (const auto& window : windows) {
        if (!window || !window->handle()) {
            continue;
        }
        // The native helper is owned by a Qt dialog. Re-showing only
        // its window leaves a visible dialog that cannot be dismissed.
        // Follow its normal close path instead and let the owner reopen.
        const bool helper = !m_windows.contains(window) && window->transientParent();
        if (helper && window->isVisible()) {
            window->close();
            if (!window || !window->handle()) {
                continue;
            }
        }
        if (window->isVisible() && !helper) {
            const auto view = qMakePair(window, window->visibility());
            if (window == active) {
                m_restore.append(view);
            } else {
                m_restore.prepend(view);
            }
        }
        window->destroy();
    }

    // Re-enter Qt only after it has finished recreating the seat, registry
    // and screens. A window or its entire engine may have gone away.
    QTimer::singleShot(0, this, &Application::restoreWindows);
}

void Application::restoreWindows()
{
    if (m_quitting) {
        return;
    }
    auto* wayland = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
    auto* display = wayland ? wayland->display() : nullptr;
    if (!display || wl_display_get_error(display)) {
        // A monitor might have vanished just before Qt noticed the
        // disconnect, or the replacement connection may itself be down.
        QTimer::singleShot(25, this, &Application::restoreWindows);
        return;
    }
    const auto restore = std::exchange(m_restore, {});
    m_reconnecting = false;
    if (EffectsForeign::instance) {
        EffectsForeign::instance->bindDisplay();
    }
    emit displayRestored();
    for (const auto& [window, visibility] : restore) {
        if (window && !window->isVisible()) {
            window->setVisibility(visibility);
        }
    }
}

} // namespace vela::controls

Appearance* StyleForeign::create(QQmlEngine*, QJSEngine* engine)
{
    if (!instance) {
        instance = new Appearance(QCoreApplication::instance());
    }
    // The singleton belongs to the app, not to the QML engine.
    engine->setObjectOwnership(instance, QJSEngine::CppOwnership);
    return instance;
}

BackgroundEffects* EffectsForeign::create(QQmlEngine*, QJSEngine* engine)
{
    if (!instance) {
        instance = new BackgroundEffects(QCoreApplication::instance());
    }
    engine->setObjectOwnership(instance, QJSEngine::CppOwnership);
    return instance;
}

vela::navigation::Buttons* NavigationForeign::create(QQmlEngine*, QJSEngine* engine)
{
    auto* buttons = vela::navigation::Buttons::instance();
    engine->setObjectOwnership(buttons, QJSEngine::CppOwnership);
    return buttons;
}

vela::dates::Dates* DatesForeign::create(QQmlEngine*, QJSEngine* engine)
{
    auto* dates = vela::dates::Dates::instance();
    engine->setObjectOwnership(dates, QJSEngine::CppOwnership);
    return dates;
}
