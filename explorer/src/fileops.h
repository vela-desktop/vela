// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "fileidentity.h"

#include <QAbstractItemModel>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QThreadPool>
#include <optional>
#include <QVariantList>

#include <atomic>
#include <functional>
#include <memory>

namespace vela::files::removal {
class BinBatch;
}

class AppModel;
class TransferJobsModel;

// File operations for File Explorer: open, clipboard (cut, copy, paste,
// interoperable with Dolphin and Nautilus), New, rename, Recycle Bin and
// deletion, compress and extract, and Undo (Ctrl+Z). Copies, moves, archive
// jobs and deletions run in worker threads with progress reporting; conflicts
// are queued and resolved by the user before starting.
class FileOps : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.vela.Files.Transfers")
    Q_PROPERTY(bool canPaste READ canPaste NOTIFY clipboardChanged)
    Q_PROPERTY(QObject* trashSelection MEMBER m_trashSelection CONSTANT)
    Q_PROPERTY(QString clipboardToken READ clipboardToken NOTIFY clipboardChanged)
    Q_PROPERTY(QString undoText READ undoText NOTIFY undoChanged)
    Q_PROPERTY(QString undoToken READ undoToken NOTIFY undoChanged)
    // [{id, title, done, total, current, finished, error}]
    Q_PROPERTY(QVariantList jobs READ jobs NOTIFY jobsChanged)
    Q_PROPERTY(QAbstractItemModel* jobModel READ jobModel CONSTANT)
    Q_PROPERTY(int activeJobCount READ activeJobCount NOTIFY jobsChanged)

public:
    explicit FileOps(AppModel* apps, QObject* parent = nullptr);
    ~FileOps() override;

    bool canPaste() const;
    QSet<QString> cutPaths() const;
    QString undoText() const;
    QString clipboardToken() const { return QString::number(m_clipboardRevision); }
    QVariantList jobs() const;
    QAbstractItemModel* jobModel() const;
    int activeJobCount() const;
    bool activeOnDevice(const QString& device) const;
    // Includes mounted filesystems nested below a copied directory.
    static bool pathsOnDevice(const QStringList& sources, const QString& destination, const QString& device);
    // Refuse transfers started while UDisks is unmounting their filesystem.
    void setEjectGuard(std::function<bool(const QStringList&, const QString&)> guard);

    // Opening: folders are opened by Explorer itself; files with the default
    // app.
    Q_INVOKABLE void open(const QStringList& paths);
    Q_INVOKABLE void openWith(const QString& appId, const QString& path);
    Q_INVOKABLE QVariantList appsFor(const QString& path) const;

    Q_INVOKABLE void copy(const QStringList& paths);
    Q_INVOKABLE void cut(const QStringList& paths);
    Q_INVOKABLE void paste(const QString& directory, const QString& request = {}, const QString& directoryId = {});
    Q_INVOKABLE void copyAsPath(const QStringList& paths);
    // Files dropped here (dragged): `action` 1 copy, 2 move, 0 automatic
    // (moved if on the same disk, otherwise copied).
    // Returns whether the request was accepted, including a queued conflict.
    Q_INVOKABLE bool drop(const QStringList& urls, const QString& directory, int action, const QString& request = {},
        const QString& directoryId = {});
    // The `action` for drop() from the keys held now: Ctrl copies, Shift
    // moves, otherwise automatic. QML's DragEvent carries no modifiers.
    Q_INVOKABLE int dropActionFromModifiers() const;
    // Only shell-initiated transfers report their committed Undo step to DesktopModel.
    void dropFromDesktop(
        const QStringList& urls, const QString& directory, int action, const QString& directoryId = {});

    // New emits created with an editor key. Empty files and folders
    // also return their path. A template finishes on a worker.
    Q_INVOKABLE QString createFolder(
        const QString& directory, const QString& request = {}, const QString& directoryId = {});
    Q_INVOKABLE QString createFile(const QString& directory, const QString& templatePath, const QString& request = {},
        const QString& directoryId = {}, const QString& templateKey = {});
    Q_INVOKABLE QVariantList templates() const; // [{name, icon, path}]
    // Distinguish real names beginning with ! from localized errors.
    Q_INVOKABLE QVariantMap rename(const QString& path, const QString& newName, const QString& key);

    Q_INVOKABLE void trash(const QStringList& paths, const QVariant& snapshot = {});
    Q_INVOKABLE void deletePermanently(const QVariant& plan);
    Q_INVOKABLE QVariantList deletionResults(int id) const;
    void checkInterruptedDeletions();
    Q_INVOKABLE void restoreFromTrash(
        const QStringList& paths, const QVariant& snapshot = {}); // files in …/Trash/files
    Q_INVOKABLE QString originalLocation(const QString& trashedPath) const;

    Q_INVOKABLE void compress(
        const QStringList& paths, const QString& format, const QString& request = {}, const QVariant& snapshot = {});
    void compressFromDesktop(const QStringList& paths, const QString& format, const QStringList& keys);
    Q_INVOKABLE bool isArchive(const QString& path) const;
    Q_INVOKABLE void extractAll(const QString& path, const QString& request = {}, const QVariant& snapshot = {});

    Q_INVOKABLE void undo();
    QString undoToken() const { return QString::number(m_undoRevision); }
    Q_INVOKABLE bool undoOffered(const QString& token);
    Q_INVOKABLE void cancelJob(int id);
    Q_INVOKABLE void dismissJob(int id);

    // Conflicts: "replace", "skip", "keep" (keep both) or "cancel".
    Q_INVOKABLE void resolveConflict(const QString& choice);
    Q_INVOKABLE QString formatSize(double bytes) const;
    // The subfolders (for the arrow between path pieces), sorted.
    Q_INVOKABLE QStringList subfolders(const QString& path, bool hidden) const;
    // "~/Documents" and the like: the real path, "" if it isn't a folder.
    Q_INVOKABLE QString resolve(const QString& text, const QString& base) const;
    Q_INVOKABLE bool newWindow(const QString& location) const;
    // The Properties window is the shell's (the same as the desktop's).
    Q_INVOKABLE void showProperties(const QStringList& paths);
    // Also Share, "Choose another app" and New > Shortcut.
    Q_INVOKABLE void share(const QStringList& paths);
    Q_INVOKABLE void chooseApp(const QString& path);
    Q_INVOKABLE void newShortcut(const QString& directory, const QString& directoryId);

    // Shortcuts (links.h): "Create shortcut" puts them next to the originals
    // (or on the desktop, when that isn't writable); "Paste shortcut" creates
    // here those of the files on the clipboard.
    Q_INVOKABLE void createLinks(const QStringList& paths, const QString& request = {}, const QVariant& snapshot = {});
    Q_INVOKABLE void pasteLinks(const QString& directory, const QString& request = {}, const QString& directoryId = {});
    Q_INVOKABLE bool isLink(const QString& path) const;
    Q_INVOKABLE QString linkTarget(const QString& path) const;

    // The details pane: {name, type, size, sizeText, modified, created, isDir,
    // items, mime, width, height, location}.
    Q_INVOKABLE QVariantMap details(const QString& path) const;
    // The preview pane: the beginning of a text file (empty if it isn't one),
    // and whether it's an image Qt can read.
    Q_INVOKABLE QString previewText(const QString& path) const;
    Q_INVOKABLE bool isImage(const QString& path) const;
    // Quick preview (Space): asynchronous, answered by peekReady with {kind,
    // text, truncated, items, sizeText, ...} (details() plus the content).
    Q_INVOKABLE void peek(const QString& path);
    // Side pane preview/details: asynchronous, answered by previewReady.
    Q_INVOKABLE void loadPreview(const QString& path, const QString& mode);
    Q_INVOKABLE bool pdfSupported() const;
    Q_INVOKABLE bool mediaSupported() const;

public Q_SLOTS:
    Q_SCRIPTABLE void Cancel(int id);
private Q_SLOTS:
    void publishSnapshot();

signals:
    void peekReady(const QString& path, const QVariantMap& result);
    void previewReady(const QString& path, const QString& mode, const QVariantMap& result);
    void clipboardChanged();
    void undoChanged();
    void jobsChanged();
    // The destination already has something with the same name: the view asks.
    void conflict(int count, const QString& firstName, const QString& directory);
    // Every matching folder refreshes. Only the initiating view may
    // select or rename the result of its most recent request.
    void created(const QString& path, bool rename, const QString& request, const QString& entryKey);
    void failed(const QString& message);
    void interruptedDeletions(const QStringList& folders);

private:
    friend class Transfers;
    struct UndoStep {
        QString label;
        QList<QPair<QString, QString>> moves; // (where it is now, where it was)
        QStringList created;
        QStringList trashed; // where they are in the Recycle Bin
        QStringList originals; // and where they came from
        QHash<QString, QString> entries;
        QHash<QString, vela::files::removal::Identity> records;
        vela::files::removal::Identity newFolder;
    };
    struct Job;
    struct ReplacementTree;
    struct Exchange;
    struct Staging;
    struct Conflict {
        QPair<quint64, quint64> identity; // Device and inode, without following a symlink.
        qint64 changedSeconds = 0;
        long changedNanos = 0;
        qint64 modifiedSeconds = 0;
        long modifiedNanos = 0;
        qint64 size = 0;
        bool directory = false;
        bool regular = false;
        bool shared = false;
        std::shared_ptr<const ReplacementTree> replacement;

        static std::optional<Conflict> read(const QByteArray& path);
        bool matches(const QString& path, bool merging = false) const;
        bool sameItem(const Conflict& other) const;
        bool prepareExchange(const QString& path, Exchange& checks, const std::atomic_bool& stop) const;
        bool removeExchanged(
            const QString& path, const Conflict& exchanged, const Exchange& checks, const std::atomic_bool& stop) const;
        bool operator==(const Conflict&) const = default;
    };
    struct Destination;
    struct Returning {
        vela::files::removal::Target target;
        // The metadata worker hands the batch off to one serial restore
        // queue. Siblings can share a new ctime after a successful unlink.
        std::shared_ptr<vela::files::removal::BinBatch> batch;
        bool current() const;
    };
    struct Transfer {
        QStringList sources;
        QString directory;
        std::shared_ptr<const Destination> destination;
        bool move = false;
        bool fromDesktop = false;
        std::optional<quint64> cutRevision;
        bool recordUndo = true;
        std::optional<Returning> returning;
        // With a single source: its name at the destination (Restore and
        // Undo bring an item back under its original name).
        QString targetName;
        QHash<QString, Conflict> conflicts;
        QHash<QString, vela::files::removal::Identity> promptedSources;
        QString request;
        QString replacementError(const std::atomic_bool& stop) const;
    };

    void publishJob(int id, bool snapshot = false) const;
    void publishRemoved(int id) const;
    void makeLinks(const QList<vela::files::removal::Target>& sources, const std::shared_ptr<const Destination>& chosen,
        const QString& request);
    void pushUndo(UndoStep step, bool fromDesktop = false, const QString& selectKey = {});
    QString documentCreated(const QString& path, const QString& request, const vela::files::removal::Publication& item);
    bool startTransfer(Transfer transfer, const QString& policy);
    bool requestTransfer(Transfer transfer);
    void promptNextConflict();
    void applyUndo(std::shared_ptr<const UndoStep> result);
    bool dropInternal(const QStringList& urls, const QString& directory, int action, bool fromDesktop,
        const QString& request, const QString& directoryId = {});
    void sendShellFileDialog(const QByteArray& action, const QStringList& paths, const QString& directoryId = {});
    void startCompression(const QStringList& paths, const QString& format, const QString& request,
        const QStringList& keys, bool fromDesktop);
    // Both archive operations publish a staged result on success.
    void runArchiveJob(const std::shared_ptr<Job>& job, const QStringList& arguments,
        const std::shared_ptr<const Destination>& destination, const QString& output, const QString& current,
        const QString& undoLabel, const QString& failure, bool extracting, const QString& request,
        const QStringList& keys, bool fromDesktop = false);
    std::shared_ptr<Job> createJob(const QString& title, const QString& doneTitle, const QStringList& sources = {},
        const QString& destination = {});
    void updateJob(int id, qint64 done, qint64 total, const QString& current, bool finished, const QString& error);
    QVariantMap jobAsMap(const Job& job) const;

    AppModel* m_apps;
    QObject* m_trashSelection;
    QList<UndoStep> m_undo;
    quint64 m_undoRevision = 0;
    QList<std::shared_ptr<Job>> m_jobs;
    TransferJobsModel* m_jobModel = nullptr;
    int m_nextJob = 1;
    QList<Transfer> m_pendingQueue; // queued transfers waiting for conflict resolution
    bool m_awaitingConflict = false;
    std::function<bool(const QStringList&, const QString&)> m_ejectGuard;
    QThreadPool m_transferPool;
    std::shared_ptr<std::atomic_bool> m_stopConflictScan = std::make_shared<std::atomic_bool>(false);
    QThreadPool m_conflictPool;
    QThreadPool m_metadataPool;
    QList<std::shared_ptr<UndoStep>> m_pendingTrash;
    int m_pendingCommands = 0;
    quint64 m_clipboardRevision = 0;
    QSet<quint64> m_pendingCuts;
    QThreadPool m_restorePool;
    QThreadPool m_quickPool;
    std::shared_ptr<std::atomic<quint64>> m_previewGeneration;
};

// A free name in the folder: "name (2).ext".
QString uniqueNameIn(const QString& directory, const QString& name);

// Progress work units; the same accounting is used by recursive copying.
qint64 transferWorkUnits(const QString& source);

// drop()'s action for the held modifiers: 1 copy (Ctrl), 2 move (Shift), 0
// automatic.
int dropActionForModifiers(Qt::KeyboardModifiers modifiers);

// Original path recorded in a FreeDesktop .trashinfo entry, or empty if unavailable.
QString trashOriginalLocation(const QString& trashedPath, vela::files::removal::Identity* observed = nullptr);
