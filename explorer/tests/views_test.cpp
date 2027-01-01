// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// File Explorer's views under Qt Quick Test (tst_*.qml next to this one), on
// a real FolderModel over a folder of files made here: a recycled row or cell
// takes its new file's state at once (docs/visual-coherence.md §6.8). A
// private vela.conf sets the durations three times Vela's, so a fade still
// running would be caught.

#include "renderingpolicy.h"
#include "quicktest.h"
#include "controls.h"
#include "foldermodel.h"
#include "permanentremoval.h"
#include "iconprovider.h"

#include <QAccessible>
#include <QCoreApplication>
#include <QQuickWindow>
#include <QTest>
#include <QSaveFile>
#include <QDir>
#include <QEvent>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QQuickItem>
#include <QVariantList>
#include <QStandardItemModel>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QPainter>
#include <QPdfWriter>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QTemporaryDir>
#include <QtQml/qqmlextensionplugin.h>
#include <QtQuickTest/quicktest.h>

#include <memory>

Q_IMPORT_QML_PLUGIN(Vela_ControlsPlugin)

namespace {
QString folder;
QString image; // for the quick preview
QString pdf; // three pages, empty without QtPdf
}

class TestTransferOps : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool canPaste READ canPaste CONSTANT)
    Q_PROPERTY(QObject* trashSelection MEMBER m_trashSelection CONSTANT)
    Q_PROPERTY(QString clipboardToken MEMBER m_clipboardToken NOTIFY clipboardChanged)
    Q_PROPERTY(bool launchOK MEMBER m_launchOK)
    Q_PROPERTY(QString undoToken MEMBER m_undoToken NOTIFY undoChanged)
    Q_PROPERTY(QString undoText READ undoText CONSTANT)
    Q_PROPERTY(int activeJobCount READ activeJobCount CONSTANT)
    Q_PROPERTY(QVariantList jobs READ jobs WRITE setJobs NOTIFY jobsChanged)
    Q_PROPERTY(QAbstractItemModel* jobModel READ jobModel CONSTANT)
    Q_PROPERTY(int lastCancelled READ lastCancelled NOTIFY cancelledChanged)
    Q_PROPERTY(int previewRequests READ previewRequests NOTIFY previewRequestsChanged)
public:
    QMimeData m_drag;
    int m_lastDropAction = -1;
    int m_modifierAction = 0;
    bool m_acceptDrop = true;
    QObject* m_trashSelection = new vela::files::removal::TrashSelection(this);
    TestTransferOps()
    {
        m_model.setItemRoleNames({ { Qt::UserRole + 1, QByteArrayLiteral("modelData") } });
    }
    QVariantList jobs() const { return m_jobs; }
    QAbstractItemModel* jobModel() { return &m_model; }
    void setJobs(const QVariantList& jobs)
    {
        m_jobs = jobs;
        m_model.clear();
        m_model.setItemRoleNames({ { Qt::UserRole + 1, QByteArrayLiteral("modelData") } });
        // Mirror production ordering: newest active first, then old results.
        for (qsizetype i = jobs.size(); i > 0; --i) {
            const QVariant& job = jobs[i - 1];
            if (job.toMap().value(QStringLiteral("finished")).toBool()) {
                continue;
            }
            auto* item = new QStandardItem;
            item->setData(job.toMap(), Qt::UserRole + 1);
            m_model.appendRow(item);
        }
        for (const QVariant& job : jobs) {
            if (!job.toMap().value(QStringLiteral("finished")).toBool()) {
                continue;
            }
            auto* item = new QStandardItem;
            item->setData(job.toMap(), Qt::UserRole + 1);
            m_model.appendRow(item);
        }
        emit jobsChanged();
    }
    Q_INVOKABLE void updateJob(int id, int done, int total)
    {
        for (int row = 0; row < m_model.rowCount(); ++row) {
            QStandardItem* item = m_model.item(row);
            QVariantMap data = item->data(Qt::UserRole + 1).toMap();
            if (data.value(QStringLiteral("id")).toInt() != id) {
                continue;
            }
            data[QStringLiteral("done")] = done;
            data[QStringLiteral("total")] = total;
            item->setData(data, Qt::UserRole + 1);
            return;
        }
    }
    // What a file's menu asks (TabPage.qml), and what it ran.
    bool canPaste() const { return true; }
    int activeJobCount() const { return 0; }
    Q_INVOKABLE bool enterFiles(QQuickItem* target, int x, int y, int actions = Qt::CopyAction)
    {
        m_drag.setUrls({ QUrl::fromLocalFile(folder + QStringLiteral("/file-001.txt")) });
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
        const QPointF pos = target->mapToScene(QPointF(x, y));
#else
        const QPoint pos = target->mapToScene(QPointF(x, y)).toPoint();
#endif
        QDragEnterEvent event(pos, Qt::DropActions::fromInt(actions), &m_drag, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(target->window(), &event);
        return event.isAccepted();
    }

    Q_INVOKABLE bool dropFiles(
        QQuickItem* target, int x, int y, int actions = Qt::CopyAction, int modifierAction = 0, bool accept = true)
    {
        const QPointF pos = target->mapToScene(QPointF(x, y));
        m_modifierAction = modifierAction;
        m_acceptDrop = accept;
        QDropEvent event(pos, Qt::DropActions::fromInt(actions), &m_drag, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(target->window(), &event);
        return event.isAccepted();
    }

    Q_INVOKABLE int dropActionFromModifiers() const { return m_modifierAction; }
    Q_INVOKABLE int lastDropAction() const { return m_lastDropAction; }
    Q_INVOKABLE bool drop(
        const QStringList& paths, const QString&, int action, const QString& = {}, const QString& = {})
    {
        m_lastDropAction = action;
        emit asked(QStringLiteral("drop"), paths);
        return m_acceptDrop;
    }

    Q_INVOKABLE QVariantMap rename(const QString& path, const QString& name, const QString& key)
    {
        emit asked(QStringLiteral("rename"), { path, name, key });
        return { { QStringLiteral("error"), QStringLiteral("Try another name") }, { QStringLiteral("retry"), true } };
    }

    Q_INVOKABLE void resolveConflict(const QString& answer)
    {
        emit resolved(answer);
        if (answer == QLatin1String("replace")) {
            emit conflict(1, QStringLiteral("second.txt"), folder);
        }
    }

    // A real key sequence without the event-loop waits in QtTest.keyClick.
    // The conflict dialog must still be closing when the last shortcut hits.
    Q_INVOKABLE void shortcut(QQuickWindow* window, int key, int modifiers)
    {
        for (auto type : { QEvent::KeyPress, QEvent::KeyRelease }) {
            QKeyEvent event(type, key, Qt::KeyboardModifiers(modifiers));
            QCoreApplication::sendEvent(window, &event);
        }
    }

    Q_INVOKABLE void repeatEnter(QQuickWindow* window)
    {
        QKeyEvent repeat(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, {}, true);
        QCoreApplication::sendEvent(window, &repeat);
    }

    Q_INVOKABLE bool press(QObject* item)
    {
        QAccessible::setActive(true);
        auto* interface = QAccessible::queryAccessibleInterface(item);
        auto* action = interface ? interface->actionInterface() : nullptr;
        if (!action || !action->actionNames().contains(QAccessibleActionInterface::pressAction())) {
            return false;
        }
        action->doAction(QAccessibleActionInterface::pressAction());
        return true;
    }

    QString undoText() const { return QStringLiteral("Copy"); }
    Q_INVOKABLE QVariantList templates() const { return {}; }
    Q_INVOKABLE QString disposableDirectory(bool remove) const
    {
        const QString path = QFileInfo(folder).absolutePath() + QStringLiteral("/disposable");
        return (remove ? QDir().rmdir(path) : QDir().mkpath(path)) ? path : QString();
    }
    Q_INVOKABLE void createFolder(const QString& path, const QString& request, const QString& = {})
    {
        emit asked(QStringLiteral("folder"), { path, request });
    }
    Q_INVOKABLE void createFile(const QString& path, const QString&, const QString& request, const QString& = {})
    {
        emit asked(QStringLiteral("file"), { path, request });
    }
    Q_INVOKABLE void newShortcut(const QString& path, const QString& key)
    {
        emit asked(QStringLiteral("shortcut"), { path, key });
    }
    Q_INVOKABLE void pasteLinks(const QString& path, const QString& request, const QString& = {})
    {
        emit asked(QStringLiteral("links"), { path, request });
    }
    Q_INVOKABLE void paste(const QString& path, const QString& request, const QString& = {})
    {
        emit asked(QStringLiteral("paste"), { path, request });
    }
    Q_INVOKABLE void undo() { emit asked(QStringLiteral("undo"), { m_undoToken }); }
    Q_INVOKABLE bool undoOffered(const QString& token)
    {
        if (token != m_undoToken) {
            return false;
        }
        undo();
        return true;
    }

    Q_INVOKABLE bool newWindow(const QString& path)
    {
        emit asked(QStringLiteral("window"), { path });
        return m_launchOK;
    }
    Q_INVOKABLE void chooseApp(const QString& path) { emit asked(QStringLiteral("choose"), { path }); }
    Q_INVOKABLE QVariantList appsFor(const QString&) const { return {}; }
    Q_INVOKABLE bool isLink(const QString&) const { return false; }
    Q_INVOKABLE bool isArchive(const QString&) const { return false; }
    Q_INVOKABLE void copy(const QStringList& paths) { emit asked(QStringLiteral("copy"), paths); }
    Q_INVOKABLE void open(const QStringList& paths) { emit asked(QStringLiteral("open"), paths); }
    Q_INVOKABLE void arrive(const QString& path, bool rename, const QString& request)
    {
        emit created(path, rename, request, vela::files::removal::entryKey(path));
    }
    // A second interleaved set forces one model reset while a name is
    // being edited. The directory belongs to this test service only.
    Q_INVOKABLE QString renameBatch(bool second)
    {
        if (!second) {
            m_batch = std::make_unique<QTemporaryDir>();
        }
        if (!m_batch || !m_batch->isValid()) {
            return {};
        }
        for (int i = second ? 1 : 0; i < 140; i += 2) {
            QFile file(m_batch->filePath(QStringLiteral("f%1.txt").arg(i, 3, 10, QLatin1Char('0'))));
            if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
                return {};
            }
        }
        return m_batch->path();
    }

    Q_INVOKABLE bool insertBeforeRename()
    {
        if (!m_batch || !m_batch->isValid()) {
            return false;
        }
        QFile file(m_batch->filePath(QStringLiteral("a.txt")));
        return file.open(QIODevice::WriteOnly | QIODevice::NewOnly);
    }

    Q_INVOKABLE bool replaceFixture()
    {
        QSaveFile replacement(folder + QStringLiteral("/file-007.txt"));
        return replacement.open(QIODevice::WriteOnly) && replacement.commit();
    }
    Q_INVOKABLE QVariantList deletionResults(int) const
    {
        const auto recovery = folder + QStringLiteral("/../disposable");
        return { QVariantMap { { QStringLiteral("status"), QStringLiteral("deleted") },
                     { QStringLiteral("path"), QStringLiteral("<b>plain text</b>") } },
            QVariantMap { { QStringLiteral("status"), QStringLiteral("kept") },
                { QStringLiteral("path"), QStringLiteral("second") }, { QStringLiteral("recovery"), recovery } } };
    }
    Q_INVOKABLE void trash(const QStringList& paths, const QVariant& snapshot)
    {
        using namespace vela::files::removal;
        const auto targets = commandTargets(paths, snapshot, false);
        for (const auto& target : targets) {
            if (BinBatch().current(target)) {
                emit asked(QStringLiteral("trash"), { target.path });
            }
        }
    }
    Q_INVOKABLE void deletePermanently(const QVariant& value)
    {
        const auto plan = value.value<vela::files::removal::Plan>();
        QStringList paths;
        std::atomic_bool stop { false };
        const auto confirmed = vela::files::removal::confirm(plan, stop);
        for (const auto& entry : confirmed.accepted) {
            paths.append(entry.target.path);
        }
        if (!paths.isEmpty()) {
            emit asked(QStringLiteral("delete"), paths);
        }
    }
    int lastCancelled() const { return m_lastCancelled; }
    int previewRequests() const { return m_previewRequests; }
    Q_INVOKABLE void resetPreviewRequests()
    {
        m_previewRequests = 0;
        emit previewRequestsChanged();
    }
    Q_INVOKABLE void cancelJob(int id) { m_lastCancelled = id; emit cancelledChanged(); }
    // The quick preview's answer, at once: a PDF or else an image.
    Q_INVOKABLE void peek(const QString& path)
    {
        const bool isPdf = path.endsWith(QLatin1String(".pdf"));
        emit peekReady(path, QVariantMap { { QStringLiteral("kind"), isPdf ? QStringLiteral("pdf") : QStringLiteral("image") },
                                 { QStringLiteral("name"), QFileInfo(path).fileName() } });
    }
    Q_INVOKABLE void loadPreview(const QString& path, const QString& mode)
    {
        ++m_previewRequests;
        emit previewRequestsChanged();
        emit previewReady(path, mode,
            QVariantMap {
                { QStringLiteral("name"), QFileInfo(path).fileName() },
                { QStringLiteral("isDir"), false },
                { QStringLiteral("type"), QStringLiteral("Plain text document") },
                { QStringLiteral("icon"), QStringLiteral("text-plain") },
                { QStringLiteral("location"), QFileInfo(path).absolutePath() },
                { QStringLiteral("text"), QStringLiteral("preview content") },
                { QStringLiteral("isImage"), false },
            });
    }
    // The address bar's: a typed path that exists (absolute here), and a
    // folder's subfolders.
    Q_INVOKABLE QString formatSize(double bytes) const { return ::formatSize(qint64(bytes)); }
    Q_INVOKABLE QString resolve(const QString& text, const QString&) const
    {
        return text.startsWith(u'/') ? text : QString();
    }
    Q_INVOKABLE QStringList subfolders(const QString&, bool) const { return { QStringLiteral("a"), QStringLiteral("b") }; }
    Q_INVOKABLE void dismissJob(int id)
    {
        for (qsizetype i = 0; i < m_jobs.size(); ++i) {
            if (m_jobs[i].toMap().value(QStringLiteral("id")).toInt() == id) {
                m_jobs.removeAt(i);
                for (int row = 0; row < m_model.rowCount(); ++row) {
                    if (m_model.item(row)->data(Qt::UserRole + 1).toMap()
                        .value(QStringLiteral("id")).toInt() == id) {
                        m_model.removeRow(row);
                        break;
                    }
                }
                emit jobsChanged();
                break;
            }
        }
    }
signals:
    void conflict(int count, const QString& firstName, const QString& directory);
    void resolved(const QString& answer);
    void undoChanged();
    void failed(const QString& message);
    void interruptedDeletions(const QStringList& folders);
    void asked(const QString& operation, const QStringList& paths);
    void clipboardChanged();
    void created(const QString& path, bool rename, const QString& request, const QString& entryKey);
    void jobsChanged();
    void cancelledChanged();
    void previewRequestsChanged();
    void peekReady(const QString& path, const QVariantMap& result);
    void previewReady(const QString& path, const QString& mode, const QVariantMap& result);

private:
    std::unique_ptr<QTemporaryDir> m_batch;
    QVariantList m_jobs;
    QStandardItemModel m_model;
    bool m_launchOK = true;
    QString m_undoToken;
    QString m_clipboardToken = QStringLiteral("initial");
    int m_lastCancelled = -1;
    int m_previewRequests = 0;
};

// No app adds entries to a file's menu.
class TestServiceMenus : public QObject {
    Q_OBJECT
public:
    Q_INVOKABLE QVariantList actionsFor(const QStringList&) const { return {}; }
};

class Setup : public QObject {
    Q_OBJECT

public slots:
    void qmlEngineAvailable(QQmlEngine* engine)
    {
        QCoreApplication::setOrganizationName(QStringLiteral("VelaTest"));
        vela::controls::install(*engine, Appearance::Mode::Apps);
        engine->addImageProvider(QStringLiteral("fileicon"), new IconProvider(32));
        engine->addImageProvider(QStringLiteral("filethumb"), new IconProvider(32));
        engine->rootContext()->setContextProperty(QStringLiteral("StartLocation"), folder);
        engine->rootContext()->setContextProperty(QStringLiteral("StartSelection"), QString());
        engine->rootContext()->setContextProperty(QStringLiteral("TestFolder"), folder);
        engine->rootContext()->setContextProperty(QStringLiteral("TestImage"), image);
        engine->rootContext()->setContextProperty(QStringLiteral("TestPdf"), pdf);
        engine->rootContext()->setContextProperty(QStringLiteral("Ops"), &m_ops);
        engine->rootContext()->setContextProperty(QStringLiteral("ServiceMenus"), &m_serviceMenus);
        // The places the navigation pane and the address bar show.
        QQmlComponent places(engine, QUrl::fromLocalFile(QStringLiteral(QUICK_TEST_SOURCE_DIR "/FakePlaces.qml")));
        QObject* fake = places.create();
        if (!fake) {
            qFatal("FakePlaces.qml: %s", qPrintable(places.errorString()));
        }
        fake->setParent(engine);
        engine->rootContext()->setContextProperty(QStringLiteral("Places"), fake);
    }

    // Every test file's view is gone, the application is still here. Since Qt
    // 6.12.1 the delegates a destroyed view kept for reuse (reuseItems) are
    // left to a deferred delete; no event loop runs after the last file, so
    // delete them now or LeakSanitizer reports them with the types and
    // contexts they hold. Files destroys its views while its event loop runs,
    // so only this test's teardown is affected.
    void cleanupTestCase() { QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete); }

private:
    TestTransferOps m_ops;
    TestServiceMenus m_serviceMenus;
};

/** Run view regressions over private fixtures with the application's rendering policy. */
int main(int argc, char** argv)
{
    QTemporaryDir home;
    qputenv("XDG_CONFIG_HOME", home.filePath(QStringLiteral("config")).toUtf8());
    qputenv("XDG_DATA_HOME", home.filePath(QStringLiteral("data")).toUtf8());
    const QString bin = home.filePath(QStringLiteral("data/Trash/files"));
    QFile sample(bin + QStringLiteral("/sample"));
    if (!QDir().mkpath(bin) || !sample.open(QIODevice::NewOnly | QIODevice::WriteOnly)) {
        return 1;
    }
    sample.close();
    qputenv("XDG_CACHE_HOME", home.filePath(QStringLiteral("cache")).toUtf8());
    qputenv("QT_QPA_PLATFORM", "offscreen");
    if (qEnvironmentVariableIsEmpty("QT_QUICK_BACKEND")) {
        qputenv("QT_QUICK_BACKEND", "software");
    }
    // vela.conf, and the expressive theme with VELA_TEST_THEME=expressive.
    if (!vela::test::writeConfig(home)) {
        return 1;
    }

    // 300 files, sorted by name: file-000 … file-299.
    folder = home.filePath(QStringLiteral("files"));
    QDir().mkpath(folder);
    for (int i = 0; i < 300; ++i) {
        QFile file(QStringLiteral("%1/file-%2.txt").arg(folder).arg(i, 3, 10, QLatin1Char('0')));
        if (!file.open(QIODevice::WriteOnly)) {
            return 1;
        }
    }

    // Outside the folder: the views count its 300 files.
    image = home.filePath(QStringLiteral("peek.png"));
    QImage picture(400, 300, QImage::Format_RGB32);
    picture.fill(Qt::darkCyan);
    if (!picture.save(image)) {
        return 1;
    }
#ifdef VELA_FILES_PDF
    pdf = home.filePath(QStringLiteral("peek.pdf"));
    {
        QPdfWriter writer(pdf);
        QPainter painter(&writer);
        for (int i = 1; i < 3; ++i) {
            writer.newPage();
        }
    }
#endif

    qmlRegisterType<FolderModel>("Vela.Files.Backend", 1, 0, "FolderModel");
    // Tests load Main.qml from the source directory. The application
    // packages the shared shell menu alongside it in the QML module.
    qmlRegisterType(QUrl::fromLocalFile(QStringLiteral(QUICK_TEST_SOURCE_DIR "/../../shell/qml/MenuStack.qml")),
        "Vela.Controls", 1, 0, "MenuStack");
    Setup setup;
    vela::rendering::configureApplication();
    return quick_test_main_with_setup(argc, argv, "files-views", QUICK_TEST_SOURCE_DIR, &setup);
}

#include "views_test.moc"
