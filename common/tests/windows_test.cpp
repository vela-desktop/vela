// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "backgroundeffects.h"
#include "controls.h"
#include "language.h"
#include "renderingpolicy.h"

#include <QFileSystemWatcher>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QSaveFile>
#include <QShortcut>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTranslator>
#include <QtQml/QQmlExtensionPlugin>
#include <unistd.h>

Q_IMPORT_QML_PLUGIN(Vela_ControlsPlugin)

using vela::controls::Application;

namespace {

bool writeFile(const QString& path, const QByteArray& data)
{
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}

bool configure(const QByteArray& language)
{
    return writeFile(vela::language::configPath(), "theme=two-windows\nlanguage=" + language + "\n");
}

// Count each translation lookup. A duplicated signal connection could
// otherwise go undetected when both evaluations yield the same text.
class Probe final : public QTranslator {
public:
    bool isEmpty() const override { return false; }
    QString translate(const char* context, const char* text, const char*, int) const override
    {
        if (QByteArrayView(context) == "WindowTest" && QByteArrayView(text) == "Title") {
            ++calls;
            return QLocale().language() == QLocale::Italian ? QStringLiteral("Titolo") : QStringLiteral("Title");
        }
        return {};
    }
    mutable int calls = 0;
};

// frameSwapped may come from the render thread. Read the result on the
// test thread and discard any queued delivery when this showing ends.
class Presentation final : public QObject {
public:
    explicit Presentation(QQuickWindow* window)
    {
        connect(window, &QQuickWindow::frameSwapped, this, [this] { swapped = true; }, Qt::QueuedConnection);
    }

    bool swapped = false;
};

QQuickWindow* createWindow(QQmlApplicationEngine& engine)
{
    auto& ui = Application::start(QStringLiteral("vela-window-test"));
    engine.setInitialProperties({ { QStringLiteral("width"), 360 }, { QStringLiteral("height"), 260 },
        { QStringLiteral("allowGlass"), true } });
    return ui.loadWindow(engine, QStringLiteral("Vela.Controls"), QStringLiteral("AppWindow"));
}

} // namespace

class WindowTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        const QString dir = QFileInfo(vela::language::configPath()).absolutePath();
        QVERIFY(QDir().mkpath(dir + QStringLiteral("/themes")));
        QVERIFY(
            writeFile(dir + QStringLiteral("/themes/two-windows.conf"), "schema-version=1\nbackground=#99334455\n"));
        QVERIFY(configure("en"));
    }

    void engines()
    {
        auto& ui = Application::start(QStringLiteral("vela-window-test"));
        QSignalSpy changes(&ui, &Application::languageChanged);
        Probe probe;
        QVERIFY(QCoreApplication::installTranslator(&probe));
        for (int generation = 0; generation < 2; ++generation) {
            if (generation) {
                // Both windows and the engine are gone. Only the process
                // watcher can see this change.
                probe.calls = 0;
                changes.clear();
                QVERIFY(configure("en"));
                QTRY_COMPARE(changes.size(), 1);
                QCOMPARE(probe.calls, 0);
            }
            QQmlApplicationEngine engine;
            auto* style = ui.attach(engine);
            auto* icon = engine.imageProvider(QStringLiteral("icon"));
            auto* fileIcon = engine.imageProvider(QStringLiteral("fileicon"));
            QVERIFY(icon);
            QVERIFY(fileIcon);
            QCOMPARE(ui.attach(engine), style);
            QCOMPARE(engine.imageProvider(QStringLiteral("icon")), icon);
            QCOMPARE(engine.imageProvider(QStringLiteral("fileicon")), fileIcon);
            QCOMPARE(qApp->findChildren<QFileSystemWatcher*>(QString(), Qt::FindDirectChildrenOnly).size(), 1);
            QCOMPARE(QLocale().language(), QLocale::English);
            for (int i = 0; i < 2; ++i) {
                engine.loadData(R"(
                    import Vela.Controls
                    AppWindow {
                        allowGlass: true
                        title: qsTranslate("WindowTest", "Title")
                    }
                )");
                auto* win = qobject_cast<QQuickWindow*>(engine.rootObjects().value(i));
                QVERIFY(win);
                QCOMPARE(win->title(), QStringLiteral("Title"));
                QCOMPARE(win->color().alpha(), 255);
                QVERIFY(win->property("wantsBlur").toBool());
                QVERIFY(!vela::controls::effects()->forWindow(win)->ready());
            }
            probe.calls = 0;
            changes.clear();
            QVERIFY(configure("it"));
            QTRY_COMPARE(changes.size(), 1);
            QCOMPARE(probe.calls, 2);
            const auto roots = engine.rootObjects();
            for (QObject* root : roots) {
                QCOMPARE(root->property("title").toString(), QStringLiteral("Titolo"));
            }
        }
    }

    void badRoot()
    {
        QQmlApplicationEngine engine;
        auto& ui = Application::start(QStringLiteral("vela-window-test"));
        QVERIFY(createWindow(engine));
        QVERIFY(!ui.loadWindow(engine, QStringLiteral("Vela.Controls"), QStringLiteral("NoSuchType")));
        QCOMPARE(engine.rootObjects().size(), 1);
    }

    // Driven by Recovery on both sides of a supervised Wayland restart.
    void clientRestore()
    {
        QQmlApplicationEngine engine;
        auto* window = createWindow(engine);
        QVERIFY(window);
        const auto toggle = [window](QWindow::Visibility mode) {
            window->setVisibility(window->visibility() == mode ? QWindow::Windowed : mode);
        };
        QShortcut maximize(QKeySequence(Qt::Key_F10), window, [toggle] { toggle(QWindow::Maximized); });
        QShortcut fullscreen(QKeySequence(Qt::Key_F11), window, [toggle] { toggle(QWindow::FullScreen); });
        // The functional harness owns the timeout and closes the last
        // window. A nested signal wait misses lastWindowClosed in Qt.
        qGuiApp->setQuitOnLastWindowClosed(true);
        window->show();
        const int result = QGuiApplication::exec();
        qGuiApp->setQuitOnLastWindowClosed(false);
        QCOMPARE(result, 0);
    }

    void capabilities()
    {
        const int fd = qEnvironmentVariableIntValue("VELA_TEST_SURFACE_COMMANDS");
        QVERIFY(fd >= 3);
        QQmlApplicationEngine engine;
        auto* window = createWindow(engine);
        QVERIFY(window);
        auto* effects = vela::controls::effects();
        auto* entry = effects->forWindow(window);
        auto* watch = SurfaceWatch::get(window);
        QSignalSpy lost(watch, &SurfaceWatch::lost);
        Presentation frame(window);
        QTRY_VERIFY(effects->blurAvailable());
        QCOMPARE(write(fd, "d", 1), 1); // delay discovery past first presentation
        QTRY_VERIFY(!effects->blurAvailable());
        window->show();
        QTRY_VERIFY(frame.swapped);
        QVERIFY(!entry->ready() && !watch->surface());
        QCOMPARE(window->color().alpha(), 255);

        QCOMPARE(write(fd, "D", 1), 1);
        QTRY_VERIFY(entry->ready());
        QTRY_COMPARE(window->color().alpha(), 153);
        auto* surface = watch->surface();
        QVERIFY(surface);
        for (const char disable : { 'b', 'm' }) {
            // Either revoke just blur, or withdraw its manager altogether.
            // Neither invalidates the association used for other protocols.
            QCOMPARE(write(fd, &disable, 1), 1);
            QTRY_VERIFY(!entry->ready());
            QVERIFY(!effects->blurAvailable());
            QCOMPARE(window->color().alpha(), 255);
            QCOMPARE(watch->surface(), surface);
            window->resize(window->width() + 16, window->height() + 9);
            const char enable = disable == 'b' ? 'B' : 'M';
            QCOMPARE(write(fd, &enable, 1), 1);
            QTRY_VERIFY(entry->ready());
            QTRY_COMPARE(window->color().alpha(), 153);
            QCOMPARE(watch->surface(), surface);
            QVERIFY(lost.isEmpty());
        }
        QCOMPARE(write(fd, "d", 1), 1);
        QTRY_COMPARE(lost.size(), 1);
        QVERIFY(!entry->ready() && !watch->surface());
        QCOMPARE(window->color().alpha(), 255);
        QCOMPARE(write(fd, "D", 1), 1);
        QTRY_VERIFY(entry->ready());
        QCOMPARE(watch->surface(), surface);
        window->hide();
        QCOMPARE(lost.size(), 2);
    }

    void transientSurface()
    {
        // Qt Quick dialogs and shell panels can create a second window
        // outside Application::loadWindow. Its platform surface has the
        // same Vulkan lifetime, even without a registered toolkit root.
        QQuickWindow parent;
        parent.resize(440, 320);
        Presentation first(&parent);
        parent.show();
        QTRY_VERIFY(parent.isExposed() && first.swapped);
        QQuickWindow dialog;
        dialog.setTransientParent(&parent);
        dialog.resize(260, 140);
        for (int i = 0; i < 3; ++i) {
            Presentation frame(&dialog);
            dialog.show();
            QTRY_VERIFY(dialog.isExposed() && frame.swapped);
            QCOMPARE(dialog.surfaceType(), QSurface::VulkanSurface);
            if (i == 0) {
                dialog.hide();
            } else {
                if (i == 1) {
                    // A veto must leave this surface alive until a later
                    // accepted close retires the swapchain.
                    class Veto final : public QObject {
                        bool eventFilter(QObject*, QEvent* event) override
                        {
                            if (event->type() != QEvent::Close) {
                                return false;
                            }
                            event->ignore();
                            return true;
                        }
                    } veto;
                    dialog.installEventFilter(&veto);
                    QVERIFY(!dialog.close());
                    QVERIFY(dialog.isExposed());
                    Presentation again(&dialog);
                    dialog.update();
                    QTRY_VERIFY(again.swapped);
                    dialog.removeEventFilter(&veto);
                }
                QVERIFY(dialog.close());
            }
        }
        QVERIFY(parent.close());
    }

    void discovery()
    {
        // This case runs under Vela through test_apps. Other cases only
        // need the isolated offscreen process and never show a window.
        QVERIFY(QGuiApplication::platformName() == QLatin1String("wayland"));
        QQmlApplicationEngine engine;
        auto* a = createWindow(engine);
        auto* b = createWindow(engine);
        QVERIFY(a && b);
        auto* effects = vela::controls::effects();
        auto* first = effects->forWindow(a);
        auto* second = effects->forWindow(b);
        QVERIFY(first != second);
        QVERIFY(!first->ready() && !second->ready());
        a->show();
        QTRY_VERIFY(first->ready());
        QTRY_COMPARE(a->color().alpha(), 153);
        auto* wa = SurfaceWatch::get(a);
        auto* wb = SurfaceWatch::get(b);
        QVERIFY(wa->surface());
        QShowEvent start;
        QHideEvent end;
        wa->refresh(); // an old reply is in flight when B wants the same key
        QCoreApplication::sendEvent(b, &start);
        QVERIFY(!first->ready() && !second->ready());
        QVERIFY(!wa->surface() && !wb->surface());
        QCOMPARE(a->color().alpha(), 255);
        a->resize(413, 267);
        // Ambiguity suspends discovery, but B must still release its
        // original role on hide. Only the hidden window can switch roles.
        effects->registerWindow(b, QStringLiteral("test-panel"));
        QCoreApplication::sendEvent(b, &end);
        QTRY_VERIFY(first->ready());
        QVERIFY(!second->ready());
        effects->registerWindow(b, QStringLiteral("test-panel"));
        QCoreApplication::sendEvent(b, &start);
        QVERIFY(first->ready() && !second->ready());
        QCoreApplication::sendEvent(b, &end);
        effects->registerWindow(b);
        b->show();
        QTRY_VERIFY(b->isExposed());
        QVERIFY(!first->ready() && !second->ready());
        QCOMPARE(a->color().alpha(), 255);
        QCOMPARE(b->color().alpha(), 255);
        // Recreate a role on the same native surface without yielding in
        // between. A late commit after the null buffer makes this a protocol
        // error. Check that the re-shown window still renders each time.
        for (int i = 0; i < 5; ++i) {
            b->hide();
            QVERIFY(!second->ready());
            b->resize(362 + i, 261 + i);
            Presentation frame(b);
            b->show();
            QTRY_VERIFY(b->isExposed() && frame.swapped);
            QVERIFY(!first->ready() && !second->ready());
        }
        // Clear A while ambiguous. Recovery must replay the clear.
        QVERIFY(a->setProperty("allowGlass", false));
        b->hide();
        QTRY_VERIFY(first->ready());
        QCOMPARE(a->color().alpha(), 255);
        QVERIFY(a->setProperty("allowGlass", true));
        QTRY_COMPARE(a->color().alpha(), 153);
        b->show();
        QTRY_VERIFY(b->isExposed());
        a->hide();
        QTRY_VERIFY(second->ready());
        QVERIFY(!first->ready() && !wa->surface());
        QTRY_COMPARE(b->color().alpha(), 153);
        b->hide();
        QVERIFY(!second->ready() && !wb->surface());
    }
};

int main(int argc, char** argv)
{
    QTemporaryDir root;
    if (!root.isValid()) {
        return 1;
    }
    qputenv("XDG_CONFIG_HOME", root.path().toUtf8());
    vela::rendering::configureApplication();
    QGuiApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    vela::rendering::selectVulkan();
    WindowTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "windows_test.moc"
