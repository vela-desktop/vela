// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "fileidentity.h"

#include <QAbstractListModel>
#include <QDateTime>
#include <QCollator>
#include <QFileSystemWatcher>
#include <QSet>
#include <QSocketNotifier>
#include <QTimer>

#include <atomic>
#include <memory>

// A folder's content for Explorer's view: read in another thread (a folder
// with thousands of files doesn't stall the window) and delivered in batches;
// then sorted, filtered and selected here. With `search` it becomes a search
// through subfolders (results arrive as they're found). The folder is watched:
// changes made by others show up by themselves.
class FolderModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(QString path READ path WRITE setPath NOTIFY pathChanged)
    Q_PROPERTY(bool arrivalsBlocked READ arrivalsBlocked WRITE setArrivalsBlocked NOTIFY arrivalsBlockedChanged)
    Q_PROPERTY(QString directoryId READ directoryId NOTIFY pathChanged)
    Q_PROPERTY(QString search READ search WRITE setSearch NOTIFY searchChanged)
    Q_PROPERTY(bool loading READ loading NOTIFY loadingChanged)
    Q_PROPERTY(bool exists READ exists NOTIFY pathChanged)
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    Q_PROPERTY(bool showHidden READ showHidden WRITE setShowHidden NOTIFY viewChanged)
    // 0 name, 1 modification date, 2 type, 3 size
    Q_PROPERTY(int sortColumn READ sortColumn NOTIFY viewChanged)
    Q_PROPERTY(bool sortDescending READ sortDescending NOTIFY viewChanged)
    Q_PROPERTY(int selectionCount READ selectionCount NOTIFY selectionChanged)
    Q_PROPERTY(qint64 selectionSize READ selectionSize NOTIFY selectionChanged)
    Q_PROPERTY(int currentIndex READ currentIndex WRITE setCurrentIndex NOTIFY currentIndexChanged)
    // Grows on every selection change: for bindings that must read it again.
    Q_PROPERTY(int selectionVersion READ selectionVersion NOTIFY selectionChanged)

public:
    enum Role {
        NameRole = Qt::UserRole + 1,
        PathRole,
        UrlRole,
        IsDirRole,
        IsLinkRole,
        HiddenRole,
        SizeRole,
        SizeTextRole,
        ModifiedRole,
        ModifiedTextRole,
        TypeRole,
        IconRole,
        ThumbnailRole, // an image or a video: there is a thumbnail
        SelectedRole,
        LocationRole, // the folder containing it (search results)
        OriginalLocationRole, // parent directory before trashing (Recycle Bin)
        CutRole, // cut (on the clipboard): shown faded
    };

    struct TrashInfo {
        QString originalLocation;
        vela::files::removal::Identity record;
        bool operator==(const TrashInfo&) const = default;
    };

    struct Entry {
        QString name;
        QString path;
        std::shared_ptr<const TrashInfo> trash;
        vela::files::removal::Identity identity;
        bool isDir = false;
        bool isLink = false;
        bool hidden = false;
        qint64 size = 0;
        QDateTime modified;
        QString type;
        QString icon;
        bool thumbnail = false;
    };

    enum class Use { Files, PickOne, PickMany };
    explicit FolderModel(QObject* parent = nullptr, Use use = Use::Files);
    // Folders are always available for navigation. Every other entry
    // must match one of the case-sensitive globs or MIME types, if any.
    void setFileFilter(bool directoriesOnly, const QStringList& globs = {}, const QStringList& types = {});
    ~FolderModel() override;

    int rowCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : count(); }
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QString path() const { return m_path; }
    void setPath(const QString& path);
    void setVisitedPath(const QString& path, const QString& id);
    QString search() const { return m_search; }
    void setSearch(const QString& search);
    bool loading() const { return m_loading; }
    bool exists() const { return m_exists; }
    int count() const { return int(m_items.size()); }
    bool showHidden() const { return m_showHidden; }
    void setShowHidden(bool on);
    int sortColumn() const { return m_sortColumn; }
    bool sortDescending() const { return m_sortDescending; }
    Q_INVOKABLE void sortBy(int column, bool descending);

    static QStringList subfolders(const QString& path, bool hidden);
    Q_INVOKABLE void reload() { start(!m_items.isEmpty() || !m_filtered.isEmpty()); }
    QString directoryId() const { return m_directoryId; }
    Q_INVOKABLE bool matchesDirectory(const QString& path, const QString& id) const;
    Q_INVOKABLE QVariant deletionPlan(const QStringList& paths) const;
    bool arrivalsBlocked() const { return m_arrivalsBlocked; }
    void setArrivalsBlocked(bool blocked);
    Q_INVOKABLE QString expectArrival();
    Q_INVOKABLE void cancelArrival();
    Q_INVOKABLE void receiveArrival(
        const QString& path, bool rename, const QString& request, bool active, const QString& entryKey);
    Q_INVOKABLE QString pathAt(int row) const;
    Q_INVOKABLE bool isDirAt(int row) const { return row >= 0 && row < m_items.size() && m_items.at(row).isDir; }
    Q_INVOKABLE int indexOf(const QString& path) const;
    // Files and directories still present, each in the caller's order.
    Q_INVOKABLE QVariantMap splitPaths(const QStringList& paths) const;
    vela::files::removal::Identity listedIdentity(int row) const;
    Q_INVOKABLE QString listedKey(const QString& path) const;
    // The first entry after `from` whose name starts with `prefix` (typing in
    // the view).
    Q_INVOKABLE int find(const QString& prefix, int from) const;

    // --- selection ---
    int selectionCount() const { return int(m_selected.size()); }
    qint64 selectionSize() const;
    int currentIndex() const { return m_current; }
    int selectionVersion() const { return m_selectionVersion; }
    void setCurrentIndex(int row);
    Q_INVOKABLE bool isSelected(int row) const { return m_selected.contains(row); }
    Q_INVOKABLE void select(int row); // only this one
    Q_INVOKABLE void toggle(int row);
    Q_INVOKABLE void extendSelection(int to, bool add, bool keyboard = false);
    void selectRange(int from, int to, bool add);
    Q_INVOKABLE void selectRows(const QList<int>& rows, bool add);
    Q_INVOKABLE void selectAll();
    Q_INVOKABLE void clearSelection();
    Q_INVOKABLE void invertSelection();
    Q_INVOKABLE void selectPath(const QString& path); // reveal a child during the current visit
    Q_INVOKABLE QStringList selectedPaths() const;
    Q_INVOKABLE QList<int> selectedRows() const;
    Q_INVOKABLE QStringList selectedUrls() const;
    Q_INVOKABLE QString urlAt(int row) const;

signals:
    void pathChanged();
    void arrivalsBlockedChanged();
    void searchChanged();
    void loadingChanged();
    void countChanged();
    void viewChanged();
    void selectionChanged();
    // A user choice or explicit preselection, independent of automatic
    // refreshes that update role bindings and remap row numbers.
    void selectionEdited();
    void currentIndexChanged();
    // Reveal an entry after the last batch. A completed file operation
    // can also request inline editing.
    void pathAppeared(int row, bool rename);
    void entryRetiring(const QString& path);

private:
    void setRangeAnchor(int row);
    void scheduleRefresh();
    void start(bool refresh);
    struct Watch;
    void receive(quint64 generation, const QString& directory, std::shared_ptr<Watch> watch, QList<Entry> entries,
        bool finished);
    void finishArrival();
    void watchDirectory(const QString& id);
    void merge(QList<Entry> fresh); // update: compares and changes only what's needed
    void insertSorted(const Entry& entry);
    void insertBatch(QList<Entry> entries);
    void mergeSortedBatch(QList<Entry> shown);
    void removeAt(int row);
    void resort(); // order or filter changed: everything is redone, keeping the selection
    void readClipboard(); // cut files are shown faded
    bool lessThan(const Entry& a, const Entry& b) const;
    bool selectableInBatch(int row) const;
    void emitSelection(const QSet<int>& changed);

    const Use m_use;
    bool m_directoriesOnly = false;
    QStringList m_globs;
    QStringList m_types;
    QString m_path;
    QString m_search;
    bool m_loading = false;
    bool m_refreshAfterLoad = false;
    bool m_exists = true;
    bool m_showHidden = false;
    int m_sortColumn = 0;
    bool m_sortDescending = false;

    QList<Entry> m_items; // those shown, in order
    QList<Entry> m_filtered; // those hidden (files starting with a dot)
    QList<Entry> m_incoming; // an update on its way
    bool m_refreshing = false;
    QSet<int> m_selected; // rows
    int m_current = -1;
    QString m_anchorPath;
    vela::files::removal::Identity m_anchorIdentity;
    int m_anchorHint = -1;
    QSet<QString> m_cut;
    int m_selectionVersion = 0;
    QString m_pendingSelect;
    QString m_directoryId;
    QString m_arrival;
    bool m_arrivalsBlocked = false;
    QString m_arrived;
    quint64 m_arrivalGeneration = 0;
    QString m_arrivalEntry;
    bool m_renameArrival = false;

    QCollator m_collator;
    std::shared_ptr<std::atomic<quint64>> m_generation;
    QFileSystemWatcher m_watcher;
    std::unique_ptr<QSocketNotifier> m_notification;
    QTimer m_refresh;
};

// "1.2 MB" (binary 1024 units, one decimal above KB).
QString formatSize(qint64 bytes);
