// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "processlaunch.h"
#include "appmodel.h"
#include "windowiconname.h"
#include "applicationpaths.h"
#include "appsearch.h"
#include "appusage.h"
#include "desktopexec.h"
#include "knownapps.h"
#include "listdiff.h"
#include "mimeapps.h"
#include "velatool.h"
#include "../../common/steamgame.h"

#include <QBuffer>
#include <QCollator>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QLocale>
#include <QMimeDatabase>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QTextStream>
#include <QUrl>
#include <QtAlgorithms>
#include <QtDebug>

#include <algorithm>
#include <cerrno>
#include <functional>
#include <sys/stat.h>
#include <utility>

namespace {

bool anyDirectoryExists(const QStringList& paths)
{
    return std::any_of(paths.cbegin(), paths.cend(), [](const QString& path) { return QFileInfo(path).isDir(); });
}

bool isApplicationIconDirectory(const QString& path)
{
    return path.endsWith(QLatin1String("/icons/hicolor")) || path.contains(QLatin1String("/icons/hicolor/"));
}

// The escapes the Desktop Entry spec provides for string values.
QString unescape(const QString& value)
{
    QString out;
    out.reserve(value.size());
    for (qsizetype i = 0; i < value.size(); ++i) {
        const QChar c = value.at(i);
        if (c != u'\\' || i + 1 >= value.size()) {
            out.append(c);
            continue;
        }
        const QChar next = value.at(++i);
        switch (next.unicode()) {
        case 's': out.append(u' '); break;
        case 'n': out.append(u'\n'); break;
        case 't': out.append(u'\t'); break;
        case 'r': out.append(u'\r'); break;
        case '\\': out.append(u'\\'); break;
        default:
            out.append(u'\\');
            out.append(next);
            break;
        }
    }
    return out;
}

// Removes the "field codes" (%f, %U, ...) that are only needed when opening
// files.
QString cleanExec(const QString& exec)
{
    static const QRegularExpression fieldCodes(QStringLiteral("%[fFuUdDnNickvm]"));
    QString result = exec;
    result.remove(fieldCodes);
    result.replace(QStringLiteral("%%"), QStringLiteral("%"));
    return result.simplified();
}

bool listContains(const QString& list, const QString& item)
{
    const auto parts = list.split(u';', Qt::SkipEmptyParts);
    return std::any_of(parts.begin(), parts.end(), [&](const QString& part) {
        return part.compare(item, Qt::CaseInsensitive) == 0;
    });
}

// A NoDisplay entry is read too: whoever asks decides what it is good for.
bool parseDesktopEntry(QIODevice& file, const QString& path, const QStringList& localeKeys, AppModel::Entry& entry)
{
    // Each group ([Desktop Entry], [Desktop Action new-window], ...) with its
    // keys.
    QHash<QString, QHash<QString, QString>> groups;
    QString group;
    QTextStream stream(&file);
    QString line;
    while (stream.readLineInto(&line)) {
        if (line.isEmpty() || line.startsWith(u'#')) {
            continue;
        }
        if (line.startsWith(u'[')) {
            group = line.trimmed().mid(1).chopped(1);
            continue;
        }
        const qsizetype eq = line.indexOf(u'=');
        if (eq <= 0 || group.isEmpty()) {
            continue;
        }
        groups[group].insert(line.left(eq).trimmed(), line.mid(eq + 1).trimmed());
    }
    const QHash<QString, QString> values = groups.value(QStringLiteral("Desktop Entry"));

    if (values.value(QStringLiteral("Type")) != QLatin1String("Application")) {
        return false;
    }
    const auto isTrue = [&](const char* key) {
        return values.value(QLatin1String(key)).compare(QLatin1String("true"), Qt::CaseInsensitive) == 0;
    };
    if (isTrue("Hidden")) {
        return false;
    }
    const QString onlyShowIn = values.value(QStringLiteral("OnlyShowIn"));
    if (!onlyShowIn.isEmpty() && !listContains(onlyShowIn, QStringLiteral("Vela"))
        && !listContains(onlyShowIn, QStringLiteral("KDE"))) {
        return false;
    }
    if (listContains(values.value(QStringLiteral("NotShowIn")), QStringLiteral("Vela"))) {
        return false;
    }
    const QString tryExec = values.value(QStringLiteral("TryExec"));
    const QString resolvedTryExec = vela::desktopExecutable(
        tryExec, QCoreApplication::applicationDirPath());
    if (!tryExec.isEmpty() && QStandardPaths::findExecutable(resolvedTryExec).isEmpty()
        && !QFile::exists(resolvedTryExec)) {
        return false;
    }

    // The translated version first (Name[it_IT], Name[it]), then the base one.
    const auto localizedIn = [&](const QHash<QString, QString>& values, const QString& key) {
        for (const QString& locale : localeKeys) {
            const auto it = values.constFind(QStringLiteral("%1[%2]").arg(key, locale));
            if (it != values.constEnd()) {
                return unescape(*it);
            }
        }
        return unescape(values.value(key));
    };
    const auto localized = [&](const QString& key) { return localizedIn(values, key); };

    entry.name = localized(QStringLiteral("Name"));
    entry.genericName = localized(QStringLiteral("GenericName"));
    entry.comment = localized(QStringLiteral("Comment"));
    entry.keywords = localized(QStringLiteral("Keywords"));
    entry.icon = values.value(QStringLiteral("Icon"));
    entry.rawExec = unescape(values.value(QStringLiteral("Exec")));
    entry.exec = cleanExec(entry.rawExec);
    QString command;
    QStringList arguments;
    if (const DesktopExec::Parsed parsed = DesktopExec::split(entry.rawExec); parsed.ok) {
        entry.program = parsed.arguments.first().section(u'/', -1);
        command = AppSearch::commandName(parsed.arguments);
        arguments = parsed.arguments;
    }
    entry.origin = AppModel::originOf(path, arguments, values.contains(QStringLiteral("X-Flatpak")),
        values.contains(QStringLiteral("X-SnapInstanceName")));
    entry.letter = AppModel::letterOf(entry.name);
    entry.search = AppSearch::prepare(entry.name, entry.genericName, entry.keywords, entry.comment, command);
    entry.workDir = unescape(values.value(QStringLiteral("Path")));
    entry.path = path;
    // The app's actions (the jump list "tasks"), in the given order.
    for (const QString& id : values.value(QStringLiteral("Actions")).split(u';', Qt::SkipEmptyParts)) {
        const QHash<QString, QString> action = groups.value(QStringLiteral("Desktop Action ") + id);
        AppModel::Action a { id, localizedIn(action, QStringLiteral("Name")), action.value(QStringLiteral("Icon")),
            unescape(action.value(QStringLiteral("Exec"))) };
        if (!a.name.isEmpty() && !a.exec.isEmpty()) {
            entry.actions.append(a);
        }
    }
    entry.wmClass = values.value(QStringLiteral("StartupWMClass"));
    char steamApp[VELA_STEAM_APP_ID_SIZE];
    if (vela_steam_app_id(entry.rawExec.toUtf8().constData(), steamApp)) {
        entry.steamApp = QString::fromLatin1(steamApp);
    }
    entry.mimeTypes = values.value(QStringLiteral("MimeType")).split(u';', Qt::SkipEmptyParts);
    entry.terminal = isTrue("Terminal");
    entry.noDisplay = isTrue("NoDisplay");
    const auto categories = values.value(QStringLiteral("Categories")).split(u';', Qt::SkipEmptyParts);
    const auto has = [&categories](const char* category) {
        return categories.contains(QLatin1String(category), Qt::CaseInsensitive);
    };
    entry.terminalEmulator = has("TerminalEmulator");
    // Specific roles come before broad categories. A text editor is often
    // also a Utility, and a mail client often also belongs to Network.
    using Group = AppModel::OrbitGroup;
    static constexpr struct {
        const char* category;
        Group group;
    } roles[] = {
        { "Music", Group::Media },
        { "Audio", Group::Media },
        { "Photography", Group::Media },
        { "Graphics", Group::Media },
        { "Video", Group::Media },
        { "AudioVideo", Group::Media },
        { "Game", Group::Media },
        { "TextEditor", Group::Work },
        { "RevisionControl", Group::Work },
        { "Database", Group::Work },
        { "WordProcessor", Group::Work },
        { "Spreadsheet", Group::Work },
        { "Email", Group::Work },
        { "Settings", Group::System },
        { "TerminalEmulator", Group::System },
        { "FileManager", Group::System },
        { "Monitor", Group::System },
        { "PackageManager", Group::System },
        { "Development", Group::Work },
        { "Office", Group::Work },
        { "Education", Group::Work },
        { "Network", Group::Work },
        { "System", Group::System },
        { "Utility", Group::System },
    };
    for (const auto& role : roles) {
        if (has(role.category)) {
            entry.orbitGroup = role.group;
            break;
        }
        ++entry.orbitPriority;
    }
    return !entry.name.isEmpty() && !entry.exec.isEmpty();
}

bool parseDesktopFile(const QString& path, const QStringList& localeKeys, AppModel::Entry& entry)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly | QIODevice::Text) && parseDesktopEntry(file, path, localeKeys, entry)
        && !entry.noDisplay;
}

QString taskbarLauncherDirectory()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/taskbar-launchers");
}

bool parseTaskbarLauncher(QIODevice& file, const QString& path, AppModel::Entry& entry)
{
    const QString locale = QLocale().name();
    return parseDesktopEntry(file, path, { locale, locale.section(u'_', 0, 0) }, entry) && !entry.program.isEmpty();
}

} // namespace

AppModel::AppModel(QObject* parent)
    : QAbstractListModel(parent)
{
    m_reloadTimer.setSingleShot(true);
    m_reloadTimer.setInterval(250);
    connect(&m_reloadTimer, &QTimer::timeout, this, &AppModel::reload);
    m_watchRetryTimer.setSingleShot(true);
    m_watchRetryTimer.setInterval(10000);
    connect(&m_watchRetryTimer, &QTimer::timeout, this, &AppModel::reload);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this](const QString& path) {
        const auto children = m_watchedChildren.constFind(path);
        if (children != m_watchedChildren.cend()) {
            // Until the scan updates the stored identities, every unrelated
            // write in a busy XDG_DATA_HOME could postpone it again.
            if (m_reloadTimer.isActive()
                || (m_watcher.directories().contains(path) && !watchedChildChanged(*children))) {
                return;
            }
        }
        if (isApplicationIconDirectory(path)) {
            m_iconThemeChanged = true;
        }
        m_reloadTimer.start();
    });
    // Changing Name= or Hidden= in place need not generate directoryChanged.
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, [this] { m_reloadTimer.start(); });
}

void AppModel::addDirectoryWatch(const QString& path)
{
    // Sample before attaching. If the directory is swapped during the
    // first scan, updateWatchPaths must compare against the original inode.
    struct stat st { };
    if (::stat(QFile::encodeName(path).constData(), &st) == 0 && S_ISDIR(st.st_mode) && m_watcher.addPath(path)) {
        m_watchIds.insert(path, { st.st_dev, st.st_ino });
    } else {
        // Even if addPaths succeeds later, the scan could have missed a
        // change in the meantime. Use the slow retry for persistent errors.
        m_watchRetryTimer.start();
    }
}

bool AppModel::watchedChildChanged(const QSet<QString>& children) const
{
    for (const QString& child : children) {
        const auto previous = m_watchIds.constFind(child);
        struct stat st { };
        if (::stat(QFile::encodeName(child).constData(), &st) == 0 && S_ISDIR(st.st_mode)) {
            if (previous == m_watchIds.cend() || previous->first != st.st_dev || previous->second != st.st_ino) {
                return true;
            }
        } else if (previous != m_watchIds.cend()) {
            return true;
        }
    }
    return false;
}

void AppModel::updateWatchPaths(const QStringList& directories, WatchPaths wanted, const QStringList& iconThemes)
{
    QSet<QString> watchDirs;
    m_watchedChildren.clear();
    const QStringList active = m_watcher.directories();
    const QSet<QString> activeDirs(active.cbegin(), active.cend());
    const auto watchBeforeListing = [&](const QString& path) {
        if (!activeDirs.contains(path)) {
            addDirectoryWatch(path);
        }
    };
    // Replacing icons/ or a symlink to it can leave all the watched
    // descendants alive. Attach to both parents before scanning hicolor.
    QStringList missingParents;
    const auto watchParent = [&](const QString& parent, const QString& child) {
        if (!QFileInfo(parent).isDir()) {
            missingParents.append(parent);
            return;
        }
        if (!m_watchedChildren.contains(parent)) {
            watchBeforeListing(parent);
        }
        m_watchedChildren[parent].insert(child);
    };
    for (const QString& theme : iconThemes) {
        if (!theme.endsWith(QLatin1String("/exports/share/icons/hicolor"))) {
            const QString icons = QFileInfo(theme).absolutePath();
            watchParent(QFileInfo(icons).absolutePath(), icons);
            watchParent(icons, theme);
            continue;
        }
        // Flatpak can also replace exports/share with all of its launchers.
        QString parent = theme;
        for (int i = 0; i < 3; ++i) { // icons, share, exports
            parent = QFileInfo(parent).absolutePath();
            if (QFileInfo(parent).isDir()) {
                watchDirs.insert(parent);
                watchBeforeListing(parent);
            }
        }
    }
    const QStringList roots = directories + iconThemes;
    for (const QString& directory : roots) {
        const QString root = QDir::cleanPath(directory);
        const QFileInfo rootInfo(root);
        if (rootInfo.isSymLink()) {
            // Linux inotify follows symlinks. The lexical path can remain
            // unchanged while the watched inode switches to a new target.
            // Watch the link's parent to receive the replacement event.
            watchDirs.insert(rootInfo.absolutePath());
        }
        QString existing = root;
        QString child;
        // Some XDG application directories don't exist until the first app
        // is installed (notably per-user apps and Flatpak exports). Watching
        // the closest existing ancestor detects their creation.
        while (!QFileInfo(existing).isDir()) {
            const QString parent = QFileInfo(existing).absolutePath();
            if (parent == existing) {
                break;
            }
            child = existing;
            existing = parent;
        }
        if (!QFileInfo(existing).isDir()) {
            continue;
        }
        if (existing != root) {
            m_watchedChildren[existing].insert(child);
            continue;
        }
        watchDirs.insert(root);
        if (iconThemes.contains(root)) {
            // Only hicolor/<size>/apps (including scalable). Watch the size
            // too so that an apps directory created later is discovered.
            watchBeforeListing(root);
            QDirIterator sizes(root, QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
            while (sizes.hasNext()) {
                const QString size = sizes.next();
                watchDirs.insert(size);
                watchBeforeListing(size);
                const QString apps = size + QStringLiteral("/apps");
                if (QFileInfo(apps).isDir()) {
                    watchDirs.insert(apps);
                }
            }
            continue;
        }
        // QFileSystemWatcher isn't recursive. Watch every subdirectory so
        // that new desktop files in nested application folders are detected.
        QDirIterator subdirs(root, QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks,
            QDirIterator::Subdirectories);
        while (subdirs.hasNext()) {
            watchDirs.insert(subdirs.next());
        }
    }
    // A directory that also holds launchers or a symlink must always notify.
    m_watchedChildren.removeIf([&watchDirs](auto it) { return watchDirs.contains(it.key()); });
    for (auto it = m_watchedChildren.cbegin(); it != m_watchedChildren.cend(); ++it) {
        watchDirs.insert(it.key());
    }
    QSet<QString> failedPaths;
    for (const QString& dir : std::as_const(watchDirs)) {
        struct stat st { };
        if (::stat(QFile::encodeName(dir).constData(), &st) != 0) {
            if (errno == ENOENT || errno == ENOTDIR) {
                m_reloadTimer.start(); // Removed while walking the directories.
            } else {
                // A parent may be readable but lack search permission.
                // Retry persistent errors at the same rate as failed watches.
                failedPaths.insert(dir);
            }
        } else if (S_ISDIR(st.st_mode)) {
            wanted.insert(dir, { st.st_dev, st.st_ino });
        }
    }

    // A watcher stays on its original inode, even if a link or any of its
    // parents now points elsewhere. Only replace the affected watches.
    const QStringList watchedPaths = m_watcher.directories() + m_watcher.files();
    QSet<QString> watched;
    QStringList remove;
    for (const QString& path : watchedPaths) {
        const auto next = wanted.constFind(path);
        const auto previous = m_watchIds.constFind(path);
        const bool replaced = next != wanted.cend() && (previous == m_watchIds.cend() || *previous != *next);
        if (next == wanted.cend() || replaced) {
            remove.append(path);
            if (replaced) {
                // Changes after enumeration still went to the old inode's
                // watch. Verify once with all replacement watches attached.
                m_reloadTimer.start();
            }
            if (isApplicationIconDirectory(path)) {
                m_iconThemeChanged = true;
            }
        } else {
            watched.insert(path);
        }
    }
    if (!remove.isEmpty()) {
        m_watcher.removePaths(remove);
    }
    QStringList add;
    for (auto it = wanted.cbegin(); it != wanted.cend(); ++it) {
        const QString& path = it.key();
        if (!watched.contains(path)) {
            add.append(path);
        }
    }
    m_watchIds = std::move(wanted);
    // addPaths() reports rejected paths rather than throwing. A retry reload
    // also discovers installs that occurred while a required watch was absent.
    const QStringList failed = add.isEmpty() ? QStringList() : m_watcher.addPaths(add);
    // A complete tree can appear between checking its parents and listing
    // its roots. Revisit it even if no ancestor watch saw the creation.
    if (anyDirectoryExists(missingParents)
        || (!add.isEmpty()
            && std::any_of(m_watchedChildren.cbegin(), m_watchedChildren.cend(),
                [this](const auto& children) { return watchedChildChanged(children); }))) {
        m_reloadTimer.start();
    }
    for (const QString& path : failed) {
        failedPaths.insert(path);
    }
    // The first icon can create the whole theme, or arrive while a failed
    // watch is waiting for its retry. Qt may already have cached a miss.
    if (m_catalogRevision > 0 && !m_iconThemeChanged) {
        m_iconThemeChanged = std::any_of(watchDirs.cbegin(), watchDirs.cend(), [&](const QString& path) {
            return !activeDirs.contains(path) && !failedPaths.contains(path) && isApplicationIconDirectory(path);
        });
    }
    if (failedPaths != m_failedWatchPaths) {
        if (!failedPaths.isEmpty()) {
            const QString paths = qJoin(failedPaths.cbegin(), failedPaths.cend(), QString(), QStringLiteral(", "));
            qWarning().noquote() << "vela-shell: cannot watch application paths:" << paths;
        }
        m_failedWatchPaths = std::move(failedPaths);
    }
    if (!m_failedWatchPaths.isEmpty()) {
        m_watchRetryTimer.start();
    }
}

void AppModel::ensureLoaded()
{
    if (!m_loaded) {
        reload();
    }
}

void AppModel::reload()
{
    m_watchRetryTimer.stop();
    m_loaded = true;
    QElapsedTimer timer;
    timer.start();

    const QString localeName = QLocale().name(); // such as it_IT
    QStringList localeKeys { localeName };
    if (const qsizetype underscore = localeName.indexOf(u'_'); underscore > 0) {
        localeKeys << localeName.left(underscore);
    }

    // The directories are in priority order: the first occurrence of an id
    // wins (such as ~/.local/share/applications overriding /usr/share/...).
    QList<Entry> entries;
    QList<Entry> noDisplayOpeners;
    QSet<QString> seen;
    WatchPaths desktopFiles;
    QStringList dirs;
    QStringList iconThemes;
    QStringList missingExports;
    const QStringList locations = vela::applicationDataLocations();
    for (const QString& data : locations) {
        const QString dir = QDir(data).filePath(QStringLiteral("applications"));
        dirs.append(dir);
        // A package can install icons after its launcher, or replace the
        // hicolor cache while Qt still has the old index open.
        iconThemes.append(QDir(data).filePath(QStringLiteral("icons/hicolor")));
        if (data.endsWith(QLatin1String("/exports/share"))) {
            if (!QFileInfo(dir).isDir()) {
                missingExports.append(dir);
                continue;
            }
            // An installer may still be filling this new directory. Attach
            // before listing it. updateWatchPaths retries a failed watch.
            if (!m_watcher.directories().contains(dir)) {
                addDirectoryWatch(dir);
            }
        }
        QDirIterator it(dir, { QStringLiteral("*.desktop") }, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString path = it.next();
            // The id includes the subdirectories joined by '-' (Desktop Entry
            // spec).
            QString id = path.sliced(dir.size() + 1);
            id.replace(u'/', u'-');
            if (seen.contains(id)) {
                continue;
            }
            seen.insert(id); // even if hidden: a local copy can hide the system one
            // Use the file we parse. Resolving every component of every
            // deployment link a second time is expensive on large catalogues.
            QFile file(path);
            const bool opened = file.open(QIODevice::ReadOnly | QIODevice::Text);
            struct stat st { };
            if (opened && ::fstat(file.handle(), &st) == 0) {
                desktopFiles.insert(path, { st.st_dev, st.st_ino });
            } else {
                // Keep watching for permission and other metadata changes.
                desktopFiles.insert(path, {});
            }
            Entry entry;
            if (opened && parseDesktopEntry(file, path, localeKeys, entry)) {
                entry.id = id;
                if (!entry.noDisplay) {
                    entries.append(std::move(entry));
                } else if (!entry.mimeTypes.isEmpty()) {
                    noDisplayOpeners.append(std::move(entry));
                }
            }
        }
    }

    updateWatchPaths(dirs, std::move(desktopFiles), iconThemes);
    if (anyDirectoryExists(missingExports)) {
        m_reloadTimer.start(); // Created during the scan, before the watch.
    }
    QStringList iconPaths;
    for (const QString& theme : std::as_const(iconThemes)) {
        // applyIconTheme already supplies native XDG paths in priority order.
        if (!theme.endsWith(QLatin1String("/exports/share/icons/hicolor"))) {
            continue;
        }
        const QFileInfo info(theme);
        if (info.isDir()) {
            iconPaths.append(info.absolutePath());
        }
    }
    if (m_iconThemeChanged || iconPaths != m_applicationIconPaths) {
        m_iconThemeChanged = false;
        m_applicationIconPaths = std::move(iconPaths);
        emit applicationIconPathsChanged(m_applicationIconPaths);
    }

    QCollator collator;
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    collator.setNumericMode(true);
    // By letter first, then by name: the collator may sort a letter apart
    // from the one it is listed under (Swedish puts "å" after "z", under
    // A here), and each letter must stay one group. "#" first, "…" last.
    const auto rank = [](const QString& letter) {
        return letter == QLatin1String("#") ? 0 : letter == QStringLiteral("…") ? 2 : 1;
    };
    const auto byName = [&](const Entry& a, const Entry& b) {
        if (a.letter != b.letter) {
            const int ra = rank(a.letter);
            const int rb = rank(b.letter);
            if (ra != rb) {
                return ra < rb;
            }
            if (const int byLetter = collator.compare(a.letter, b.letter); byLetter != 0) {
                return byLetter < 0;
            }
        }
        return collator.compare(a.name, b.name) < 0;
    };
    std::sort(entries.begin(), entries.end(), byName);
    std::sort(noDisplayOpeners.begin(), noDisplayOpeners.end(), byName);

    const int previousCount = count();
    beginResetModel();
    m_all = std::move(entries);
    m_noDisplayOpeners = std::move(noDisplayOpeners);
    loadTaskbarLaunchers();
    updateRanks();
    updateSecondLines();
    const bool letterDropped = dropVanishedLetter();
    m_visible = filteredIndices(&m_visibleTiers);
    endResetModel();
    if (letterDropped) {
        emit letterChanged();
    }
    if (previousCount != count()) {
        emit countChanged();
    }
    // Uninstalled apps leave the usage; not on an empty catalogue, which
    // more likely means unreadable directories than no apps at all. New ones
    // are labelled (§5.6).
    if (!m_all.isEmpty()) {
        QSet<QString> installed;
        for (const Entry& e : std::as_const(m_all)) {
            installed.insert(e.id);
        }
        if (m_usage) {
            m_usage->keepOnly(installed);
        }
        if (m_known) {
            m_known->update(installed);
        }
    }
    emit lettersChanged();
    ++m_catalogRevision;
    emit catalogRevisionChanged();

    qInfo("vela-shell: %lld applicazioni caricate in %lld ms",
        static_cast<long long>(m_all.size()), static_cast<long long>(timer.elapsed()));
}

void AppModel::setQuery(const QString& query)
{
    if (query == m_query) {
        return;
    }
    m_query = query;
    emit queryChanged();
    applyFilter();
}

QList<int> AppModel::filteredIndices(QList<int>* tiers) const
{
    const QString q = m_query.trimmed();
    QList<int> visible;
    if (tiers) {
        tiers->clear();
    }

    if (q.isEmpty()) {
        visible.reserve(m_all.size());
        for (int i = 0; i < m_all.size(); ++i) {
            const Entry& e = m_all.at(i);
            if (!m_hidden.contains(e.id) && (m_letter.isEmpty() || e.letter == m_letter)) {
                visible.append(i);
            }
        }
    } else {
        // By tier (docs/start-menu.md §4.1), then by use (§4.2), then by
        // name: m_all is sorted by name and the sort is stable.
        const AppSearch::Query query(q);
        struct Match {
            int tier;
            double rank;
            int index;
        };
        QList<Match> matches;
        for (int i = 0; i < m_all.size(); ++i) {
            if (m_hidden.contains(m_all.at(i).id)) {
                continue; // hidden from Start, search included (§5.4)
            }
            if (const int tier = AppSearch::tier(m_all.at(i).search, query); tier != AppSearch::NoMatch) {
                matches.append({ tier, m_rank.value(i), i });
            }
        }
        std::stable_sort(matches.begin(), matches.end(),
            [](const Match& a, const Match& b) { return a.tier != b.tier ? a.tier < b.tier : a.rank > b.rank; });
        visible.reserve(matches.size());
        for (const Match& match : std::as_const(matches)) {
            visible.append(match.index);
        }
        if (tiers) {
            tiers->clear();
            tiers->reserve(matches.size());
            for (const Match& match : std::as_const(matches)) {
                tiers->append(match.tier);
            }
        }
    }

    return visible;
}

void AppModel::applyFilter(bool catalogue)
{
    const bool letterDropped = dropVanishedLetter();
    QList<int> tiers;
    QList<int> visible = filteredIndices(&tiers);
    m_visibleTiers = std::move(tiers);
    if (visible == m_visible) {
        // A letter chosen keeps the rows, but another letter may have gone
        // or come back (an app hidden or shown): the alphabet follows.
        if (catalogue && m_query.trimmed().isEmpty()) {
            emit lettersChanged();
        }
        if (letterDropped) {
            emit letterChanged();
        }
        return;
    }
    const int previousCount = count();
    // Rows that stay keep their delegates (docs/start-menu.md §9.2); past
    // this many steps a reset costs less than the signals.
    constexpr int maxSteps = 32;
    QList<ListDiff::Step> steps;
    if (!ListDiff::plan(m_visible, visible, steps, maxSteps)) {
        beginResetModel();
        m_visible = std::move(visible);
        endResetModel();
    } else {
        for (const ListDiff::Step& step : std::as_const(steps)) {
            switch (step.kind) {
            case ListDiff::Step::Remove:
                beginRemoveRows({}, step.first, step.last);
                m_visible.remove(step.first, step.last - step.first + 1);
                endRemoveRows();
                break;
            case ListDiff::Step::Insert:
                beginInsertRows({}, step.first, step.last);
                m_visible.insert(step.first, step.last - step.first + 1, 0);
                std::copy(
                    visible.cbegin() + step.first, visible.cbegin() + step.last + 1, m_visible.begin() + step.first);
                endInsertRows();
                break;
            case ListDiff::Step::Move:
                beginMoveRows({}, step.first, step.first, {}, step.last);
                m_visible.move(step.first, step.last);
                endMoveRows();
                break;
            }
        }
        Q_ASSERT(m_visible == visible);
    }
    if (count() != previousCount) {
        emit countChanged();
    }
    if (catalogue && m_query.trimmed().isEmpty()) {
        // "All apps" changed (an app hidden or shown): the letters shown
        // and the alphabet follow.
        refreshRows({ FirstOfLetterRole });
        emit lettersChanged();
    }
    if (letterDropped) {
        emit letterChanged();
    }
}

void AppModel::refreshRows(const QList<int>& roles)
{
    if (!m_visible.isEmpty()) {
        emit dataChanged(index(0), index(int(m_visible.size()) - 1), roles);
    }
}

int AppModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : count();
}

QVariant AppModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_visible.size()) {
        return {};
    }
    const Entry& e = m_all.at(m_visible.at(index.row()));
    switch (role) {
    case IdRole: return e.id;
    case Qt::DisplayRole:
    case NameRole: return e.name;
    case IconRole: return e.icon;
    case CommentRole: return e.comment.isEmpty() ? e.genericName : e.comment;
    case LetterRole: return e.letter;
    case FirstOfLetterRole: return index.row() == 0 || m_all.at(m_visible.at(index.row() - 1)).letter != e.letter;
    case SecondLineRole: return e.secondLine;
    case NewRole: return m_known && m_known->isNew(e.id);
    default: return {};
    }
}

QHash<int, QByteArray> AppModel::roleNames() const
{
    return {
        { IdRole, "appId" },
        { NameRole, "name" },
        { IconRole, "iconName" },
        { CommentRole, "comment" },
        { LetterRole, "letter" },
        { FirstOfLetterRole, "firstOfLetter" },
        { SecondLineRole, "secondLine" },
        { NewRole, "isNew" },
    };
}

QString AppModel::letterOf(const QString& name)
{
    // From the first letter or digit, as the collator sorts it ("[Beta]
    // App" with the B's).
    QString trimmed = name.trimmed();
    const qsizetype start = std::find_if(trimmed.cbegin(), trimmed.cend(), [](QChar c) {
        return c.isLetterOrNumber() || c.isSurrogate();
    }) - trimmed.cbegin();
    trimmed.remove(0, start);
    if (trimmed.isEmpty()) {
        return QStringLiteral("#");
    }
    // The first character, whole (a surrogate pair), without its accents.
    const QString folded = AppSearch::fold(QStringView(trimmed).first(trimmed.front().isHighSurrogate() ? 2 : 1));
    const QList<uint> code = folded.toUcs4();
    if (code.isEmpty() || !QChar::isLetter(code.front())) {
        return QStringLiteral("#");
    }
    const char32_t c = code.front();
    const char32_t upper = QChar::toUpper(c);
    // Folded, a letter with case is lower: "é" -> "E", "ж" -> "Ж".
    if (upper == c) {
        return QStringLiteral("…");
    }
    return QString::fromUcs4(&upper, 1);
}

QString AppModel::originOf(const QString& path, const QStringList& arguments, bool flatpakKey, bool snapKey)
{
    const QString program = arguments.value(0).section(u'/', -1);
    const auto runs = [&](const char* tool) {
        return program == QLatin1String(tool) && arguments.value(1) == QLatin1String("run");
    };
    if (flatpakKey || path.contains(QLatin1String("/flatpak/exports/")) || runs("flatpak")) {
        return QStringLiteral("Flatpak");
    }
    if (snapKey || path.contains(QLatin1String("/snapd/desktop/")) || runs("snap")
        || arguments.value(0).startsWith(QLatin1String("/snap/bin/"))) {
        return QStringLiteral("Snap");
    }
    if (program.endsWith(QLatin1String(".appimage"), Qt::CaseInsensitive)) {
        return QStringLiteral("AppImage");
    }
    // A browser started on a site as an app (Chromium's and Edge's web apps).
    if (std::any_of(arguments.cbegin(), arguments.cend(), [](const QString& a) {
            return a.startsWith(QLatin1String("--app=")) || a.startsWith(QLatin1String("--app-id="));
        })) {
        return QCoreApplication::translate("AppModel", "Web app");
    }
    return {};
}

void AppModel::updateSecondLines()
{
    // The visible apps by name, folded: those that share one get a line.
    QHash<QString, QList<int>> byName;
    for (int i = 0; i < m_all.size(); ++i) {
        m_all[i].secondLine.clear();
        if (!m_hidden.contains(m_all.at(i).id)) {
            byName[m_all.at(i).search.name].append(i);
        }
    }
    // The first of these that tells them all apart; the desktop id always
    // does.
    constexpr int idField = 3;
    const auto field = [](const Entry& e, int which) -> const QString& {
        switch (which) {
        case 0: return e.genericName;
        case 1: return e.origin;
        case 2: return e.search.command;
        default: return e.id;
        }
    };
    for (const QList<int>& same : std::as_const(byName)) {
        if (same.size() < 2) {
            continue;
        }
        int chosen = idField;
        for (int which = 0; which < idField; ++which) {
            QSet<QString> values;
            for (const int i : same) {
                values.insert(field(m_all.at(i), which));
            }
            if (values.size() == same.size()) {
                chosen = which;
                break;
            }
        }
        for (const int i : same) {
            m_all[i].secondLine = field(m_all.at(i), chosen);
        }
    }
}

void AppModel::setHidden(const QStringList& ids)
{
    QSet<QString> hidden(ids.cbegin(), ids.cend());
    if (hidden == m_hidden) {
        return;
    }
    m_hidden = std::move(hidden);
    updateSecondLines();
    applyFilter();
    refreshRows({ SecondLineRole });
    ++m_catalogRevision; // the pins follow (entry() and isHidden() aren't observable)
    emit catalogRevisionChanged();
}

void AppModel::setKnownApps(KnownApps* known)
{
    if (m_known) {
        disconnect(m_known, nullptr, this, nullptr);
    }
    m_known = known;
    if (m_known) {
        connect(m_known, &KnownApps::changed, this, [this] {
            refreshRows({ NewRole });
            emit lettersChanged();
        });
    }
}

void AppModel::startOpened()
{
    if (m_known) {
        m_known->startOpened();
    }
}

QVariantList AppModel::letters() const
{
    if (!m_query.trimmed().isEmpty()) {
        return {};
    }
    struct Letter {
        QString letter;
        bool isNew = false;
    };
    // From all apps, not the rows: a letter chosen keeps the others.
    QList<Letter> letters;
    for (const Entry& e : std::as_const(m_all)) {
        if (m_hidden.contains(e.id)) {
            continue;
        }
        if (letters.isEmpty() || letters.last().letter != e.letter) {
            letters.append({ e.letter, false });
        }
        if (m_known && m_known->isNew(e.id)) {
            letters.last().isNew = true;
        }
    }
    QVariantList out;
    out.reserve(letters.size());
    for (const Letter& l : std::as_const(letters)) {
        out.append(QVariantMap { { QStringLiteral("letter"), l.letter }, { QStringLiteral("isNew"), l.isNew } });
    }
    return out;
}

void AppModel::setLetter(const QString& letter)
{
    if (letter == m_letter || (!letter.isEmpty() && !hasLetter(letter))) {
        return;
    }
    m_letter = letter;
    applyFilter(false);
    emit letterChanged();
}

bool AppModel::hasLetter(const QString& letter) const
{
    return std::any_of(
        m_all.cbegin(), m_all.cend(), [&](const Entry& e) { return e.letter == letter && !m_hidden.contains(e.id); });
}

bool AppModel::dropVanishedLetter()
{
    if (m_letter.isEmpty() || hasLetter(m_letter)) {
        return false;
    }
    m_letter.clear();
    return true;
}

int AppModel::rowForLetter(const QString& letter) const
{
    if (!m_query.trimmed().isEmpty()) {
        return -1;
    }
    for (int row = 0; row < m_visible.size(); ++row) {
        if (m_all.at(m_visible.at(row)).letter == letter) {
            return row;
        }
    }
    return -1;
}

void AppModel::setUsage(AppUsage* usage)
{
    if (m_usage) {
        disconnect(m_usage, nullptr, this, nullptr);
    }
    m_usage = usage;
    if (m_usage) {
        connect(m_usage, &AppUsage::changed, this, [this] {
            updateRanks();
            if (!m_query.trimmed().isEmpty()) {
                applyFilter();
            }
        });
    }
    updateRanks();
    applyFilter();
}

void AppModel::updateRanks()
{
    m_rank.clear();
    if (!m_usage) {
        return;
    }
    m_rank.reserve(m_all.size());
    for (const Entry& e : std::as_const(m_all)) {
        m_rank.append(m_usage->rank(e.id));
    }
}

void AppModel::noteLaunch(const QString& id) const
{
    if (!std::any_of(m_all.cbegin(), m_all.cend(), [&id](const Entry& e) { return e.id == id; })) {
        return;
    }
    if (m_usage) {
        m_usage->record(id);
    }
    if (m_known) {
        m_known->launched(id); // no longer new
    }
}

bool AppModel::launch(int row)
{
    return row >= 0 && row < m_visible.size() && launchId(m_all.at(m_visible.at(row)).id);
}

bool AppModel::launchId(const QString& id)
{
    const Entry* e = find(id);
    if (!e || !launchEntry(*e)) {
        return false;
    }
    const QString name = e->name;
    noteLaunch(id);
    emit launchStarted(name);
    return true;
}

QVariantMap AppModel::entry(const QString& id) const
{
    if (const Entry* e = find(id)) {
        return { { QStringLiteral("name"), e->name }, { QStringLiteral("iconName"), e->icon },
            { QStringLiteral("secondLine"), e->secondLine } };
    }
    return {};
}

QVariantList AppModel::orbitApps(const QString& group) const
{
    OrbitGroup requested;
    if (group == QLatin1String("media")) {
        requested = OrbitGroup::Media;
    } else if (group == QLatin1String("work")) {
        requested = OrbitGroup::Work;
    } else if (group == QLatin1String("system")) {
        requested = OrbitGroup::System;
    } else {
        return {};
    }
    QList<int> candidates;
    for (int i = 0; i < m_all.size(); ++i) {
        const Entry& app = m_all.at(i);
        if (app.orbitGroup != requested || app.noDisplay || m_hidden.contains(app.id)) continue;
        candidates.append(i);
    }
    // Within a role prefer the user's most used app, with catalogue order
    // as the tie-breaker. Fill vacancies with the remaining alternatives.
    std::stable_sort(candidates.begin(), candidates.end(), [this](int a, int b) {
        const int first = m_all.at(a).orbitPriority;
        const int second = m_all.at(b).orbitPriority;
        return first != second ? first < second : m_rank.value(a) > m_rank.value(b);
    });
    QList<int> chosen;
    int last = -1;
    for (int i : std::as_const(candidates)) {
        const int priority = m_all.at(i).orbitPriority;
        if (priority != last) chosen.append(i);
        last = priority;
        if (chosen.size() == 6) break;
    }
    for (int i : std::as_const(candidates)) {
        if (chosen.size() == 6) break;
        if (!chosen.contains(i)) chosen.append(i);
    }
    QVariantList entries;
    for (int i : std::as_const(chosen)) {
        const Entry& app = m_all.at(i);
        entries.append(QVariantMap { { QStringLiteral("id"), app.id }, { QStringLiteral("name"), app.name },
            { QStringLiteral("iconName"), app.icon }, { QStringLiteral("secondLine"), app.secondLine } });
    }
    return entries;
}

// Hints for a manual drop, based entirely on the catalog already in
// memory. The receiving window still decides what it can accept.
QString AppModel::relayTarget(const QString& appId, bool files) const
{
    const auto* app = findOpener(findDesktopId(appId));
    if (!app) return {};
    const auto& types = app->mimeTypes;
    if (files && types.contains(QStringLiteral("x-scheme-handler/mailto"))) return QStringLiteral("attach");
    if (files && types.contains(QStringLiteral("inode/directory"))) return QStringLiteral("copy");
    if (types.contains(QStringLiteral("text/plain"))) return files ? QStringLiteral("open") : QStringLiteral("insert");
    return {};
}

QString AppModel::findDesktopId(const QString& appId) const
{
    if (appId.isEmpty()) {
        return {};
    }
    const auto baseId = [](const Entry& e) { return e.id.chopped(8); }; // without ".desktop"
    const auto program = [](const Entry& e) { return e.program; };
    // From the most reliable rule to the roughest. Modern apps use their
    // .desktop file name as app_id.
    const std::function<bool(const Entry&)> rules[] = {
        [&](const Entry& e) { return baseId(e).compare(appId, Qt::CaseInsensitive) == 0; },
        [&](const Entry& e) { return e.wmClass.compare(appId, Qt::CaseInsensitive) == 0; },
        [&](const Entry& e) { return e.steamApp.compare(appId, Qt::CaseInsensitive) == 0; },
        [&](const Entry& e) { return baseId(e).section(u'.', -1).compare(appId, Qt::CaseInsensitive) == 0; },
        [&](const Entry& e) { return program(e).compare(appId, Qt::CaseInsensitive) == 0; },
    };
    // Rule by rule over both sets: an imported launcher's exact rule wins over
    // an installed app's rougher one; on the same rule, the installed app.
    for (const auto& matches : rules) {
        for (const Entry& e : m_all) {
            if (matches(e)) {
                return e.id;
            }
        }
        for (const Entry& e : m_taskbarLaunchers) {
            if (matches(e)) {
                return e.id;
            }
        }
    }
    return {};
}

QString AppModel::iconForAppId(const QString& appId) const
{
    const QString desktopId = findDesktopId(appId);
    const QString icon = desktopId.isEmpty() ? QString() : entry(desktopId).value(QStringLiteral("iconName")).toString();
    return icon.isEmpty() ? windowThemeName(appId) : icon;
}

const AppModel::Entry* AppModel::find(const QString& id) const
{
    for (const Entry& e : m_all) {
        if (e.id == id) {
            return &e;
        }
    }
    const auto launcher = m_taskbarLaunchers.constFind(id);
    return launcher == m_taskbarLaunchers.cend() ? nullptr : &launcher.value();
}

const AppModel::Entry* AppModel::findOpener(const QString& id) const
{
    if (const Entry* e = find(id)) {
        return e;
    }
    const auto it = std::find_if(
        m_noDisplayOpeners.cbegin(), m_noDisplayOpeners.cend(), [&id](const Entry& e) { return e.id == id; });
    return it == m_noDisplayOpeners.cend() ? nullptr : &*it;
}

QList<const AppModel::Entry*> AppModel::openers() const
{
    QList<const Entry*> out;
    out.reserve(m_all.size() + m_noDisplayOpeners.size());
    for (const QList<Entry>* list : { &m_all, &m_noDisplayOpeners }) {
        for (const Entry& e : *list) {
            out.append(&e);
        }
    }
    return out;
}

QVariantList AppModel::actions(const QString& id) const
{
    QVariantList out;
    if (const Entry* e = find(id)) {
        for (const Action& a : e->actions) {
            out.append(QVariantMap { { QStringLiteral("id"), a.id }, { QStringLiteral("name"), a.name },
                { QStringLiteral("icon"), a.icon.isEmpty() ? e->icon : a.icon } });
        }
    }
    return out;
}

bool AppModel::launchAction(const QString& id, const QString& actionId)
{
    const Entry* e = find(id);
    if (!e) {
        return false;
    }
    for (const Action& a : e->actions) {
        if (a.id == actionId) {
            Entry copy = *e;
            copy.rawExec = a.exec;
            if (!launchEntry(copy)) {
                return false;
            }
            noteLaunch(id);
            return true;
        }
    }
    return false;
}

bool AppModel::launchWithFile(const QString& id, const QString& url)
{
    const Entry* e = findOpener(id);
    if (!e) {
        return false;
    }
    // The file takes the place of the field codes (%f, %u...); if the app has
    // none, it goes at the end of the arguments (see launchEntry).
    if (!launchEntry(*e, { QUrl(url) })) {
        return false;
    }
    noteLaunch(id);
    return true;
}

// The default app for a file type, from mimeapps.list (mimeapps.h).
QString defaultAppFor(const QString& mime)
{
    return MimeApps::defaultFor(mime);
}

QVariantList AppModel::allApps() const
{
    QVariantList out;
    for (const Entry& entry : m_all) {
        out.append(QVariantMap { { QStringLiteral("id"), entry.id }, { QStringLiteral("name"), entry.name },
            { QStringLiteral("icon"), entry.icon } });
    }
    return out;
}

QStringList AppModel::search(const QString& text) const
{
    const AppSearch::Query query(text);
    QList<std::pair<int, QString>> found;
    const QList<const Entry*> all = openers();
    for (const Entry* entry : all) {
        const int tier = query.isEmpty() ? AppSearch::ExactName : AppSearch::tier(entry->search, query);
        if (tier != AppSearch::NoMatch && tier <= AppSearch::TagPrefix) {
            found.append({ tier, entry->id });
        }
    }
    std::stable_sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    QStringList out;
    for (const auto& [tier, id] : std::as_const(found)) {
        out.append(id);
    }
    return out;
}

QVariantList AppModel::appsForFile(const QString& path) const
{
    static const QMimeDatabase mimes;
    const QString type = mimes.mimeTypeForFile(path).name();
    const QStringList accepted = MimeApps::accepted(type);
    const QString preferred = defaultAppFor(type);

    QVariantList out;
    QSet<QString> names;
    const QList<const Entry*> all = openers();
    auto opensFile = [&](const Entry* e) {
        return std::any_of(
            e->mimeTypes.cbegin(), e->mimeTypes.cend(), [&](const QString& m) { return accepted.contains(m); });
    };
    if (!preferred.isEmpty()) {
        for (const Entry* e : all) {
            if (e->id == preferred && opensFile(e)) {
                names.insert(e->name);
                out.append(QVariantMap { { QStringLiteral("id"), e->id }, { QStringLiteral("name"), e->name },
                    { QStringLiteral("icon"), e->icon }, { QStringLiteral("isDefault"), true } });
                break;
            }
        }
    }
    for (const Entry* e : all) {
        if (e->id == preferred || !opensFile(e) || names.contains(e->name)) {
            continue;
        }
        names.insert(e->name);
        out.append(QVariantMap { { QStringLiteral("id"), e->id }, { QStringLiteral("name"), e->name },
            { QStringLiteral("icon"), e->icon }, { QStringLiteral("isDefault"), false } });
    }
    return out;
}

bool AppModel::launchDesktopFile(const QString& path) const
{
    const QString localeName = QLocale().name();
    QStringList localeKeys { localeName, localeName.section(u'_', 0, 0) };
    Entry entry;
    if (!parseDesktopFile(path, localeKeys, entry)) {
        return false;
    }
    if (!launchEntry(entry)) {
        return false;
    }
    // A shortcut to an app of the catalogue counts for it: its file name and
    // command line, or, renamed, its name and command line. Another program
    // under an app's file name counts for nothing.
    const auto sameProgram = [&entry](const Entry& e) { return e.rawExec == entry.rawExec; };
    const Entry* app = find(QFileInfo(path).fileName());
    if (!app || !sameProgram(*app)) {
        const auto it = std::find_if(
            m_all.cbegin(), m_all.cend(), [&](const Entry& e) { return e.name == entry.name && sameProgram(e); });
        app = it != m_all.cend() ? &*it : nullptr;
    }
    if (app) {
        noteLaunch(app->id);
    }
    return true;
}

QString AppModel::idForDesktopFile(const QString& path) const
{
    const QString id = QFileInfo(path).fileName();
    return find(id) ? id : QString();
}

QUrl AppModel::desktopUrl(const QString& id) const
{
    const QString path = desktopFile(id);
    return path.isEmpty() ? QUrl() : QUrl::fromLocalFile(path);
}

bool AppModel::isLauncherUrl(const QUrl& url)
{
    return url.isLocalFile() && url.host().isEmpty() && !url.hasQuery() && !url.hasFragment()
        && url.toLocalFile().endsWith(QLatin1String(".desktop"));
}

bool AppModel::isImportedLauncher(const QString& id)
{
    return id.startsWith(QLatin1String("vela-taskbar-"));
}

void AppModel::loadTaskbarLaunchers()
{
    m_taskbarLaunchers.clear();
    const QDir directory(taskbarLauncherDirectory());
    for (const QString& id :
        directory.entryList({ QStringLiteral("vela-taskbar-*.desktop") }, QDir::Files | QDir::NoSymLinks)) {
        const QString path = directory.filePath(id);
        QFile file(path);
        Entry entry;
        if (file.open(QIODevice::ReadOnly | QIODevice::Text) && parseTaskbarLauncher(file, path, entry)) {
            entry.id = id;
            m_taskbarLaunchers.insert(id, std::move(entry));
        }
    }
}

QString AppModel::importTaskbarLauncher(const QUrl& url)
{
    if (!isLauncherUrl(url)) {
        return {};
    }
    const QFileInfo fileInfo(url.toLocalFile());
    if (!fileInfo.isAbsolute() || !fileInfo.isFile()) {
        return {};
    }
    const QString canonical = fileInfo.canonicalFilePath();
    for (const Entry& entry : std::as_const(m_all)) {
        if (QFileInfo(entry.path).canonicalFilePath() == canonical) {
            return entry.id;
        }
    }
    for (const Entry& entry : std::as_const(m_taskbarLaunchers)) {
        if (QFileInfo(entry.path).canonicalFilePath() == canonical) {
            return entry.id;
        }
    }

    // Keep a copy of the launcher selected by the user. Replacing the source
    // file later must not change what clicking the pinned icon runs.
    QFile source(canonical);
    constexpr qint64 maxSize = 1024 * 1024;
    if (!source.open(QIODevice::ReadOnly)) {
        return {};
    }
    const QByteArray contents = source.read(maxSize + 1);
    if (source.error() != QFileDevice::NoError || contents.size() > maxSize) {
        return {};
    }
    const QString hash = QString::fromLatin1(QCryptographicHash::hash(contents, QCryptographicHash::Sha256).toHex());
    const QString id = QStringLiteral("vela-taskbar-") + hash + QStringLiteral(".desktop");
    if (m_taskbarLaunchers.contains(id)) {
        return id;
    }
    const QDir directory(taskbarLauncherDirectory());
    Entry entry;
    entry.id = id;
    QBuffer input;
    input.setData(contents);
    input.open(QIODevice::ReadOnly | QIODevice::Text);
    if (!parseTaskbarLauncher(input, directory.filePath(id), entry)) {
        return {};
    }
    // A launcher copied from an installed application should move the
    // installed app's pin. A launcher with custom arguments or actions keeps
    // its own.
    const auto sameActions = [](const QList<Action>& a, const QList<Action>& b) {
        return std::equal(a.cbegin(), a.cend(), b.cbegin(), b.cend(), [](const Action& x, const Action& y) {
            return x.id == y.id && x.name == y.name && x.icon == y.icon && x.exec == y.exec;
        });
    };
    if (const Entry* installed = find(fileInfo.fileName()); installed && installed->rawExec == entry.rawExec
        && installed->workDir == entry.workDir && installed->terminal == entry.terminal && installed->name == entry.name
        && sameActions(installed->actions, entry.actions)) {
        return installed->id;
    }
    if (!QDir().mkpath(directory.path())) {
        return {};
    }
    QSaveFile copy(entry.path);
    if (!copy.open(QIODevice::WriteOnly) || !copy.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)
        || copy.write(contents) != contents.size() || !copy.commit()) {
        return {};
    }
    m_taskbarLaunchers.insert(id, std::move(entry));
    return id;
}

QString AppModel::desktopFile(const QString& id) const
{
    const Entry* e = find(id);
    return e ? e->path : QString();
}

QString AppModel::name(const QString& id) const
{
    const Entry* e = find(id);
    return e ? e->name : QString();
}

QString AppModel::program(const QString& id) const
{
    const Entry* e = find(id);
    return e ? e->program : QString();
}

/** Expand a desktop entry for the selected files and launch each command in its directory. */
bool AppModel::launchEntry(const Entry& entry, const QList<QUrl>& files) const
{
    const DesktopExec::Parsed parsed = DesktopExec::split(entry.rawExec);
    if (!parsed.ok) {
        qWarning("vela-shell: invalid Exec in %s: %s", qPrintable(entry.path), qPrintable(entry.rawExec));
        return false;
    }
    const DesktopExec::Context context { entry.icon, entry.name, entry.path };
    // %f or %u with several files: one process per file. An app without field
    // codes still gets the files at the end, as before ("Open with").
    QList<QList<QUrl>> runs { files };
    if (files.size() > 1 && DesktopExec::onePerFile(parsed.arguments)) {
        runs.clear();
        for (const QUrl& file : files) {
            runs.append({ file });
        }
    }
    const QString directory = !entry.workDir.isEmpty() && QFileInfo(entry.workDir).isDir() ? entry.workDir : QDir::homePath();
    bool ok = true;
    for (const QList<QUrl>& run : std::as_const(runs)) {
        QStringList arguments = DesktopExec::expand(parsed.arguments, run, context);
        if (!DesktopExec::takesFiles(parsed.arguments)) {
            for (const QUrl& file : run) {
                arguments.append(DesktopExec::asPath(file));
            }
        }
        // The installed .desktop files use bare names: nested development
        // sessions should launch local Vela binaries rather than old packages.
        // Resolve after field-code expansion, but before terminal wrapping.
        if (!arguments.isEmpty()) {
            arguments[0] = vela::desktopExecutable(arguments.first(), QCoreApplication::applicationDirPath());
        }
        if (entry.terminal) {
            arguments = QStringList { qEnvironmentVariable("VELA_TERMINAL", QStringLiteral("konsole")),
                            QStringLiteral("-e") }
                + arguments;
        }
        if (arguments.isEmpty()) {
            return false;
        }
        qInfo("vela-shell: starting %s", qPrintable(arguments.join(u' ')));
        ok = vela::process::startDetached(arguments.first(), arguments.mid(1), directory) && ok;
    }
    return ok;
}
