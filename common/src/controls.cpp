// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "controls.h"

#include "controlsregistration.h"
#include "iconprovider.h"
#include "language.h"
#include "quickitems.h"
#include "renderingpolicy.h"

#include <QCoreApplication>
#include <QDir>
#include <QEvent>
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
#include <QTimer>

#include <algorithm>

namespace {

// A fresh Wayland toplevel can start maximized or fullscreen. Its
// compositor has no previous windowed size to restore after a restart.
// Remember that size on the client for the first return to windowed.
class WindowSize final : public QObject {
public:
    WindowSize(QQuickWindow* window, vela::controls::Application* application)
        : QObject(window)
        , m_window(window)
        , m_normal(window->size())
    {
        window->installEventFilter(this);
        connect(application, &vela::controls::Application::displayLost, this, [this, application] {
            const auto view = m_window->visibility();
            if (m_recover && view == QWindow::Windowed) {
                // A second disconnect interrupted the restore request.
                // The next toplevel will start windowed, so supply its
                // size before the application shows it again.
                connect(application, &vela::controls::Application::displayRestored, this, &WindowSize::restoreSize,
                    Qt::SingleShotConnection);
            }
            m_recover = view == QWindow::Maximized || view == QWindow::FullScreen;
        });
    }

private:
    bool eventFilter(QObject*, QEvent* event) override
    {
        // A client can request a state change before the compositor
        // answers. A server-initiated maximize can send the resize first.
        // Check the state on both sides of Qt's platform event delivery.
        // A configure with unchanged dimensions has no resize event.
        const bool reply = m_recover && event->type() == QEvent::WindowStateChange && event->spontaneous();
        if ((event->type() == QEvent::Resize || reply) && m_window->visibility() == QWindow::Windowed) {
            QMetaObject::invokeMethod(this, &WindowSize::configured, Qt::QueuedConnection);
        }
        return false;
    }

    void configured()
    {
        if (m_window->visibility() != QWindow::Windowed) {
            return;
        }
        if (m_recover) {
            m_recover = false;
            restoreSize();
        } else {
            m_normal = m_window->size();
        }
    }

    void restoreSize()
    {
        if (m_normal.isEmpty()) {
            return;
        }
        const auto* screen = m_window->screen();
        const auto available = screen ? screen->availableSize() : QSize();
        m_window->resize(available.isEmpty() ? m_normal : m_normal.boundedTo(available));
    }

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
    const bool picture = vela::quick::isReadyImage(item);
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
    // Install the filter even in applications which do not use the
    // Navigation singleton directly from QML.
    auto* buttons = navigation::Buttons::instance();
    if (!EffectsForeign::instance) {
        auto* effects = new BackgroundEffects(QCoreApplication::instance());
        EffectsForeign::instance = effects;
        QObject::connect(effects, &BackgroundEffects::pointerHover, buttons, &navigation::Buttons::setCompositorHover);
        QObject::connect(
            effects, &BackgroundEffects::pointerHoverEnded, buttons, &navigation::Buttons::releaseCompositorHover);
    }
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
    watchDisplay();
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

BackgroundEffects* effects()
{
    return EffectsForeign::instance;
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
