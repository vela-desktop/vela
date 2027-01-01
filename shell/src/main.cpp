// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// vela-shell: Vela's taskbar and Start menu.
//
// Layer-shell windows tell the compositor where to stack the shell and
// which space to reserve on each output. Compatible panels can take turns
// in the same window.

#include "alloc/new_handler.h"
#include "processenvironment.h"
#include "renderingpolicy.h"
#include "accessibility.h"
#include "appmodel.h"
#include "appusage.h"
#include "knownapps.h"
#include "audio.h"
#include "audioapps.h"
#include "batterynotices.h"
#include "bluetooth/bluetooth.h"
#include "bluetoothprompts.h"
#include "updatenotices.h"
#include "crashnotices.h"
#include "updates/updates.h"
#include "brightness.h"
#include "clipboard.h"
#include "config.h"
#include "dates.h"
#include "backgroundeffects.h"
#include "controls.h"
#include "desktopmodel.h"
#include "fileactions.h"
#include "fileproperties.h"
#include "filethumbnails.h"
#include "foreigntoplevels.h"
#include "iconprovider.h"
#include "jumplists.h"
#include "language.h"
#include "levelmeter.h"
#include "mediakeys.h"
#include "mica.h"
#include "themefile.h"
#include "network.h"
#include "notificationactivation.h"
#include "notifications.h"
#include "notificationstack.h"
#include "searchresults.h"
#include "sleepguard.h"
#include "powercontroller.h"
#include "quickitems.h"
#include "servicemenus.h"
#include "shellcontroller.h"
#include "shortcutrunner.h"
#include "snip.h"
#include "soundkeys.h"
#include "systemactions.h"
#include "systemstatus.h"
#include "taskbarmodel.h"
#include "launcherentry.h"
#include "transfermonitor.h"
#include "tray.h"
#include "touchscreenwatch.h"
#include "wallpaperprovider.h"
#include "screensharing.h"
#include "screenwindows.h"
#include "../../common/primaryoutput.h"
#include "workspaces.h"
#include "windowcapture.h"
#include "windowicons.h"

#include <LayerShellQt/Window>

#include <QCoreApplication>
#include <QClipboard>
#include <QGuiApplication>
#include <QIcon>
#include <QLocale>
#include <QLoggingCategory>
#include <QMetaEnum>
#include <QMouseEvent>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickGraphicsConfiguration>
#include <QQuickItem>
#include <QQuickWindow>
#include <QPointer>
#include <QScreen>
#include <QStyleHints>
#include <QSurfaceFormat>
#include <QTimer>
#include <QtDebug>
#include <QtQml/QQmlExtensionPlugin>

#ifdef __GLIBC__
#include <malloc.h>
#endif

#include <array>
#include <chrono>
#include <cstdio>
#include <functional>
#include <memory>
#include <utility>

Q_IMPORT_QML_PLUGIN(Vela_ControlsPlugin)
Q_IMPORT_QML_PLUGIN(Vela_Bluetooth_UiPlugin)

namespace {

using LayerWindow = LayerShellQt::Window;

// Q_LOGGING_CATEGORY, not Q_STATIC_LOGGING_CATEGORY (Qt 6.9): the shell builds with Qt 6.5.
Q_LOGGING_CATEGORY(lcPanels, "vela.shell.panels", QtInfoMsg)

// Opt-in diagnostics for the real functional test: observe the event *before*
// Qt Quick maps it into MouseArea coordinates. Never adjust or consume input.
class SelectionInputTrace : public QObject {
public:
    explicit SelectionInputTrace(QQuickWindow* window) : QObject(window), m_window(window) {}

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (watched == m_window && (event->type() == QEvent::MouseButtonPress
                || event->type() == QEvent::MouseButtonRelease || event->type() == QEvent::MouseMove)) {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() == Qt::LeftButton || (mouse->buttons() & Qt::LeftButton)) {
                const QPointF local = mouse->position();
                const QPointF global = mouse->globalPosition();
                const QString screenName = m_window->screen() ? m_window->screen()->name() : QStringLiteral("none");
                qInfo("VELA_SELECTION qt event=%d screen=%s local=%.8f,%.8f global=%.8f,%.8f "
                      "window=%dx%d effectiveDpr=%.8f",
                      int(event->type()), qPrintable(screenName), local.x(), local.y(), global.x(), global.y(),
                      m_window->width(), m_window->height(), m_window->effectiveDevicePixelRatio());
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    QQuickWindow* m_window;
};

// How long a hidden panel keeps its graphics (docs/shell-graphics-memory.md).
// Each window renders with its own QRhi, whose allocator holds about 80 MiB of
// VRAM and 32 MiB of GTT on RADV, mostly empty blocks. Reopened sooner, a
// panel keeps its surface and swapchain too and maps with its first frame
// (about 2 ms); later it opens as the first time (about 8 ms).
constexpr std::chrono::seconds panelGraphicsKept { 10 };

// Has every Shape drawn with the curve renderer under root build its paths
// again, and returns how many. Qt forgets them when the scene graph is
// rebuilt: QQuickShapeCurveRenderer::setRootNode() drops the old nodes
// without marking the paths dirty, so the Shape stays empty (#326; Qt 6.11
// to dev). Setting preferredRendererType marks them all dirty; set and set
// back before the next polish, the renderer stays the same and only the
// first frame computes them, as on the panel's first opening. The geometry
// renderer rebuilds by itself. Shapes outside the tree get rebuilt when they
// enter a window.
int rebuildCurveShapes(QQuickItem* root)
{
    int rebuilt = 0;
    QList<QQuickItem*> items { root };
    while (!items.isEmpty()) {
        QQuickItem* item = items.takeLast();
        items += item->childItems();
        const QMetaEnum types = vela::quick::propertyEnum(item, "rendererType");
        if (!types.isValid()) {
            continue;
        }
        const int curve = types.keyToValue("CurveRenderer");
        if (curve < 0 || item->property("rendererType").toInt() != curve) {
            continue;
        }
        const QMetaObject* meta = item->metaObject();
        const QMetaProperty renderer = meta->property(meta->indexOfProperty("preferredRendererType"));
        const int geometry = types.keyToValue("GeometryRenderer");
        if (!renderer.isWritable() || geometry < 0) {
            continue;
        }
        const QVariant preferred = renderer.read(item);
        renderer.write(item, geometry);
        renderer.write(item, preferred);
        rebuilt++;
    }
    return rebuilt;
}

void releaseHiddenPanel(QQuickWindow* window, const QString& name)
{
    // Hidden, the window keeps its wl_surface, swapchain and QRhi; shown
    // again, LayerShellQt gives the surface a new layer role, configured
    // before its first buffer. After panelGraphicsKept, destroy() gives back
    // the surface and swapchain and releaseResources() the QRhi. The QML
    // window, models and LayerShellQt settings stay.
    auto* release = new QTimer(window);
    release->setSingleShot(true);
    release->setInterval(panelGraphicsKept);
    QObject::connect(release, &QTimer::timeout, window, [window] {
        if (window->isVisible()) {
            return;
        }
        window->destroy();
        window->setPersistentGraphics(false);
        window->setPersistentSceneGraph(false);
        window->releaseResources();
    });
    QObject::connect(window, &QWindow::visibleChanged, window, [window, release](bool visible) {
        if (visible) {
            release->stop();
            if (!window->isPersistentSceneGraph()) {
                // Released: its first frame builds a new scene graph.
                const int rebuilt = rebuildCurveShapes(window->contentItem());
                qCDebug(
                    lcPanels, "%s rebuilds %d curve shapes", qPrintable(LayerWindow::get(window)->scope()), rebuilt);
            }
            // Kept from the next hide on, until the timer.
            window->setPersistentGraphics(true);
            window->setPersistentSceneGraph(true);
        } else {
            release->start();
        }
    });
    // On the render thread, once the QRhi is gone: what the tests wait for.
    QObject::connect(
        window, &QQuickWindow::sceneGraphInvalidated, window,
        [name] { qCDebug(lcPanels, "%s released its graphics", qPrintable(name)); }, Qt::DirectConnection);
}

bool vertical(const QString& position)
{
    return position == QLatin1String("left") || position == QLatin1String("right");
}

// The taskbar's edge (taskbar/position, docs/taskbar.md §11).
LayerWindow::Anchors barEdge(const QString& position)
{
    return position == QLatin1String("top")  ? LayerWindow::AnchorTop
        : position == QLatin1String("left")  ? LayerWindow::AnchorLeft
        : position == QLatin1String("right") ? LayerWindow::AnchorRight
                                             : LayerWindow::AnchorBottom;
}

// The corner of the clock, where the tray's panels open: the notifications
// too (Styles.taskbar.trayCorner).
LayerWindow::Anchors trayCorner(const QString& position)
{
    const LayerWindow::Anchors side =
        position == QLatin1String("top") ? LayerWindow::AnchorTop : LayerWindow::AnchorBottom;
    return side | (position == QLatin1String("left") ? LayerWindow::AnchorLeft : LayerWindow::AnchorRight);
}

// Match the output requested when LayerShellQt assigns the role, including
// a panel explicitly retargeted since its last showing.
void trackPanel(QQuickWindow* window, LayerWindow* layer)
{
    qCDebug(lcPanels, "%s 2D depth buffer %s", qPrintable(layer->scope()),
        window->graphicsConfiguration().isDepthBufferEnabledFor2D() ? "on" : "off");
    vela::controls::effects()->registerWindow(window, layer->scope(), [window, layer] {
        QScreen* screen = layer->screen() ? layer->screen() : window->screen();
        return screen ? screen->name() : QString();
    });
}

void setupTaskbar(QQuickWindow* window, QScreen* screen, const Config* config)
{
    LayerWindow* layer = LayerWindow::get(window);
    layer->setScreen(screen); // one per output (ScreenWindows)
    layer->setScope(QStringLiteral("vela-taskbar"));
    trackPanel(window, layer);
    layer->setLayer(LayerWindow::LayerTop);
    layer->setKeyboardInteractivity(LayerWindow::KeyboardInteractivityNone);
    // Along its edge, the whole side; it reserves its thickness, so maximized
    // windows don't cover it. A taskbar style's height (taskbar-height): the
    // reserved space follows.
    const auto place = [window, layer, config] {
        const QString position = config->taskbarPosition();
        const LayerWindow::Anchors along = vertical(position)
            ? LayerWindow::Anchors(LayerWindow::AnchorTop) | LayerWindow::AnchorBottom
            : LayerWindow::Anchors(LayerWindow::AnchorLeft) | LayerWindow::AnchorRight;
        const LayerWindow::Anchors anchors = barEdge(position) | along;
        if (layer->anchors() != anchors) {
            layer->setAnchors(anchors);
        }
        const int thickness = vertical(position) ? window->width() : window->height();
        if (layer->exclusionZone() != thickness) {
            layer->setExclusiveZone(thickness);
        }
    };
    place();
    QObject::connect(window, &QWindow::heightChanged, window, place);
    QObject::connect(window, &QWindow::widthChanged, window, place);
    QObject::connect(config, &Config::taskbarChanged, window, place);
    vela::rendering::requireVulkan(window);
}

void setupWallpaper(QQuickWindow* window, QScreen* screen)
{
    LayerWindow* layer = LayerWindow::get(window);
    layer->setScreen(screen); // this very output, not the one the compositor would choose
    layer->setScope(QStringLiteral("vela-wallpaper"));
    layer->setLayer(LayerWindow::LayerBackground);
    layer->setAnchors(LayerWindow::Anchors(LayerWindow::AnchorTop) | LayerWindow::AnchorBottom
        | LayerWindow::AnchorLeft | LayerWindow::AnchorRight);
    layer->setExclusiveZone(-1); // the whole output, also below the taskbar
    // Desktop icons take the keyboard when clicked (F2, Del, Ctrl+C...).
    layer->setKeyboardInteractivity(LayerWindow::KeyboardInteractivityOnDemand);
    if (qEnvironmentVariableIsSet("VELA_DEBUG_SELECTION")) {
        window->setProperty("selectionTraceEnabled", true);
        window->installEventFilter(new SelectionInputTrace(window));
    }
}

// The shell's other windows: one each, made layer-shell surfaces by
// loadPanel. Anchored at no edge, the compositor centers a window; an
// exclusive zone of -1 covers the whole output, also below the taskbar, and 0
// keeps out of the space the taskbar reserved.
struct Panel {
    const char* qml = nullptr; // the component in Vela.Shell
    const char* scope = nullptr;
    LayerWindow::Layer layer {};
    LayerWindow::Anchors anchors {};
    int exclusiveZone = 0;
    LayerWindow::KeyboardInteractivity keyboard {};
    QMargins margins = {};
    bool clickThrough = false; // neither clicks nor keyboard
};

constexpr LayerWindow::Anchors centered;
constexpr LayerWindow::Anchors bottom(LayerWindow::AnchorBottom);
constexpr LayerWindow::Anchors bottomLeft = bottom | LayerWindow::AnchorLeft;
constexpr LayerWindow::Anchors bottomRight = bottom | LayerWindow::AnchorRight;
constexpr LayerWindow::Anchors fill = bottom | LayerWindow::AnchorTop | LayerWindow::AnchorLeft | LayerWindow::AnchorRight;
constexpr auto layerTop = LayerWindow::LayerTop;
constexpr auto layerOverlay = LayerWindow::LayerOverlay;
constexpr auto keysNone = LayerWindow::KeyboardInteractivityNone;
constexpr auto keysOnDemand = LayerWindow::KeyboardInteractivityOnDemand;
constexpr auto keysExclusive = LayerWindow::KeyboardInteractivityExclusive;

const Panel panels[] = {
    // Above the taskbar, which reserved its space: the window touches it, so
    // the rising panel is cut there and seems to come out from behind it,
    // like on Windows 11. Centered or at the left: placeStartMenu.
    { "StartMenu", "vela-start-menu", layerTop, bottom, 0, keysOnDemand },
    // Fullscreen and transparent, the panel in the center. The keyboard stays
    // with the compositor, which handles Alt+Tab.
    { "Switcher", "vela-switcher", layerOverlay, fill, -1, keysNone },
    { "NotificationPopups", "vela-notifications", layerOverlay, bottomRight, 0, keysNone },
    // Questions such as "Empty Recycle Bin", and what to share on screen.
    { "ConfirmDialog", "vela-confirm", layerOverlay, centered, 0, keysOnDemand },
    { "SourceChooser", "vela-share", layerOverlay, centered, 0, keysOnDemand },
    // The Bluetooth agent's questions (docs/bluetooth.md §9.3).
    { "BluetoothDialog", "vela-bluetooth-question", layerOverlay, centered, 0, keysOnDemand },
    { "PropertiesDialog", "vela-properties", layerTop, centered, 0, keysOnDemand },
    { "QuickSettings", "vela-quick-settings", layerTop, bottomRight, 0, keysOnDemand },
    { "NotificationCenter", "vela-notification-center", layerTop, bottomRight, 0, keysOnDemand },
    // The desktop's name in the center of the output.
    { "DesktopOsd", "vela-desktop-osd", layerOverlay, centered, -1, keysNone, {}, true },
    // The volume: above fullscreen windows too, like Windows 11. It takes the
    // mouse (drag, mute, wheel). The window touches the taskbar, the pill
    // rests 12 units above it.
    { "VolumeOsd", "vela-volume-osd", layerOverlay, bottom, 0, keysNone },
    // Caps Lock on or off, where the volume appears; the mouse goes through.
    { "CapsLockOsd", "vela-caps-lock-osd", layerOverlay, bottom, 0, keysNone, {}, true },
    // The distance from the left edge is decided by the button
    // (ShellController::placeAtLeft).
    { "TrayOverflow", "vela-tray-overflow", layerTop, bottomLeft, 0, keysOnDemand },
    { "TaskbarPreview", "vela-taskbar-preview", layerTop, bottomLeft, 0, keysNone },
    // Placed the same way; the mouse goes through. "overlay" for the
    // notifications and the volume, which are there too: over the panels it
    // would be in front anyway, shown last (docs/visual-coherence.md §6.14).
    { "TaskbarTooltip", "vela-taskbar-tooltip", layerOverlay, bottomLeft, 0, keysNone, {}, true },
    { "FileDialogs", "vela-file-dialogs", layerTop, centered, 0, keysOnDemand },
    { "ClipboardPanel", "vela-clipboard", layerTop, bottomRight, 0, keysOnDemand },
};

// QML windows start invisible: they become layer-shell surfaces BEFORE
// they're shown.
QQuickWindow* loadPanel(QQmlApplicationEngine& engine, const Panel& panel)
{
    const qsizetype loaded = engine.rootObjects().size();
    engine.loadFromModule("Vela.Shell", panel.qml);
    if (engine.rootObjects().size() == loaded) {
        return nullptr;
    }
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().last());
    if (!window) {
        return nullptr;
    }
    LayerWindow* layer = LayerWindow::get(window);
    layer->setScope(QString::fromLatin1(panel.scope));
    trackPanel(window, layer);
    layer->setLayer(panel.layer);
    layer->setAnchors(panel.anchors);
    layer->setExclusiveZone(panel.exclusiveZone);
    layer->setMargins(panel.margins);
    layer->setKeyboardInteractivity(panel.keyboard);
    if (panel.clickThrough) {
        window->setFlag(Qt::WindowTransparentForInput);
    }
    // Panels come and go: a hidden one gives its surface and graphics back
    // after a while. The taskbar and the wallpapers (ScreenWindows) stay
    // mapped all session.
    releaseHiddenPanel(window, layer->scope());
    return window;
}

// Two panels with the same geometry and layer settings can keep one
// swapchain and render thread. Overlap and repeated use of both panels
// on different displays can use a second window.
class FullPanelWindows : public QObject {
public:
    FullPanelWindows(ShellController& shell, LayerWindow::Layer level, int zone,
        LayerWindow::KeyboardInteractivity keyboard, const QString& name)
        : m_shell(shell)
    {
        for (auto& window : m_windows) {
            window.setColor(Qt::transparent);
            auto* layer = LayerWindow::get(&window);
            layer->setLayer(level);
            layer->setAnchors(fill);
            layer->setExclusiveZone(zone);
            layer->setKeyboardInteractivity(keyboard);
            releaseHiddenPanel(&window, name);
        }
    }

    bool load(QQmlApplicationEngine& engine, const char* qml, const QString& scope)
    {
        const qsizetype loaded = engine.rootObjects().size();
        engine.loadFromModule("Vela.Shell", qml);
        if (engine.rootObjects().size() == loaded) {
            return false;
        }
        auto* panel = qobject_cast<QQuickItem*>(engine.rootObjects().constLast());
        if (!panel) {
            return false;
        }
        // The effective visibility of a detached root stays false. Attach
        // both pages before listening for their first show.
        panel->setParentItem(m_windows.front().contentItem());
        connect(panel, &QQuickItem::visibleChanged, this, [this, panel, scope] {
            if (panel->isVisible()) {
                show(panel, scope);
            } else if (auto* window = panel->window(); window && LayerWindow::get(window)->scope() == scope) {
                window->hide();
            }
        });
        return true;
    }

private:
    QQuickWindow* available(const QString& output, const QString& scope)
    {
        QQuickWindow* kept = nullptr;
        QQuickWindow* spare = nullptr;
        for (auto& window : m_windows) {
            if (window.isVisible()) {
                continue;
            }
            if (!window.handle()) {
                if (!spare) {
                    spare = &window;
                }
            } else if (window.screen() && window.screen()->name() == output) {
                return &window;
            } else if (!kept || LayerWindow::get(&window)->scope() == scope) {
                kept = &window;
            }
        }
        if (!kept) {
            m_departed.clear();
            return spare;
        }

        // Move the existing device once. If the other panel returns to the
        // previous display while that device is still kept, retain both
        // surfaces. Repeated moves leave command buffers in the same QRhi.
        // A single panel changing displays still needs only one window.
        if (spare && m_departed && m_departed->name() == output && LayerWindow::get(kept)->scope() != scope) {
            m_departed.clear();
            return spare;
        }
        m_departed = spare ? kept->screen() : nullptr;
        return kept;
    }

    void show(QQuickItem* panel, const QString& scope)
    {
        QString output = panel->property("targetOutput").toString();
        if (output.isEmpty()) {
            output = m_shell.primaryScreen();
        }
        auto* window = available(output, scope);
        if (!window) {
            qCWarning(lcPanels, "No free window for %s", qPrintable(scope));
            panel->setVisible(false);
            return;
        }
        auto* layer = LayerWindow::get(window);
        if (layer->scope() != scope) {
            // Hide discarded the old layer role and discovery watch. The
            // next show needs the new namespace and its own blur region.
            layer->setScope(scope);
            trackPanel(window, layer);
            vela::controls::effects()->setBlur(window, {});
        }
        m_shell.placeOnScreen(window, output);
        panel->setParentItem(window->contentItem());
        window->show();
    }

    ShellController& m_shell;
    std::array<QQuickWindow, 2> m_windows;
    QPointer<QScreen> m_departed;
};

// Start opens above its button: at the bottom left where the apps are at the
// screen's left, its window touching the output's edge and the panel 12 units
// from it (StartMenu.qml's `atLeft`). That is the alignment "left", unless a
// fitted pill places the apps itself: centered, or at the left with
// taskbar-edge=2 (Left pill). themefile.h's taskbarLayout() is the rule,
// the one Styles.qml and Taskbar.qml draw with.
// On a top bar the same, below it; on a vertical bar Start opens beside it,
// at the top (docs/taskbar.md §11.3), where its button is.
void placeStartMenu(
    QQuickWindow* window, const QString& alignment, const QString& position, const QVariantMap& theme, bool light)
{
    LayerWindow* layer = LayerWindow::get(window);
    const bool side = vertical(position);
    const bool left = !side && vela::themes::taskbarLayout(theme, light).appsAtLeft(alignment);
    const LayerWindow::Anchors anchors = side
        ? barEdge(position) | LayerWindow::AnchorTop
        : barEdge(position) | (left ? LayerWindow::AnchorLeft : LayerWindow::Anchors());
    layer->setAnchors(anchors);
    window->setProperty("atLeft", left);
}

// The panels whose corner follows the bar's edge and stays there: the
// notifications in the clock's corner, the volume indicator and the Caps Lock
// display against the bar (or at the bottom, beside a vertical one).
void placeForPosition(QQuickWindow* window, const char* qml, const QString& position)
{
    LayerWindow* layer = LayerWindow::get(window);
    if (qstrcmp(qml, "NotificationPopups") == 0 || qstrcmp(qml, "ClipboardPanel") == 0) {
        layer->setAnchors(trayCorner(position));
    } else if (qstrcmp(qml, "VolumeOsd") == 0 || qstrcmp(qml, "CapsLockOsd") == 0) {
        layer->setAnchors(position == QLatin1String("top") ? LayerWindow::AnchorTop : LayerWindow::AnchorBottom);
    }
}

} // namespace

/** Configure text before Qt startup and run the shell's desktop surfaces and services. */
int main(int argc, char* argv[])
{
    vela::install_new_handler("vela-shell");
    // Explicit activation of the portal's desktop entry must not start another shell.
    if (argc > 1 && QByteArray(argv[1]) == "--help") {
        std::puts("Usage: vela-shell [--choose-source | --check-icons]");
        return 0;
    }
    // "vela-shell --choose-source": the chooser xdg-desktop-portal-wlr
    // launches when an app wants to share the screen. It asks the already open
    // shell, which shows the choice, and prints the answer for the portal.
    if (argc > 1 && QByteArray(argv[1]) == "--choose-source") {
        QCoreApplication app(argc, argv);
        const QByteArray answer = ShellController::askRunningInstance("choose-source");
        if (!answer.isEmpty()) {
            std::printf("%s\n", answer.constData());
        }
        return 0;
    }

#ifdef __GLIBC__
    // Keep startup allocations from spreading across arenas on large machines.
    // mallopt is local to the shell and preserves the environment of launched apps.
    if (!qEnvironmentVariableIsSet("MALLOC_ARENA_MAX")
        && !qgetenv("GLIBC_TUNABLES").contains("glibc.malloc.arena_max=")) {
        mallopt(M_ARENA_MAX, 2);
    }
#endif
    // Shell scenes use 2D drawing and axis-aligned clips. Let Qt omit the
    // depth/stencil attachment on each swapchain. Set this before Qt caches
    // the default, and keep it out of applications launched by the shell.
    vela::process::setPrivateEnvironmentDefault("QSG_NO_DEPTH_BUFFER", "1");
    vela::rendering::configureApplication();
    QGuiApplication app(argc, argv);
    // Select the shell renderer locally so launched applications keep their own Qt settings.
    vela::rendering::selectVulkan();
    QGuiApplication::setApplicationName(QStringLiteral("vela-shell"));
    QGuiApplication::setDesktopFileName(QStringLiteral("vela-shell"));
    QGuiApplication::setOrganizationName(QStringLiteral("Vela"));
    QGuiApplication::setQuitOnLastWindowClosed(false);
    // Source builds and GPU runners need a populated icon theme, not only
    // hicolor's empty directory skeleton. Check through the same Qt loader
    // and mode selection as the real shell, before starting any services.
    if (app.arguments().contains(QStringLiteral("--check-icons"))) {
        QIcon::setFallbackThemeName(QStringLiteral("hicolor"));
        bool ok = true;
        for (bool light : { false, true }) {
            applyIconTheme(light);
            for (const char* name : { "system-shutdown", "system-reboot", "system-suspend",
                     "edit-copy", "window-close", "application-x-executable" }) {
                const QIcon icon = QIcon::fromTheme(QString::fromLatin1(name));
                if (icon.isNull() || icon.pixmap(QSize(16, 16), 1.0).isNull()) {
                    qCritical("Icon theme '%s' cannot render '%s' (%s mode)",
                        qPrintable(QIcon::themeName()), name, light ? "light" : "dark");
                    ok = false;
                }
            }
        }
        if (!ok) {
            qCritical("Install a complete icon theme (Arch/CachyOS: breeze-icons) and Qt SVG support "
                      "(qt6-svg). Qt icon search paths: %s", qPrintable(QIcon::themeSearchPaths().join(u':')));
        }
        return ok ? 0 : 1;
    }
    // VELA_STILL (an ISO date and time): still pictures that don't change
    // with when they are taken (scripts/theme-pictures.py). The clock and the
    // calendar show that time (ShellController::now()), carets don't blink.
    if (QDateTime::fromString(qEnvironmentVariable("VELA_STILL"), Qt::ISODate).isValid()) {
        QGuiApplication::styleHints()->setCursorFlashTime(0);
    }
    // Before anything else: the C++ models are born already translated too.
    QQmlApplicationEngine* qmlEngine = nullptr;
    AppModel* appModel = nullptr;
    DesktopModel* desktopModel = nullptr;
    vela::audio::Audio* audioModel = nullptr;
    ScreenSharing* sharingModel = nullptr;
    SearchResults* resultsModel = nullptr;
    std::function<void()> refreshTranslations = [&qmlEngine, &appModel, &desktopModel, &audioModel, &sharingModel,
                                                    &resultsModel] {
        if (appModel) {
            appModel->reload(); // app names in the new language (Name[en], Name[it])
        }
        if (audioModel && appModel) {
            audioModel->setAppResolver(audioAppResolver(*appModel)); // the mixers' and screen sharing's apps
        }
        if (sharingModel) {
            sharingModel->refresh(); // who shares what, in the new language
        }
        if (desktopModel) {
            desktopModel->refresh(); // the Recycle Bin
        }
        // Refresh date patterns synchronously before QML re-evaluates
        // bindings on Qt.uiLanguage, avoiding a stale-pattern flash.
        vela::dates::Dates::instance()->refresh();
        if (qmlEngine) {
            // Dates follow too: bindings that read Qt.uiLanguage (the
            // calendar's day and month names) are evaluated again.
            qmlEngine->setUiLanguage(QLocale().bcp47Name());
            qmlEngine->retranslate();
        }
        if (resultsModel) {
            resultsModel->retranslate(); // Settings' rows in the new language
        }
    };
    vela::language::install(QStringLiteral("vela-shell"), std::move(refreshTranslations));

    // "vela-shell --toggle-start": handy for shortcuts and scripts.
    const QStringList args = QGuiApplication::arguments();
    if (args.contains(QStringLiteral("--toggle-start"))) {
        return ShellController::sendToRunningInstance("toggle-start") ? 0 : 1;
    }
    if (ShellController::sendToRunningInstance("ping")) {
        qWarning("vela-shell: already running in this session");
        return 0;
    }

    if (!QGuiApplication::platformName().startsWith(QLatin1String("wayland"))) {
        qWarning("vela-shell: needs a Wayland session (current platform: %s)",
            qPrintable(QGuiApplication::platformName()));
        return 1;
    }

    QIcon::setFallbackThemeName(QStringLiteral("hicolor"));

    Config config;

    // Before the model, which keeps a pointer to it, so that it's destroyed
    // after (and writes what's left when the shell exits).
    AppUsage usage;
    const auto applyUsageConfig = [&config, &usage] {
        usage.setEnabled(config.rememberAppUsage());
        usage.setClearedAt(config.appUsageClearedAt());
    };
    applyUsageConfig();
    QObject::connect(&config, &Config::appUsageChanged, &usage, applyUsageConfig);

    // The apps already seen, for Start's "New" labels (§5.6); before the
    // model too, for the same reason.
    KnownApps knownApps;

    AppModel apps;
    appModel = &apps;
    apps.setUsage(&usage);
    apps.setKnownApps(&knownApps);
    apps.setHidden(config.startHidden());
    QObject::connect(
        &config, &Config::startHiddenChanged, &apps, [&apps, &config] { apps.setHidden(config.startHidden()); });
    apps.reload();
    SearchResults results(&apps); // Start's search (docs/start-menu.md §4.3)
    TouchscreenWatch touchscreen;
    QObject::connect(&touchscreen, &TouchscreenWatch::availableChanged, &results, &SearchResults::setHasTouchscreen);
    resultsModel = &results;

    ShellController shell;
    shell.setPreferredPrimaryOutput(config.primaryOutput());
    QObject::connect(&config, &Config::primaryOutputChanged, &shell,
        [&shell, &config] { shell.setPreferredPrimaryOutput(config.primaryOutput()); });
    Workspaces workspaces;
    QObject::connect(&shell, &ShellController::workspacesReceived, &workspaces, &Workspaces::update);
    workspaces.query();
    Accessibility accessibility;
    QObject::connect(&shell, &ShellController::accessibilityReceived, &accessibility, &Accessibility::update);
    accessibility.query();
    Network network;
    shell.listen();
    // Sleep and hibernation, locked first (docs/start-menu.md §7.1).
    SleepGuard power(QDBusConnection::systemBus(), [&shell] { shell.lock(); });

    ForeignToplevelManager windows;
    WindowIcons windowIcons;
    TaskbarModel tasks(&apps, &windows);
    // Start's search finds the open windows (docs/start-menu.md §4.5): from
    // the list the taskbar already has, never asking the compositor per key.
    // A window not identified yet goes by its address.
    const auto windowKey = [](const ForeignToplevel* window) {
        return window->identifier.isEmpty() ? QString::number(quintptr(window), 16) : window->identifier;
    };
    results.setWindowSource(
        [&windows, &apps, &workspaces, windowKey] {
            QList<SearchResults::Window> out;
            for (const ForeignToplevel* window : windows.windows()) {
                if (window->parentWindow) {
                    continue; // a dialog: its window is the one to find
                }
                const QString desktopId = apps.findDesktopId(window->appId);
                const int desktop = workspaces.workspaceOf(window->identifier);
                out.append({ windowKey(window), window->title,
                    desktopId.isEmpty() ? window->appId : apps.name(desktopId), apps.iconForAppId(window->appId),
                    desktop >= 0 && desktop != workspaces.current() ? workspaces.names().value(desktop) : QString() });
            }
            return out;
        },
        [&windows, windowKey](const QString& id) {
            for (ForeignToplevel* window : windows.windows()) {
                if (windowKey(window) == id) {
                    window->requestActivate(); // the compositor switches desktop if needed
                    return true;
                }
            }
            return false;
        });
    QObject::connect(&windows, &ForeignToplevelManager::windowsChanged, &results, [&windows, &results] {
        for (ForeignToplevel* window : windows.windows()) {
            QObject::connect(
                window, &ForeignToplevel::changed, &results, &SearchResults::windowsChanged, Qt::UniqueConnection);
        }
        results.windowsChanged();
    });
    QObject::connect(&workspaces, &Workspaces::changed, &results, &SearchResults::windowsChanged);
    // A window's app name and icon come from the catalogue.
    QObject::connect(&apps, &AppModel::catalogRevisionChanged, &results, &SearchResults::windowsChanged);
    LauncherEntry launcherEntry;
    WindowCapture capture;
    NotificationServer notifications;
    NotificationActivation notificationActivation;
    QObject::connect(
        &touchscreen, &TouchscreenWatch::touchDown, &notificationActivation, &NotificationActivation::touchDown);
    notifications.setActivator(
        [&notificationActivation](const QString& sender, QWindow* clicked, int contactId, auto done) {
            notificationActivation.prepare(sender, clicked, contactId, std::move(done));
        });
    notifications.registerService();
    NotificationStack popups(&notifications);
    TransferMonitor transfers;
    QObject::connect(&transfers, &TransferMonitor::completed, &notifications,
        [&notifications](const QString& title, const QString& error) {
            const QString summary = error.isEmpty()
                ? QCoreApplication::translate("Shell", "File transfer complete")
                : QCoreApplication::translate("Shell", "File transfer interrupted");
            notifications.Notify(QStringLiteral("Vela Files"), 0,
                QStringLiteral("system-file-manager"), summary,
                error.isEmpty() ? title : error, {}, {}, 6000);
        });
    // Sleep or hibernation refused by logind or polkit: said, with the reason.
    QObject::connect(
        &power, &SleepGuard::failed, &notifications, [&notifications](const QString& action, const QString& reason) {
            const QString summary = action == QLatin1String("hibernate")
                ? QCoreApplication::translate("Shell", "Couldn't hibernate")
                : QCoreApplication::translate("Shell", "Couldn't sleep");
            notifications.Notify(
                QStringLiteral("Vela"), 0, QStringLiteral("system-suspend"), summary, reason, {}, {}, 8000);
        });
    notifications.setDoNotDisturb(config.doNotDisturb());
    QObject::connect(&config, &Config::doNotDisturbChanged, &notifications, &NotificationServer::setDoNotDisturb);
    // Low and critical batteries, the PC's and the peripherals' (UPower,
    // docs/battery-notifications.md), as chosen in Settings.
    BatteryNotices batteries(&notifications);
    const auto batterySettings = [&] {
        batteries.configure({ config.batteryNotify(), config.batteryLowLevel(), config.deviceBatteryNotify() });
    };
    QObject::connect(&config, &Config::batteryChanged, &batteries, batterySettings);
    batterySettings();
    batteries.start();
    PowerController powerPolicy(&power, batteries.monitor(), QDBusConnection::systemBus());
    QObject::connect(&powerPolicy, &PowerController::failure, &notifications, [&notifications](const QString& reason) {
        notifications.Notify(QStringLiteral("Vela"), 0, QStringLiteral("system-suspend"),
            QCoreApplication::translate("Shell", "Couldn't sleep"), reason, {}, {}, 8000);
    });
    power.start();
    TrayModel tray;
    tray.start();
    SystemActions system;
    if (system.hasVelaSettings()) {
        results.setSettingsOpener([&system](const QString& page) { return system.openSettingsPage(page); });
    }
    // Use the QML caller's output; keyboard focus can change when a menu closes.
    QObject::connect(&shell, &ShellController::settingsRequested, &system, [&system] { system.trigger(QStringLiteral("settings")); });
    QObject::connect(&shell, &ShellController::filesRequested, &system, [&system] { system.trigger(QStringLiteral("files")); });
    JumpLists jumps(&apps);
    DesktopModel desktop(&apps);
    QObject::connect(&shell, &ShellController::desktopTransferUndoReceived,
        &desktop, &DesktopModel::recordExternalTransfer);
    QObject::connect(&shell, &ShellController::desktopTransferReadyReceived,
        &desktop, &DesktopModel::acknowledgeTransferStart);
    QObject::connect(&desktop, &DesktopModel::chooseAppRequested, &shell, &ShellController::openWithRequested);
    QObject::connect(&desktop, &DesktopModel::chooseAppOnScreenRequested, &shell, &ShellController::openWithOnScreenRequested);
    desktopModel = &desktop;
    // Settings > Background shows or hides the icons too.
    QObject::connect(&config, &Config::desktopIconsChanged, &desktop, &DesktopModel::setShowIcons);
    ServiceMenus serviceMenus;
    FileProperties properties;
    FileActions fileActions;
    Clipboard clipboard;
    // The calculator's answers (Start's search): through data control, or
    // as Start, which has the keyboard, when the compositor has none.
    results.setClipboard([&clipboard](const QString& text) {
        if (!clipboard.copyText(text)) {
            QGuiApplication::clipboard()->setText(text);
        }
        return true;
    });
    QObject::connect(&shell, &ShellController::clipboardClearRequested, &clipboard, &Clipboard::clear);
    // History turned on or off from Settings (vela-shell.conf).
    QObject::connect(&config, &Config::clipboardChanged, &clipboard,
        [&config, &clipboard] { clipboard.setEnabled(config.clipboardHistory()); });
    // Bluetooth (docs/bluetooth.md §9.2, §9.3): the shell is Vela's UI, and
    // draws the questions Settings doesn't.
    vela::bluetooth::Bluetooth bluetooth(true);
    // Settings says itself that the PC is still visible, while it is open.
    BluetoothPrompts bluetoothPrompts(&bluetooth, &notifications, [&windows] {
        for (const ForeignToplevel* window : windows.windows()) {
            if (window->appId == QLatin1String("vela-settings")) {
                return true;
            }
        }
        return false;
    });
    QObject::connect(&windows, &ForeignToplevelManager::windowsChanged,
        &bluetoothPrompts, &BluetoothPrompts::settingsWindowsChanged);
    // Updates (docs/updates.md §9.2): a new one, and "Sign out to finish".
    vela::updates::Updates updates;
    UpdateNotices updateNotices(
        &updates, &notifications, [&system] { system.trigger(QStringLiteral("updates-settings")); },
        [&shell] { shell.logout(); });
    // Vela recovered from an unexpected failure: a report, if the user wants
    // one (docs/post-crash-notification.md), once the session is unlocked.
    std::function<bool(const QStringList&)> openReport;
    if (system.hasReport()) {
        openReport = [&system](const QStringList& arguments) { return system.openReport(arguments); };
    }
    CrashNotices crashNotices(&notifications, CrashNotices::sessionRecord(), openReport, CrashNotices::sessionLog(),
        CrashNotices::currentBoot());
    QObject::connect(&system, &SystemActions::reportFailed, &crashNotices, &CrashNotices::reportFailed);
    QObject::connect(&power, &SleepGuard::unlockedChanged, &crashNotices,
        [&power, &crashNotices] { crashNotices.setUnlocked(power.unlocked()); });
    crashNotices.setUnlocked(power.unlocked());
    SystemStatus status(&bluetooth, batteries.monitor());
    Brightness brightness; // every output's, the compositor's (docs/brightness.md §9)
    // Who shares the screen (docs/screen-sharing.md §5): apps named as in Start.
    ScreenSharing sharing([&apps](const QStringList& candidates) {
        for (const QString& candidate : candidates) {
            const QString desktopId = apps.findDesktopId(candidate);
            if (!desktopId.isEmpty()) {
                const QVariantMap entry = apps.entry(desktopId);
                return ScreenSharing::App { desktopId, entry.value(QStringLiteral("name")).toString(),
                    entry.value(QStringLiteral("iconName")).toString() };
            }
        }
        return ScreenSharing::App {};
    });
    // The sound (docs/audio.md): apps named after their .desktop file.
    vela::audio::Audio audio;
    audio.setAppResolver(audioAppResolver(apps));
    audioModel = &audio;
    sharingModel = &sharing;
    audio.setBluetooth(&bluetooth); // headsets' batteries
    // The apps behind a portal share (docs/screen-sharing.md §5.2).
    QObject::connect(&audio, &vela::audio::Audio::changed, &sharing,
        [&audio, &sharing] { sharing.setPortalApps(audio.screenUsers()); });
    // Do not disturb by itself while the screen is shared, unless turned off
    // (docs/screen-sharing.md §7).
    auto silenceForSharing
        = [&] { notifications.setAutomaticDoNotDisturb(sharing.active() && config.silenceWhileSharing()); };
    QObject::connect(&sharing, &ScreenSharing::changed, &notifications, silenceForSharing);
    QObject::connect(&config, &Config::silenceWhileSharingChanged, &notifications, silenceForSharing);
    silenceForSharing();
    // The mix follows what plays, unless someone chose otherwise (§8.1).
    audio.applyDefaultSampleRate();
    SoundKeys sound(&audio);
    // The user's custom shortcuts, matched by the compositor.
    ShortcutRunner shortcuts(&apps);
    QObject::connect(&shell, &ShellController::shortcutRequested, &shortcuts, &ShortcutRunner::run);
    QObject::connect(&shell, &ShellController::volumeKeyPressed, &sound, &SoundKeys::press);
    MediaKeys media;
    QObject::connect(&shell, &ShellController::mediaKeyPressed, &media, &MediaKeys::press);

    // Window hosts outlive their QML pages, which the engine owns.
    FullPanelWindows previews(shell, layerTop, 0, keysExclusive, QStringLiteral("workspace previews"));
    FullPanelWindows overlays(shell, layerOverlay, -1, keysOnDemand, QStringLiteral("menu overlays"));
    QQmlApplicationEngine engine;
    qmlEngine = &engine;
    // Theme, Style (the shell's mode, accent, icons) and Effects (the blur):
    // Vela.Controls, like the apps.
    // First the wallpaper's tint and its source color (for a palette from
    // the wallpaper), which Style reads from their caches: written before it
    // exists, so on a first run, when the cache directory was not there to
    // watch, it starts from them.
    QColor tint = shell.wallpaperTint(config.wallpaper());
    shell.wallpaperColor(config.wallpaper());
    Appearance* style = vela::controls::install(engine, Appearance::Mode::Shell);
    // The initial catalogue scan precedes the QML engine.
    if (!apps.applicationIconPaths().isEmpty()) {
        style->setApplicationIconPaths(apps.applicationIconPaths());
    }
    QObject::connect(&apps, &AppModel::applicationIconPathsChanged, style, &Appearance::setApplicationIconPaths);
    style->watch();
    // The distribution's logo may be in the icon theme only: look again now
    // that it is set, and when it changes with the mode.
    config.refreshStartIcon();
    QObject::connect(style, &Appearance::changed, &config, &Config::refreshStartIcon);
    // The look the compositor draws with, computed here (docs/visual-coherence.md
    // §6.6): both modes and the accent (acrylic tint, title bars, the snap
    // preview), and the title bars' Mica colors in the apps' mode, with the
    // formula Vela's apps use for their content (mica.h).
    // A theme's accent and window background (themes/<name>.conf) win, as in
    // Theme.qml: the title bars match the apps' content. A see-through
    // background (Window Glass) keeps Mica on the title bars, as in Lowell137's
    // fork: an opaque bar over glass content.
    auto sendLook = [&config, style, &tint] {
        const QVariant themeAccent = vela::themes::themed(style->theme(), QStringLiteral("accent"), style->light());
        const QColor accent = themeAccent.typeId() == QMetaType::QColor ? themeAccent.value<QColor>() : style->accent();
        ShellController::sendToCompositor("theme " + config.shellTheme().toLatin1() + ' '
            + config.appTheme().toLatin1() + ' ' + accent.name().toLatin1());
        const bool appsLight = config.appTheme() == QLatin1String("light");
        const QVariant background = vela::themes::themed(style->theme(), QStringLiteral("background"), appsLight);
        const bool themed = background.typeId() == QMetaType::QColor && background.value<QColor>().alpha() == 255;
        // The expressive variant's windows are the palette's opaque surface
        // (Theme.qml's background): the title bars too, active or not, or
        // a Mica bar would sit over tonal content. The theme's own surface
        // role (surfaceBase) if it sets one, as Theme.qml.
        const bool expressive = !background.isValid()
            && vela::themes::themed(style->theme(), QStringLiteral("controls-variant"), appsLight).toString()
                == QLatin1String("expressive");
        QColor active = micaFromTint(tint, true, appsLight);
        QColor inactive = micaFromTint(tint, false, appsLight);
        if (themed) {
            active = inactive = background.value<QColor>();
        } else if (expressive) {
            const QVariant surfaceBase = vela::themes::themed(style->theme(), QStringLiteral("surfaceBase"), appsLight);
            active = inactive = surfaceBase.typeId() == QMetaType::QColor
                ? surfaceBase.value<QColor>()
                : style->tonalOf(style->schemeSource(appsLight), appsLight).value(QStringLiteral("surface")).value<QColor>();
        }
        ShellController::sendToCompositor("mica " + active.name().toLatin1() + ' ' + inactive.name().toLatin1());
        // The blur's look (the blur-* keys): the theme's for every acrylic
        // surface, then each panel's from the theme and its own style only, so
        // that choosing a taskbar style leaves the Start menu as it was. A
        // panel with a style of its own is glass from 4% alpha (a nearly clear
        // taskbar); without one it stays as Vela draws it.
        using vela::themes::Layer;
        ShellController::sendToCompositor(vela::themes::blurLook("*", style->themeFor(Layer::Theme)));
        static const std::pair<Layer, const char*> panels[] = {
            { Layer::Taskbar, "vela-taskbar" },
            { Layer::StartMenu, "vela-start-menu" },
            { Layer::Notifications, "vela-quick-settings" },
            { Layer::Notifications, "vela-notification-center" },
        };
        for (const auto& [layer, scope] : panels) {
            ShellController::sendToCompositor(
                vela::themes::blurLook(scope, style->themeFor(layer), style->styleChosen(layer)));
        }
    };
    sendLook();
    QObject::connect(&config, &Config::wallpaperChanged, &shell, [&] {
        tint = shell.wallpaperTint(config.wallpaper());
        shell.wallpaperColor(config.wallpaper());
        sendLook();
    });
    QObject::connect(&config, &Config::themeChanged, &shell, sendLook);
    QObject::connect(style, &Appearance::changed, &shell, sendLook);
    engine.addImageProvider(QStringLiteral("fileicon"), new IconProvider(32));
    engine.addImageProvider(QStringLiteral("windowicon"), new WindowIconProvider(&windowIcons));
    engine.rootContext()->setContextProperty(QStringLiteral("WindowIcons"), &windowIcons);
    engine.addImageProvider(QStringLiteral("wallpaper"), new WallpaperProvider);
    engine.addImageProvider(QStringLiteral("thumbnail"), new ThumbnailProvider(&capture));
    engine.addImageProvider(QStringLiteral("filethumb"), new FileThumbnailProvider);
    engine.addImageProvider(QStringLiteral("notification"), new NotificationImageProvider(&notifications));
    engine.addImageProvider(QStringLiteral("tray"), new TrayImageProvider(&tray));
    engine.addImageProvider(QStringLiteral("clipboard"), new ClipboardImageProvider(&clipboard));
    Snip snip(&engine, &capture, &clipboard, &notifications);
    engine.addImageProvider(QStringLiteral("snip"), new SnipImageProvider(&snip));
    QObject::connect(&shell, &ShellController::snipRequested, &snip, &Snip::start);
    engine.rootContext()->setContextProperty(QStringLiteral("Apps"), &apps);
    engine.rootContext()->setContextProperty(QStringLiteral("Results"), &results);
    engine.rootContext()->setContextProperty(QStringLiteral("Shell"), &shell);
    engine.rootContext()->setContextProperty(QStringLiteral("Power"), &power);
    engine.rootContext()->setContextProperty(QStringLiteral("Config"), &config);
    engine.rootContext()->setContextProperty(QStringLiteral("Desktops"), &workspaces);
    engine.rootContext()->setContextProperty(QStringLiteral("Tasks"), &tasks);
    engine.rootContext()->setContextProperty(QStringLiteral("Transfers"), &transfers);
    engine.rootContext()->setContextProperty(QStringLiteral("Capture"), &capture);
    engine.rootContext()->setContextProperty(QStringLiteral("Notifications"), &notifications);
    engine.rootContext()->setContextProperty(QStringLiteral("Popups"), &popups);
    engine.rootContext()->setContextProperty(QStringLiteral("Tray"), &tray);
    engine.rootContext()->setContextProperty(QStringLiteral("System"), &system);
    engine.rootContext()->setContextProperty(QStringLiteral("Jumps"), &jumps);
    engine.rootContext()->setContextProperty(QStringLiteral("Desktop"), &desktop);
    engine.rootContext()->setContextProperty(QStringLiteral("ServiceMenus"), &serviceMenus);
    engine.rootContext()->setContextProperty(QStringLiteral("Properties"), &properties);
    engine.rootContext()->setContextProperty(QStringLiteral("FileActions"), &fileActions);
    engine.rootContext()->setContextProperty(QStringLiteral("Clip"), &clipboard);
    engine.rootContext()->setContextProperty(QStringLiteral("Snip"), &snip);
    engine.rootContext()->setContextProperty(QStringLiteral("Status"), &status);
    qmlRegisterSingletonInstance("Vela.Bluetooth", 1, 0, "Bluetooth", &bluetooth);
    engine.rootContext()->setContextProperty(QStringLiteral("BluetoothPrompts"), &bluetoothPrompts);
    engine.rootContext()->setContextProperty(QStringLiteral("Brightness"), &brightness);
    engine.rootContext()->setContextProperty(QStringLiteral("Sharing"), &sharing);
    engine.rootContext()->setContextProperty(QStringLiteral("Audio"), &audio);
    engine.rootContext()->setContextProperty(QStringLiteral("Sound"), &sound);
    // The apps' level bars in the quick settings mixer (docs/audio.md §7.1).
    qmlRegisterType<vela::audio::LevelMeter>("Vela.Audio", 1, 0, "LevelMeter");
    engine.rootContext()->setContextProperty(QStringLiteral("Access"), &accessibility);
    engine.rootContext()->setContextProperty(QStringLiteral("Network"), &network);

    // Both cover the usable output, keeping the taskbar clickable.
    if (!previews.load(engine, "TaskView", QStringLiteral("vela-task-view"))
        || !previews.load(engine, "SnapAssist", QStringLiteral("vela-snap-assist"))) {
        qCritical("vela-shell: can't load workspace previews");
        return 1;
    }
    // The transparent click target covers the whole output, including the taskbar.
    if (!overlays.load(engine, "ContextMenu", QStringLiteral("vela-context-menu"))
        || !overlays.load(engine, "SnapLayouts", QStringLiteral("vela-snap-layouts"))) {
        qCritical("vela-shell: can't load menu overlays");
        return 1;
    }
    QQuickWindow* startMenu = nullptr;
    QQuickWindow* notificationPopups = nullptr;
    for (const Panel& panel : panels) {
        QQuickWindow* window = loadPanel(engine, panel);
        if (!window) {
            qCritical("vela-shell: can't load the QML interface (%s)", panel.qml);
            return 1;
        }
        placeForPosition(window, panel.qml, config.taskbarPosition());
        QObject::connect(&config, &Config::taskbarChanged, window,
            [window, qml = panel.qml, &config] { placeForPosition(window, qml, config.taskbarPosition()); });
        if (qstrcmp(panel.qml, "StartMenu") == 0) {
            startMenu = window;
        } else if (qstrcmp(panel.qml, "NotificationPopups") == 0) {
            notificationPopups = window;
        }
        if (window == notificationPopups || qstrcmp(panel.qml, "NotificationCenter") == 0) {
            notificationActivation.watch(window, window == notificationPopups);
        }
    }
    placeStartMenu(startMenu, config.taskbarAlignment(), config.taskbarPosition(), style->theme(), style->light());
    const auto replaceStartMenu = [&config, startMenu, style] {
        placeStartMenu(startMenu, config.taskbarAlignment(), config.taskbarPosition(), style->theme(), style->light());
    };
    QObject::connect(&config, &Config::taskbarChanged, startMenu, replaceStartMenu);
    QObject::connect(style, &Appearance::changed, startMenu, replaceStartMenu);
    // Wallpapers on every output; the taskbar too, like in Windows (or only on
    // the main one, if the user wants that).
    ScreenWindows wallpapers(&engine, "Wallpaper", setupWallpaper);
    ScreenWindows taskbars(&engine, "Taskbar", [&](QQuickWindow* window, QScreen* screen) {
        setupTaskbar(window, screen, &config);
        window->setProperty("taskModel",
            QVariant::fromValue(static_cast<QObject*>(
                new TaskbarModel(&tasks, &config, &workspaces, &launcherEntry, screen->name(), window))));
    });
    wallpapers.setPreferredPrimary(config.primaryOutput());
    taskbars.setPreferredPrimary(config.primaryOutput());
    QObject::connect(&config, &Config::primaryOutputChanged, &wallpapers,
        [&] { wallpapers.setPreferredPrimary(config.primaryOutput()); });
    QObject::connect(&config, &Config::primaryOutputChanged, &taskbars,
        [&] { taskbars.setPreferredPrimary(config.primaryOutput()); });
    taskbars.setPrimaryOnly(!config.taskbarAllScreens());
    QObject::connect(&config, &Config::taskbarChanged, &taskbars,
        [&config, &taskbars] { taskbars.setPrimaryOnly(!config.taskbarAllScreens()); });
    if (!wallpapers.start() || !taskbars.start()) {
        return 1;
    }

    // An existing layer-shell surface cannot change wl_output while mapped.
    // Recreate only the surface; keep notification models and timers intact.
    QPointer<QScreen> notificationScreen;
    const auto refreshNotifications = [&config, &popups, notificationPopups, &notificationScreen] {
        QScreen* target = vela::primaryOutputScreen(config.primaryOutput());
        if (!target) {
            notificationPopups->hide();
            return;
        }
        if (notificationScreen != target) {
            notificationPopups->hide();
            notificationPopups->destroy();
            notificationPopups->setScreen(target);
            LayerWindow::get(notificationPopups)->setScreen(target);
            notificationScreen = target;
        }
        if (popups.count() > 0)
            notificationPopups->show();
        else
            notificationPopups->hide();
    };
    QObject::connect(&popups, &NotificationStack::countChanged, notificationPopups, refreshNotifications);
    QObject::connect(&config, &Config::primaryOutputChanged, notificationPopups, refreshNotifications);
    const auto resyncNotifications = [notificationPopups, refreshNotifications] {
        QTimer::singleShot(0, notificationPopups, refreshNotifications);
    };
    QObject::connect(&app, &QGuiApplication::screenAdded, notificationPopups, resyncNotifications);
    QObject::connect(&app, &QGuiApplication::screenRemoved, notificationPopups, resyncNotifications);
    QObject::connect(&app, &QGuiApplication::primaryScreenChanged, notificationPopups, resyncNotifications);
    refreshNotifications();

#ifdef __GLIBC__
    // The QML and renderer workers have finished startup once each initial
    // desktop surface has submitted its first frame. Trim on the GUI thread.
    int pendingFrames = 0;
    QObject startupFrames;
    for (QWindow* surface : QGuiApplication::allWindows()) {
        auto* window = qobject_cast<QQuickWindow*>(surface);
        if (!window || !window->isVisible()) continue;
        ++pendingFrames;
        QObject::connect(
            window, &QQuickWindow::frameSwapped, &startupFrames,
            [&pendingFrames] {
                if (--pendingFrames == 0) malloc_trim(0);
            },
            Qt::ConnectionType(Qt::QueuedConnection | Qt::SingleShotConnection));
    }
#endif
    return app.exec();
}
