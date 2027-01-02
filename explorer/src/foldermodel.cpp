// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "foldermodel.h"
#include "permanentremoval.h"
#include "dates.h"
#include "fileops.h"

#include <QClipboard>
#include <QCollator>
#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHash>
#include <QIcon>
#include <QLocale>
#include <QMimeData>
#include <QMimeDatabase>
#include <QPointer>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QThreadPool>
#include <QUrl>
#include <QUuid>

#include <algorithm>
#include <iterator>
#include <utility>

#include <fcntl.h>
#include <fnmatch.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

// User XDG folders use their dedicated themed icons.
QString folderIcon(const QString& path)
{
    static const QHash<QString, QString> icons = [] {
        QHash<QString, QString> map;
        auto add = [&](QStandardPaths::StandardLocation location, const char* icon) {
            const QString dir = QStandardPaths::writableLocation(location);
            if (!dir.isEmpty() && dir != QDir::homePath()) {
                map.insert(dir, QLatin1String(icon));
            }
        };
        add(QStandardPaths::DesktopLocation, "user-desktop");
        add(QStandardPaths::DocumentsLocation, "folder-documents");
        add(QStandardPaths::DownloadLocation, "folder-download");
        add(QStandardPaths::PicturesLocation, "folder-pictures");
        add(QStandardPaths::MusicLocation, "folder-music");
        add(QStandardPaths::MoviesLocation, "folder-videos");
        add(QStandardPaths::TemplatesLocation, "folder-templates");
        add(QStandardPaths::PublicShareLocation, "folder-publicshare");
        map.insert(QDir::homePath(), QStringLiteral("user-home"));
        return map;
    }();
    return icons.value(path, QStringLiteral("folder"));
}

// MIME descriptions and icons are identical for many entries. Keep the
// cache local to this listing so language changes need no invalidation.
struct FileType {
    QString description;
    QString icon;
    bool thumbnail = false;
};

class Listing {
public:
    Listing(bool picker, bool directoriesOnly, const QStringList& globs, const QStringList& types)
        : m_picker(picker)
        , m_directoriesOnly(directoriesOnly)
        , m_wanted(types)
    {
        for (const auto& pattern : globs) {
            m_globs.append(QFile::encodeName(pattern));
        }
    }

    bool accepts(const FolderModel::Entry& entry)
    {
        if (entry.isDir || (!m_directoriesOnly && m_globs.isEmpty() && m_wanted.isEmpty())) {
            return true;
        }
        if (m_directoriesOnly) {
            return false;
        }
        if (!m_globs.isEmpty()) {
            const QByteArray name = QFile::encodeName(entry.name);
            for (const auto& pattern : std::as_const(m_globs)) {
                if (fnmatch(pattern.constData(), name.constData(), 0) == 0) {
                    return true;
                }
            }
        }
        if (!m_wanted.isEmpty()) {
            auto mime = m_mimes.mimeTypeForFile(entry.name, QMimeDatabase::MatchExtension);
            if (mime.isDefault() && !entry.isLink && !m_wanted.contains(QStringLiteral("*/*"))) {
                // Extensionless documents are common. Only sample an
                // ordinary file, on the listing worker, with a bound on
                // bytes read. In particular never wait for a pipe writer.
                const auto path = QFile::encodeName(entry.path);
                struct stat st { };
                if (::lstat(path.constData(), &st) == 0 && S_ISREG(st.st_mode)) {
                    const int fd = ::open(path.constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
                    if (fd >= 0) {
                        if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
                            char sample[4096];
                            const auto size = ::read(fd, sample, sizeof(sample));
                            if (size > 0) {
                                mime = m_mimes.mimeTypeForData(QByteArray::fromRawData(sample, size));
                            }
                        }
                        ::close(fd);
                    }
                }
            }
            for (const auto& type : std::as_const(m_wanted)) {
                if (type == QLatin1String("*/*")
                    || (type.endsWith(QLatin1String("/*")) ? mime.name().startsWith(type.chopped(1))
                                                           : mime.inherits(type))) {
                    return true;
                }
            }
        }
        return false;
    }

    FolderModel::Entry describe(const QFileInfo& info, bool inTrash, const vela::files::removal::Object& parent)
    {
        FolderModel::Entry e;
        e.name = info.fileName();
        e.path = info.absoluteFilePath();
        vela::files::removal::Listing metadata;
        e.identity = m_picker ? vela::files::removal::identifyForOpen(e.path, parent, &metadata)
                              : vela::files::removal::identify(e.path, parent, &metadata);
        if (inTrash) {
            vela::files::removal::Identity record;
            const QString original = trashOriginalLocation(e.path, &record);
            e.trash = std::make_shared<FolderModel::TrashInfo>(
                FolderModel::TrashInfo { original.isEmpty() ? QString() : QFileInfo(original).absolutePath(), record });
        }
        e.hidden = e.name.startsWith(u'.');
        // Use the no-follow stat already made for the entry. Only links
        // need separate metadata for what they point to.
        e.isLink = e.identity.valid() ? metadata.symlink : info.isSymLink();
        if (e.identity.valid() && !e.isLink) {
            e.isDir = metadata.directory;
            e.modified = QDateTime::fromMSecsSinceEpoch(metadata.modifiedMs);
            e.size = e.isDir ? 0 : metadata.size;
        } else {
            e.isDir = info.isDir();
            e.modified = info.lastModified();
            e.size = e.isDir ? 0 : info.size();
        }
        if (e.isDir) {
            e.type = QCoreApplication::translate("Files", "File folder");
            e.icon = folderIcon(e.path);
            return e;
        }
        // Match every name, including compound suffixes and extensionless files.
        const auto mime = m_mimes.mimeTypeForFile(e.name, QMimeDatabase::MatchExtension);
        const auto name = mime.name();
        auto found = m_types.find(name);
        if (found == m_types.end()) {
            found = m_types.insert(name,
                { mime.comment(), mime.iconName() + u'|' + mime.genericIconName(),
                    name.startsWith(QLatin1String("image/")) || name.startsWith(QLatin1String("video/"))
                        || name == QLatin1String("application/pdf") });
        }
        e.type = found->description;
        e.icon = found->icon;
        e.thumbnail = found->thumbnail;
        return e;
    }

private:
    bool m_picker;
    bool m_directoriesOnly;
    QStringList m_wanted;
    QByteArrayList m_globs;
    QMimeDatabase m_mimes;
    QHash<QString, FileType> m_types;
};

} // namespace

QString formatSize(qint64 bytes)
{
    const QLocale locale;
    if (bytes < 1024) {
        return QCoreApplication::translate("Files", "%1 bytes").arg(bytes);
    }
    static const char* units[] = { "KB", "MB", "GB", "TB" };
    double value = bytes / 1024.0;
    int unit = 0;
    while (value >= 1024.0 && unit < 3) {
        value /= 1024.0;
        ++unit;
    }
    // Show KB without decimals ("12 KB").
    return locale.toString(value, 'f', unit == 0 ? 0 : 1) + u' ' + QLatin1String(units[unit]);
}

FolderModel::FolderModel(QObject* parent, Use use)
    : QAbstractListModel(parent)
    , m_use(use)
    , m_generation(std::make_shared<std::atomic<quint64>>(0))
{
    // Natural numeric, case-insensitive sorting ("file2" before "file10").
    // Qt's QCollator ignores numericMode in the C/POSIX locale; fall back to English collation.
    if (m_collator.locale() == QLocale::c()) {
        m_collator.setLocale(QLocale(QLocale::English));
    }
    m_collator.setNumericMode(true);
    m_collator.setCaseSensitivity(Qt::CaseInsensitive);
    m_refresh.setSingleShot(true);
    m_refresh.setInterval(250);
    connect(&m_refresh, &QTimer::timeout, this, [this] {
        if (m_loading) {
            // Always finish a slow scan. Restarting on every notification
            // could keep its last batch from ever reaching the view.
            m_refreshAfterLoad = true;
        } else {
            reload();
        }
    });
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] {
        if (m_search.isEmpty()) {
            scheduleRefresh();
        }
    });
    if (m_use == Use::Files) {
        connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, this, &FolderModel::readClipboard);
        readClipboard();
    }
    connect(vela::dates::Dates::instance(), &vela::dates::Dates::changed, this, [this] {
        if (!m_items.isEmpty()) {
            emit dataChanged(index(0), index(int(m_items.size()) - 1), { ModifiedTextRole });
        }
    });
}

FolderModel::~FolderModel()
{
    m_generation->fetch_add(1); // the job in progress stops
}

int FolderModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : int(m_items.size());
}

QHash<int, QByteArray> FolderModel::roleNames() const
{
    return {
        { NameRole, "name" },
        { PathRole, "path" },
        { UrlRole, "url" },
        { IsDirRole, "isDir" },
        { IsLinkRole, "isLink" },
        { HiddenRole, "hidden" },
        { SizeRole, "size" },
        { SizeTextRole, "sizeText" },
        { ModifiedRole, "modified" },
        { ModifiedTextRole, "modifiedText" },
        { TypeRole, "type" },
        { IconRole, "iconName" },
        { ThumbnailRole, "hasThumbnail" },
        { SelectedRole, "selected" },
        { LocationRole, "location" },
        { OriginalLocationRole, "originalLocation" },
        { CutRole, "isCut" },
    };
}

QVariant FolderModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() >= m_items.size()) {
        return {};
    }
    const Entry& e = m_items.at(index.row());
    switch (role) {
    case NameRole: return e.name;
    case PathRole: return e.path;
    case UrlRole: return QUrl::fromLocalFile(e.path).toString();
    case IsDirRole: return e.isDir;
    case IsLinkRole: return e.isLink;
    case HiddenRole: return e.hidden;
    case SizeRole: return e.size;
    case SizeTextRole: return e.isDir ? QString() : formatSize(e.size);
    case ModifiedRole: return e.modified;
    case ModifiedTextRole: return QLocale().toString(e.modified, vela::dates::Dates::instance()->numericTime());
    case TypeRole: return e.type;
    case IconRole: {
        // "image-png|image-x-generic": the first one the theme has
        // (remembered until the icon theme changes).
        static QString cachedTheme;
        static QHash<QString, QString> resolved;
        const QString theme = QIcon::themeName();
        if (theme != cachedTheme) {
            cachedTheme = theme;
            resolved.clear();
        }
        if (const auto it = resolved.constFind(e.icon); it != resolved.cend()) {
            return it.value();
        }
        const QString specific = e.icon.section(u'|', 0, 0);
        const QString generic = e.icon.section(u'|', 1, 1);
        return resolved.insert(e.icon, QIcon::hasThemeIcon(specific) || generic.isEmpty() ? specific : generic).value();
    }
    case ThumbnailRole: return e.thumbnail;
    case SelectedRole: return m_selected.contains(index.row());
    case LocationRole: return QFileInfo(e.path).absolutePath();
    case OriginalLocationRole: return e.trash ? e.trash->originalLocation : QString();
    case CutRole: return m_cut.contains(e.path);
    }
    return {};
}

// -------------------------------------------------------------- folder --

// QFileSystemWatcher::addPath resolves the name on the calling thread.
// A portal client can suggest a slow mount. Open the watch together with
// the listing on its worker, then pass only a non-blocking fd to Qt.
struct FolderModel::Watch {
    explicit Watch(const QString& path)
    {
        if (fd >= 0
            && ::inotify_add_watch(fd, QFile::encodeName(path).constData(),
                   IN_ONLYDIR | IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_MOVE_SELF | IN_DELETE_SELF
                       | IN_ATTRIB | IN_CLOSE_WRITE)
                < 0) {
            ::close(fd);
            fd = -1;
        }
    }

    Watch(const Watch&) = delete;
    Watch& operator=(const Watch&) = delete;
    ~Watch()
    {
        if (fd >= 0) {
            ::close(fd);
        }
    }

    int fd = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
};

void FolderModel::watchDirectory(const QString& id)
{
    if (!m_watcher.directories().isEmpty()) {
        m_watcher.removePaths(m_watcher.directories());
    }
    m_directoryId = id;
    m_exists = !id.isEmpty();
    m_notification.reset();
    if (m_exists && m_use == Use::Files) {
        m_watcher.addPath(m_path);
    }
    emit pathChanged();
}

bool FolderModel::matchesDirectory(const QString& path, const QString& id) const
{
    return !id.isEmpty() && vela::files::removal::directoryKey(vela::files::removal::directoryObject(path)) == id;
}

void FolderModel::setPath(const QString& path)
{
    setVisitedPath(path, {});
}

void FolderModel::setVisitedPath(const QString& path, const QString& id)
{
    QString clean = QDir::cleanPath(path);
    if (clean.isEmpty()) {
        clean = QDir::homePath();
    }
    if (clean == m_path && m_search.isEmpty() && (id.isEmpty() || id == m_directoryId)) {
        return;
    }
    cancelArrival();
    m_path = clean;
    const bool hadSearch = !m_search.isEmpty();
    m_search.clear();
    watchDirectory(
        m_use == Use::Files ? vela::files::removal::directoryKey(vela::files::removal::directoryObject(m_path)) : id);
    if (hadSearch) {
        emit searchChanged();
    }
    start(false);
}

void FolderModel::setSearch(const QString& search)
{
    if (search == m_search) {
        return;
    }
    cancelArrival();
    m_search = search;
    emit searchChanged();
    start(false);
}

void FolderModel::setFileFilter(bool directoriesOnly, const QStringList& globs, const QStringList& types)
{
    if (m_directoriesOnly == directoriesOnly && m_globs == globs && m_types == types) {
        return;
    }
    cancelArrival();
    m_directoriesOnly = directoriesOnly;
    m_globs = globs;
    m_types = types;
    if (!m_path.isEmpty()) {
        start(false);
    }
}

void FolderModel::scheduleRefresh()
{
    if (!m_refreshAfterLoad && !m_refresh.isActive()) {
        m_refresh.start();
    }
}

void FolderModel::reload()
{
    start(!m_items.isEmpty() || !m_filtered.isEmpty());
}

// The job in another thread. Results reach the main thread in batches; if
// meanwhile the folder changed (a different generation) the job stops and the
// old batches are thrown away.
void FolderModel::start(bool refresh)
{
    m_refresh.stop();
    m_refreshAfterLoad = false;
    const quint64 generation = m_generation->fetch_add(1) + 1;
    m_refreshing = refresh;
    m_incoming.clear();
    if (!refresh) {
        beginResetModel();
        m_items.clear();
        m_filtered.clear();
        m_selected.clear();
        m_current = -1;
        setRangeAnchor(-1);
        endResetModel();
        emit countChanged();
        ++m_selectionVersion;
        emit selectionChanged();
        emit currentIndexChanged();
    }
    m_loading = true;
    emit loadingChanged();

    const QString path = m_path;
    const QString search = m_search;
    const bool hidden = m_showHidden;
    const bool directoriesOnly = m_directoriesOnly;
    const bool picker = m_use != Use::Files;
    const QStringList globs = m_globs;
    const QStringList types = m_types;
    const bool inTrash = path
        == QDir::cleanPath(
            QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QStringLiteral("/Trash/files"));
    auto counter = m_generation;
    QPointer<FolderModel> self(this);
    QThreadPool::globalInstance()->start([=] {
        if (counter->load() != generation) {
            return;
        }
        Listing listing(picker, directoriesOnly, globs, types);
        const auto directory = vela::files::removal::directoryObject(path);
        auto watch = picker && search.isEmpty() ? std::make_shared<Watch>(path) : nullptr;
        const auto directoryId = vela::files::removal::directoryKey(directory);
        QList<Entry> batch;
        QElapsedTimer sinceFlush;
        sinceFlush.start();
        bool first = true;
        auto flush = [&](bool finished) {
            if (counter->load() != generation) {
                return false;
            }
            // The path can start naming another folder between the
            // identity read and opening the iterator, or between batches.
            // Never publish the new entries with the previous parent key.
            if (directory != vela::files::removal::directoryObject(path)) {
                QMetaObject::invokeMethod(
                    qApp,
                    [self, generation] {
                        if (self && self->m_generation->load() == generation) {
                            self->start(false);
                        }
                    },
                    Qt::QueuedConnection);
                return false;
            }
            // Deliver the watch exactly once, with the first batch.
            QMetaObject::invokeMethod(
                qApp,
                [self, generation, directoryId, watch = std::exchange(watch, nullptr), entries = std::move(batch),
                    finished]() mutable {
                    if (self) {
                        self->receive(generation, directoryId, std::move(watch), std::move(entries), finished);
                    }
                },
                Qt::QueuedConnection);
            batch = {};
            sinceFlush.restart();
            first = false;
            return true;
        };
        const auto append = [&](const QFileInfo& info, const vela::files::removal::Object& parent) {
            // The Files model exposes QString paths. Never turn malformed
            // local bytes into a different name in a chooser response.
            if (picker && info.fileName().contains(QChar::ReplacementCharacter)) {
                return false;
            }
            Entry entry = listing.describe(info, inTrash, parent);
            if (!listing.accepts(entry)) {
                return false;
            }
            batch.append(std::move(entry));
            return true;
        };
        const QDir::Filters filters = QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System | QDir::Hidden;
        if (search.isEmpty()) {
            QDirIterator it(path, filters);
            while (it.hasNext()) {
                if (counter->load() != generation) {
                    return;
                }
                it.next();
                append(it.fileInfo(), directory);
                // A normal folder arrives in one batch; a huge one shows up at
                // once in pieces.
                // Also bound the first sort on fast local storage. A time
                // limit alone can leave tens of thousands of rows for it.
                if (((first && batch.size() >= 4096) || sinceFlush.elapsed() > (first ? 60 : 150)) && !flush(false)) {
                    return;
                }
            }
        } else {
            // Search: in the subfolders, names containing the text (or with *
            // and ?).
            const bool wildcard = search.contains(u'*') || search.contains(u'?');
            const QRegularExpression pattern = wildcard
                ? QRegularExpression::fromWildcard(search, Qt::CaseInsensitive, QRegularExpression::UnanchoredWildcardConversion)
                : QRegularExpression();
            QDirIterator it(path, filters, QDirIterator::Subdirectories);
            int found = 0;
            while (it.hasNext() && found < 5000) {
                if (counter->load() != generation) {
                    return;
                }
                it.next();
                const QString name = it.fileName();
                if (!hidden) {
                    const QString rel =
                        path == QLatin1String("/") ? it.filePath().mid(1) : it.filePath().mid(path.size() + 1);
                    if (rel.startsWith(u'.') || rel.contains(QLatin1String("/."))) {
                        continue; // hidden file or inside hidden folders
                    }
                }
                if (wildcard ? pattern.match(name).hasMatch() : name.contains(search, Qt::CaseInsensitive)) {
                    if (append(it.fileInfo(), vela::files::removal::directoryObject(it.fileInfo().absolutePath()))) {
                        ++found;
                    }
                }
                if (!batch.isEmpty() && sinceFlush.elapsed() > 150 && !flush(false)) {
                    return;
                }
            }
        }
        flush(true);
    });
}

void FolderModel::receive(
    quint64 generation, const QString& directory, std::shared_ptr<Watch> watch, QList<Entry> entries, bool finished)
{
    if (generation != m_generation->load()) {
        return;
    }
    if (directory != m_directoryId) {
        // The path now names another folder. Leave captures tied to the
        // old one, but let a fresh command use the new listing and watcher.
        cancelArrival();
        watchDirectory(directory);
    }
    if (watch && watch->fd >= 0) {
        m_notification = std::make_unique<QSocketNotifier>(watch->fd, QSocketNotifier::Read);
        connect(m_notification.get(), &QSocketNotifier::activated, this, [this, watch] {
            char events[4096];
            // Use one bounded read per turn, even under a steady stream
            // of changes. Coalesce the next refresh without starving it.
            if (::read(watch->fd, events, sizeof(events)) > 0 && m_search.isEmpty()) {
                scheduleRefresh();
            }
        });
    }
    if (m_refreshing) {
        m_incoming.append(std::move(entries));
        if (finished) {
            merge(std::move(m_incoming));
            m_incoming.clear();
        }
    } else {
        insertBatch(std::move(entries));
    }
    if (finished && generation == m_generation->load()) {
        m_loading = false;
        if (m_refreshAfterLoad) {
            m_refreshAfterLoad = false;
            scheduleRefresh();
        }
        // Later batches can sort ahead of a requested child. Reveal it
        // once at its final row unless a newer choice cancelled the visit.
        if (!m_pendingSelect.isEmpty()) {
            selectPath(std::exchange(m_pendingSelect, {}));
        } else {
            finishArrival();
        }
        emit loadingChanged();
    }
}

bool FolderModel::lessThan(const Entry& a, const Entry& b) const
{
    // Always keep folders before files (also when sorting descending).
    if (a.isDir != b.isDir) {
        return a.isDir;
    }
    int order = 0;
    switch (m_sortColumn) {
    case 1: order = a.modified < b.modified ? -1 : a.modified > b.modified ? 1 : 0; break;
    case 2: order = m_collator.compare(a.type, b.type); break;
    case 3: order = a.size < b.size ? -1 : a.size > b.size ? 1 : 0; break;
    default: break;
    }
    if (order == 0) {
        order = m_collator.compare(a.name, b.name);
        if (m_sortColumn != 0) {
            return order < 0; // on equal values, by name ascending
        }
    }
    return m_sortDescending ? order > 0 : order < 0;
}

void FolderModel::insertBatch(QList<Entry> entries)
{
    QList<Entry> shown = std::move(entries);
    if (!m_showHidden) {
        shown.removeIf([this](const Entry& entry) {
            if (entry.hidden) {
                m_filtered.append(entry);
            }
            return entry.hidden;
        });
    }
    if (shown.isEmpty()) {
        return;
    }
    if (m_items.isEmpty()) {
        // The first batch: all at once, already sorted.
        std::sort(shown.begin(), shown.end(), [this](const Entry& a, const Entry& b) { return lessThan(a, b); });
        beginInsertRows({}, 0, int(shown.size()) - 1);
        m_items = std::move(shown);
        endInsertRows();
        emit countChanged();
        return;
    }
    if (shown.size() <= 32) {
        for (const Entry& e : std::as_const(shown)) {
            insertSorted(e);
        }
        return;
    }
    mergeSortedBatch(std::move(shown));
}

void FolderModel::mergeSortedBatch(QList<Entry> shown)
{
    auto cmp = [this](const Entry& a, const Entry& b) { return lessThan(a, b); };
    std::sort(shown.begin(), shown.end(), cmp);

    // New entries that land between the same two rows form one run: a run is
    // one insertion, so the views keep their delegates (thumbnails, an open
    // rename field) and their scroll position.
    struct Run {
        qsizetype at; // the row it goes before, in the current list
        qsizetype from; // its first entry in `shown`
        qsizetype count;
    };
    QList<Run> runs;
    auto searchFrom = m_items.cbegin();
    for (qsizetype i = 0; i < shown.size(); ++i) {
        searchFrom = std::upper_bound(searchFrom, m_items.cend(), shown.at(i), cmp);
        const qsizetype at = searchFrom - m_items.cbegin();
        if (!runs.isEmpty() && runs.last().at == at) {
            ++runs.last().count;
        } else {
            runs.append({ at, i, 1 });
        }
    }

    // Too scattered (a huge folder arriving in readdir order): one reset is
    // cheaper than shifting the rows once per run.
    constexpr qsizetype maxRuns = 64;
    if (runs.size() > maxRuns) {
        const QStringList selectedList = selectedPaths();
        const QSet<QString> selectedSet(selectedList.cbegin(), selectedList.cend());
        const QString current = m_current >= 0 && m_current < m_items.size() ? m_items.at(m_current).path : QString();
        QList<Entry> merged;
        merged.reserve(m_items.size() + shown.size());
        beginResetModel();
        std::merge(std::make_move_iterator(m_items.begin()), std::make_move_iterator(m_items.end()),
            std::make_move_iterator(shown.begin()), std::make_move_iterator(shown.end()), std::back_inserter(merged),
            cmp);
        m_items = std::move(merged);
        m_selected.clear();
        m_current = -1;
        for (int row = 0; row < m_items.size(); ++row) {
            const QString& path = m_items.at(row).path;
            if (selectedSet.contains(path)) {
                m_selected.insert(row);
            }
            if (path == current) {
                m_current = row;
            }
        }
        endResetModel();
        emit countChanged();
        ++m_selectionVersion;
        emit selectionChanged();
        emit currentIndexChanged();
        return;
    }

    // From the last run back: the rows before a run keep their index.
    const int oldCurrent = m_current;
    for (qsizetype r = runs.size() - 1; r >= 0; --r) {
        const Run& run = runs.at(r);
        const int first = int(run.at);
        const int last = int(run.at + run.count - 1);
        beginInsertRows({}, first, last);
        m_items.insert(run.at, run.count, Entry {});
        for (qsizetype k = 0; k < run.count; ++k) {
            m_items[run.at + k] = std::move(shown[run.from + k]);
        }
        QSet<int> shifted;
        for (int row : std::as_const(m_selected)) {
            shifted.insert(row >= first ? row + int(run.count) : row);
        }
        m_selected = std::move(shifted);
        if (m_current >= first) {
            m_current += int(run.count);
        }
        endInsertRows();
    }
    emit countChanged();
    if (m_current != oldCurrent) {
        emit currentIndexChanged();
    }
    if (!m_selected.isEmpty()) {
        ++m_selectionVersion;
        emit selectionChanged();
    }
}

void FolderModel::insertSorted(const Entry& entry)
{
    const auto it = std::upper_bound(m_items.begin(), m_items.end(), entry,
        [this](const Entry& a, const Entry& b) { return lessThan(a, b); });
    const int row = int(it - m_items.begin());
    beginInsertRows({}, row, row);
    m_items.insert(row, entry);
    // The selected rows after this one move down by one.
    QSet<int> shifted;
    for (int r : std::as_const(m_selected)) {
        shifted.insert(r >= row ? r + 1 : r);
    }
    m_selected = shifted;
    // Notify the bound ListView or GridView only after it has moved the
    // old rows. Otherwise it can create a second delegate for the current
    // path at the next index, and anchor a rename to the wrong file.
    const bool shiftedCurrent = m_current >= row;
    if (shiftedCurrent) {
        ++m_current;
    }
    endInsertRows();
    if (shiftedCurrent) {
        emit currentIndexChanged();
    }
    emit countChanged();
}

void FolderModel::removeAt(int row)
{
    emit entryRetiring(m_items.at(row).path);
    beginRemoveRows({}, row, row);
    m_items.removeAt(row);
    QSet<int> shifted;
    bool selectionLost = false;
    for (int r : std::as_const(m_selected)) {
        if (r == row) {
            selectionLost = true;
        } else {
            shifted.insert(r > row ? r - 1 : r);
        }
    }
    m_selected = shifted;
    const bool affectedCurrent = m_current >= row;
    if (m_current == row) {
        m_current = m_use == Use::Files ? std::min(row, int(m_items.size()) - 1) : -1;
    } else if (m_current > row) {
        --m_current;
    }
    endRemoveRows();
    if (affectedCurrent) {
        emit currentIndexChanged();
    }
    emit countChanged();
    if (selectionLost) {
        ++m_selectionVersion;
        emit selectionChanged();
    }
}

void FolderModel::merge(QList<Entry> fresh)
{
    QHash<QString, Entry> byPath;
    for (Entry& e : fresh) {
        byPath.insert(e.path, std::move(e));
    }
    // Gone or changed.
    bool reorder = false;
    for (int row = int(m_items.size()) - 1; row >= 0; --row) {
        const Entry& old = m_items.at(row);
        auto it = byPath.find(old.path);
        if (it == byPath.end() || (it->hidden && !m_showHidden)) {
            removeAt(row);
            continue;
        }
        // Never transfer a selection (or an inline rename) to a new
        // directory entry with the old name, even at the same size/mtime.
        if (!it->identity.sameEntry(old.identity) && m_selected.contains(row)) {
            removeAt(row);
            continue;
        }
        const bool trashChanged = bool(it->trash) != bool(old.trash) || (it->trash && *it->trash != *old.trash);
        const bool changed = trashChanged || it->identity != old.identity || it->size != old.size
            || it->modified != old.modified || it->type != old.type || it->isDir != old.isDir;
        if (changed) {
            // A new ctime alone updates the deletion snapshot. Do
            // not remove and reinsert an unchanged sort key on chmod.
            if ((m_sortColumn == 1 && it->modified != old.modified) || (m_sortColumn == 2 && it->type != old.type)
                || (m_sortColumn == 3 && it->size != old.size) || it->isDir != old.isDir) {
                if (m_use != Use::Files && m_selected.contains(row) && it->isDir == old.isDir) {
                    // A growing log can move in a size-sorted picker. Keep
                    // the selection on the same entry through the reorder.
                    reorder = true;
                } else {
                    removeAt(row);
                    continue; // it stays in byPath: put back in the right place
                }
            }
            if (it->identity != old.identity) {
                emit entryRetiring(old.path);
            }
            m_items[row] = *it;
            emit dataChanged(index(row), index(row));
        }
        byPath.erase(it);
    }
    // Arrived.
    m_filtered.clear();
    if (reorder) {
        resort();
    }
    QList<Entry> arrived;
    for (Entry& e : byPath) {
        if (e.hidden && !m_showHidden) {
            m_filtered.append(std::move(e));
        } else {
            arrived.append(std::move(e));
        }
    }
    if (arrived.size() <= 32) {
        for (const Entry& e : std::as_const(arrived)) {
            insertSorted(e);
        }
    } else {
        mergeSortedBatch(std::move(arrived));
    }
    ++m_selectionVersion;
    emit selectionChanged();
}

void FolderModel::resort()
{
    const QStringList selectedList = selectedPaths();
    const QSet<QString> selected(selectedList.cbegin(), selectedList.cend());
    const QString current = m_current >= 0 && m_current < m_items.size() ? m_items.at(m_current).path : QString();
    QList<Entry> all = m_items + m_filtered;
    m_filtered.clear();
    QList<Entry> shown;
    for (Entry& e : all) {
        if (e.hidden && !m_showHidden) {
            m_filtered.append(std::move(e));
        } else {
            shown.append(std::move(e));
        }
    }
    std::sort(shown.begin(), shown.end(), [this](const Entry& a, const Entry& b) { return lessThan(a, b); });
    beginResetModel();
    m_items = std::move(shown);
    m_selected.clear();
    m_current = -1;
    for (int row = 0; row < m_items.size(); ++row) {
        if (selected.contains(m_items.at(row).path)) {
            m_selected.insert(row);
        }
        if (m_items.at(row).path == current) {
            m_current = row;
        }
    }
    endResetModel();
    emit countChanged();
    ++m_selectionVersion;
    emit selectionChanged();
    emit currentIndexChanged();
}

void FolderModel::setShowHidden(bool on)
{
    if (on != m_showHidden) {
        m_showHidden = on;
        emit viewChanged();
        // Search skips entire hidden ancestors. Toggling visibility must
        // rerun the walk even for otherwise visible names inside them.
        if (!m_search.isEmpty()) {
            start(false);
        } else {
            resort();
        }
    }
}

void FolderModel::sortBy(int column, bool descending)
{
    if (column == m_sortColumn && descending == m_sortDescending) {
        return;
    }
    m_sortColumn = std::clamp(column, 0, 3);
    m_sortDescending = descending;
    emit viewChanged();
    resort();
}

QString FolderModel::pathAt(int row) const
{
    return row >= 0 && row < m_items.size() ? m_items.at(row).path : QString();
}

bool FolderModel::isDirAt(int row) const
{
    return row >= 0 && row < m_items.size() && m_items.at(row).isDir;
}

int FolderModel::indexOf(const QString& path) const
{
    for (int row = 0; row < m_items.size(); ++row) {
        if (m_items.at(row).path == path) {
            return row;
        }
    }
    return -1;
}

QVariantMap FolderModel::splitPaths(const QStringList& paths) const
{
    QStringList files;
    QStringList directories;
    if (paths.size() == 1) {
        const int row = indexOf(paths.first());
        if (row >= 0) {
            (isDirAt(row) ? directories : files).append(paths.first());
        }
    } else if (!paths.isEmpty()) {
        // A menu can outlive the original selection or an entire refresh.
        // Resolve its paths against the current listing in one pass.
        QHash<QString, int> rows;
        rows.reserve(paths.size());
        for (const auto& path : paths) {
            rows.insert(path, -1);
        }
        for (int row = 0; row < m_items.size(); ++row) {
            auto it = rows.find(m_items.at(row).path);
            if (it != rows.end()) {
                it.value() = row;
            }
        }
        for (const auto& path : paths) {
            const int row = rows.value(path);
            if (row >= 0) {
                (isDirAt(row) ? directories : files).append(path);
            }
        }
    }
    return { { QStringLiteral("files"), files }, { QStringLiteral("directories"), directories } };
}

QString FolderModel::listedKey(const QString& path) const
{
    return vela::files::removal::entryKey(listedIdentity(indexOf(path)));
}

vela::files::removal::Identity FolderModel::listedIdentity(int row) const
{
    return row < 0 || row >= m_items.size() ? vela::files::removal::Identity {} : m_items.at(row).identity;
}

int FolderModel::find(const QString& prefix, int from) const
{
    const int n = int(m_items.size());
    // No match yet, or a stale cursor after a refresh: start at row zero.
    int row = from >= 0 && from < n ? from : -1;
    for (int i = 0; i < n; ++i) {
        if (++row == n) {
            row = 0;
        }
        if (m_items.at(row).name.startsWith(prefix, Qt::CaseInsensitive)) {
            return row;
        }
    }
    return -1;
}

// ------------------------------------------------------------ selection --

void FolderModel::emitSelection(const QSet<int>& changed)
{
    for (int row : changed) {
        if (row >= 0 && row < m_items.size()) {
            emit dataChanged(index(row), index(row), { SelectedRole });
        }
    }
    ++m_selectionVersion;
    emit selectionChanged();
    if (m_use != Use::Files) {
        emit selectionEdited();
    }
}

qint64 FolderModel::selectionSize() const
{
    qint64 total = 0;
    for (int row : m_selected) {
        if (row < m_items.size() && !m_items.at(row).isDir) {
            total += m_items.at(row).size;
        }
    }
    return total;
}

void FolderModel::setCurrentIndex(int row)
{
    if (row != m_current) {
        cancelArrival();
        m_current = row;
        emit currentIndexChanged();
    }
}

bool FolderModel::isSelected(int row) const
{
    return m_selected.contains(row);
}

void FolderModel::select(int row)
{
    cancelArrival();
    QSet<int> changed = m_selected;
    m_selected.clear();
    if (row >= 0 && row < m_items.size()) {
        m_selected.insert(row);
        changed.insert(row);
    }
    setRangeAnchor(row);
    setCurrentIndex(row);
    emitSelection(changed);
}

// In multiple-file mode folders are navigation targets. Highlight
// them on a single click, never count them in a batch returned as files.
bool FolderModel::selectableInBatch(int row) const
{
    return m_use != Use::PickMany || m_directoriesOnly || !isDirAt(row);
}

void FolderModel::toggle(int row)
{
    cancelArrival();
    if (row < 0 || row >= m_items.size()) {
        return;
    }
    if (m_use == Use::PickOne) {
        select(m_selected.contains(row) ? -1 : row);
        return;
    }
    if (!selectableInBatch(row)) {
        if (m_selected.contains(row)) {
            select(-1);
        }
        return;
    }
    if (m_selected.size() == 1 && !selectableInBatch(*m_selected.cbegin())) {
        select(row);
        return;
    }
    if (!m_selected.remove(row)) {
        m_selected.insert(row);
    }
    setRangeAnchor(row);
    setCurrentIndex(row);
    emitSelection({ row });
}

void FolderModel::setRangeAnchor(int row)
{
    m_anchorPath = pathAt(row);
    m_anchorHint = m_anchorPath.isEmpty() ? -1 : row;
    if (m_anchorHint >= 0) {
        m_anchorIdentity = m_items.at(row).identity;
    }
}

void FolderModel::extendSelection(int to, bool add, bool keyboard)
{
    if (to < 0 || to >= m_items.size()) {
        return;
    }
    // An insertion, a new sort order or a refresh can move the anchor.
    // Reuse the row only while it still names the original entry.
    // Before the first selection, Ctrl+arrow can establish a keyboard
    // cursor. A lost anchor must never fall back to its former row.
    if (m_anchorHint < 0 && keyboard) {
        setRangeAnchor(m_current);
    }
    int from = m_anchorHint;
    if (from >= 0 && pathAt(from) != m_anchorPath) {
        from = indexOf(m_anchorPath);
    }
    if (from < 0 || !m_items.at(from).identity.sameEntry(m_anchorIdentity)) {
        from = to;
    }
    selectRange(from, to, add);
}

void FolderModel::selectRange(int from, int to, bool add)
{
    if (m_use == Use::PickOne) {
        select(to);
        return;
    }
    cancelArrival();
    QSet<int> changed = m_selected;
    if (!add || (m_selected.size() == 1 && !selectableInBatch(*m_selected.cbegin()))) {
        m_selected.clear();
    }
    const int lo = std::max(0, std::min(from, to));
    const int hi = std::min(int(m_items.size()) - 1, std::max(from, to));
    for (int row = lo; row <= hi; ++row) {
        if (!selectableInBatch(row)) {
            continue;
        }
        m_selected.insert(row);
        changed.insert(row);
    }
    setRangeAnchor(from);
    setCurrentIndex(to);
    emitSelection(changed);
}

void FolderModel::selectRows(const QList<int>& rows, bool add)
{
    if (m_use == Use::PickOne) {
        select(rows.isEmpty() ? -1 : rows.last());
        return;
    }
    cancelArrival();
    QSet<int> changed = m_selected;
    if (!add || (m_selected.size() == 1 && !selectableInBatch(*m_selected.cbegin()))) {
        m_selected.clear();
    }
    for (int row : rows) {
        if (row >= 0 && row < m_items.size() && selectableInBatch(row)) {
            m_selected.insert(row);
            changed.insert(row);
        }
    }
    if (!add) {
        setRangeAnchor(rows.isEmpty() ? -1 : rows.first());
    }
    emitSelection(changed);
}

void FolderModel::selectAll()
{
    if (m_use == Use::PickOne) {
        return;
    }
    selectRange(0, int(m_items.size()) - 1, false);
}

void FolderModel::clearSelection()
{
    cancelArrival();
    const QSet<int> changed = m_selected;
    m_selected.clear();
    setRangeAnchor(-1);
    emitSelection(changed);
}

void FolderModel::invertSelection()
{
    if (m_use == Use::PickOne) {
        return;
    }
    cancelArrival();
    QSet<int> inverted;
    for (int row = 0; row < m_items.size(); ++row) {
        if (!m_selected.contains(row) && selectableInBatch(row)) {
            inverted.insert(row);
        }
    }
    m_selected = inverted;
    setRangeAnchor(-1);
    QSet<int> all;
    for (int row = 0; row < m_items.size(); ++row) {
        all.insert(row);
    }
    emitSelection(all);
}

QVariant FolderModel::deletionPlan(const QStringList& paths) const
{
    // Capture what was listed, never what happens to be there at click time.
    // Unknown paths stay in the report but cannot pass confirmation.
    QHash<QString, vela::files::removal::Target> wanted;
    wanted.reserve(paths.size());
    for (const auto& path : paths) {
        wanted.insert(path, { path, {} });
    }
    for (const auto& item : m_items) {
        auto it = wanted.find(item.path);
        if (it != wanted.end()) {
            it->identity = item.identity;
            if (item.trash) {
                it->record = item.trash->record;
            }
        }
    }
    vela::files::removal::Plan plan;
    plan.targets.reserve(wanted.size());
    for (const auto& path : paths) {
        if (wanted.contains(path)) {
            plan.targets.append(wanted.take(path));
        }
    }
    return QVariant::fromValue(plan);
}

// Requests may finish out of order or after a tab has been replaced.
// No QObject crosses the worker boundary. An unclaimed completion can
// refresh a directory but must never choose a row.
QString FolderModel::expectArrival()
{
    cancelArrival();
    m_arrival = QUuid::createUuid().toString(QUuid::WithoutBraces);
    return m_arrival;
}

void FolderModel::cancelArrival()
{
    m_pendingSelect.clear();
    m_arrival.clear();
    m_arrived.clear();
    m_arrivalGeneration = 0;
    m_arrivalEntry.clear();
    m_renameArrival = false;
}

void FolderModel::setArrivalsBlocked(bool blocked)
{
    if (blocked == m_arrivalsBlocked) {
        return;
    }
    m_arrivalsBlocked = blocked;
    if (!blocked && !m_arrived.isEmpty()) {
        // A modal can outlive a whole refresh. Another process can
        // change the name again before its watch event reaches us.
        m_arrivalGeneration = m_generation->load() + 1;
        scheduleRefresh();
    }
    emit arrivalsBlockedChanged();
}

void FolderModel::finishArrival()
{
    if (m_loading || m_arrived.isEmpty() || m_generation->load() < m_arrivalGeneration) {
        return;
    }
    const int row = indexOf(m_arrived);
    if (row < 0 || m_arrivalEntry != vela::files::removal::entryKey(m_items.at(row).identity)) {
        cancelArrival();
        return;
    }
    if (m_arrivalsBlocked) {
        return;
    }
    const bool rename = m_renameArrival;
    select(row);
    emit pathAppeared(row, rename);
}

void FolderModel::receiveArrival(
    const QString& path, bool rename, const QString& request, bool active, const QString& entryKey)
{
    const bool mine = !request.isEmpty() && request == m_arrival;
    if (mine) {
        m_arrival.clear();
    }
    if (QFileInfo(path).absolutePath() != m_path || !m_search.isEmpty()) {
        return;
    }
    scheduleRefresh();
    if (!mine || !active || entryKey.isEmpty()) {
        return;
    }
    // The existing row may be the item we just replaced. Only select
    // after a fresh listing and after the conflict dialog has closed.
    m_arrived = path;
    m_arrivalEntry = entryKey;
    m_arrivalGeneration = m_generation->load() + 1;
    m_renameArrival = rename;
}

void FolderModel::selectPath(const QString& path)
{
    cancelArrival();
    const int row = m_loading ? -1 : indexOf(path);
    if (row >= 0) {
        select(row);
        emit pathAppeared(row, false);
        return;
    }

    // A refresh retains its rows. Shortcuts must not act on the old
    // selection while the new location is pending or unavailable.
    // Moving just the cursor does not edit an empty selection.
    if (!m_selected.isEmpty()) {
        select(-1);
    } else {
        setRangeAnchor(-1);
        setCurrentIndex(-1);
    }
    if (m_loading) {
        m_pendingSelect = path;
    }
}

QStringList FolderModel::selectedPaths() const
{
    QList<int> rows(m_selected.cbegin(), m_selected.cend());
    std::sort(rows.begin(), rows.end());
    QStringList out;
    for (int row : rows) {
        if (row < m_items.size()) {
            out.append(m_items.at(row).path);
        }
    }
    return out;
}

QList<int> FolderModel::selectedRows() const
{
    QList<int> rows(m_selected.cbegin(), m_selected.cend());
    std::sort(rows.begin(), rows.end());
    return rows;
}

QStringList FolderModel::selectedUrls() const
{
    QStringList out;
    for (const QString& path : selectedPaths()) {
        out.append(QUrl::fromLocalFile(path).toString());
    }
    return out;
}

QString FolderModel::urlAt(int row) const
{
    return row >= 0 && row < m_items.size() ? QUrl::fromLocalFile(m_items.at(row).path).toString() : QString();
}

void FolderModel::readClipboard()
{
    QSet<QString> cut;
    const QMimeData* mime = QGuiApplication::clipboard()->mimeData();
    if (mime && mime->hasUrls()
        && (mime->data(QStringLiteral("application/x-kde-cutselection")) == "1"
            || mime->data(QStringLiteral("x-special/gnome-copied-files")).startsWith("cut"))) {
        for (const QUrl& url : mime->urls()) {
            if (url.isLocalFile()) {
                cut.insert(url.toLocalFile());
            }
        }
    }
    if (cut == m_cut) {
        return;
    }
    m_cut = cut;
    if (!m_items.isEmpty()) {
        emit dataChanged(index(0), index(int(m_items.size()) - 1), { CutRole });
    }
}

QStringList FolderModel::subfolders(const QString& path, bool hidden)
{
    QDir::Filters filters = QDir::Dirs | QDir::NoDotAndDotDot;
    if (hidden) {
        filters |= QDir::Hidden;
    }
    QStringList names = QDir(path).entryList(filters);
    QCollator collator;
    if (collator.locale() == QLocale::c()) {
        collator.setLocale(QLocale(QLocale::English));
    }
    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    std::sort(names.begin(), names.end(), collator);
    return names;
}
