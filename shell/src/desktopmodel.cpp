// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "processlaunch.h"
#include "desktopmodel.h"
#include "newitem.h"
#include "permanentremoval.h"

#include "appmodel.h"
#include "../../common/filetransferrequest.h"
#include "../../common/executablefile.h"
#include "systemactions.h"
#include "../../common/shellquote.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QClipboard>
#include <QCryptographicHash>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QCollator>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIcon>
#include <QLocale>
#include <QMimeData>
#include <QMimeDatabase>
#include <QProcess>
#include <QPointer>
#include <QThreadPool>
#include <QSet>
#include <QSettings>
#include <QScopeGuard>
#include <QStandardPaths>
#include <fcntl.h>
#include <unistd.h>
#include <QTextStream>
#include <QUrl>
#include <QVariantMap>
#include <QtDebug>

#include <algorithm>
#include <cmath>

namespace {

constexpr qreal margin = 6.0; // from the output edge, like in Windows
const QString trashPath = QStringLiteral("trash:/");

QString trashFilesDir()
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QStringLiteral("/Trash/files");
}

QString positionKey(const QString& name)
{
    return QStringLiteral("desktop-positions/") + QString::fromLatin1(QUrl::toPercentEncoding(name));
}

// A .desktop shortcut's name and icon, in the user's language.
void readDesktopFile(const QString& path, QString& name, QString& icon)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return;
    }
    const QString locale = QLocale().name();
    const QStringList keys { QStringLiteral("Name[%1]").arg(locale),
        QStringLiteral("Name[%1]").arg(locale.section(u'_', 0, 0)), QStringLiteral("Name") };
    QHash<QString, QString> values;
    bool inMain = false;
    QTextStream stream(&file);
    QString line;
    while (stream.readLineInto(&line)) {
        if (line.startsWith(u'[')) {
            inMain = line.trimmed() == QLatin1String("[Desktop Entry]");
        } else if (inMain && line.contains(u'=')) {
            values.insert(line.section(u'=', 0, 0).trimmed(), line.section(u'=', 1).trimmed());
        }
    }
    for (const QString& key : keys) {
        if (!values.value(key).isEmpty()) {
            name = values.value(key);
            break;
        }
    }
    icon = values.value(QStringLiteral("Icon"), icon);
}

// Images (the shell makes the thumbnail) and files whose thumbnail another app
// already put in the shared cache (videos, PDFs...).
bool hasThumbnail(const QFileInfo& info, const QMimeType& mime)
{
    static const QList<QByteArray> readable = QImageReader::supportedMimeTypes();
    if (readable.contains(mime.name().toLatin1())) {
        return true;
    }
    const QByteArray uri = QUrl::fromLocalFile(info.absoluteFilePath()).toEncoded();
    const QString name = QString::fromLatin1(QCryptographicHash::hash(uri, QCryptographicHash::Md5).toHex())
        + QStringLiteral(".png");
    const QString root = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + QStringLiteral("/thumbnails/");
    for (const char* dir : { "normal/", "large/", "x-large/" }) {
        if (QFileInfo::exists(root + QLatin1String(dir) + name)) {
            return true;
        }
    }
    return false;
}

/** Log and launch a desktop command using the current filtered environment. */
bool runDetached(const QString& program, const QStringList& arguments, const QString& directory)
{
    qInfo("vela-shell: %s %s", qPrintable(program), qPrintable(arguments.join(u' ')));
    return vela::process::startDetached(program, arguments, directory);
}

// Both desktop Ctrl+V and drag/drop must go through FileOps in vela-files.
// A tracked Explorer window owns the transfer and stays open until completion;
// launching detached cp/mv loses progress, cancellation and error reporting.
/** Start a tracked Files transfer so its window owns progress, cancellation and errors. */
bool launchFileTransfer(const QStringList& arguments, const QString& directory, qint64* pid)
{
    if (arguments.isEmpty()) {
        return false;
    }
    QString executable = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("vela-files"));
    if (!QFileInfo(executable).isExecutable()) {
        executable = QStringLiteral("vela-files"); // development / separate install prefix
    }
    const bool launched = vela::process::startDetached(executable, arguments, directory, pid);
    if (!launched) {
        qWarning("vela-shell: unable to start the tracked file transfer in vela-files");
        vela::files::notifyTransferStartupFailure(
            QCoreApplication::translate("Desktop", "Could not launch Vela Files to transfer the selected items."));
    }
    return launched;
}

// Report startup errors in the desktop UI instead of silently logging them.
// Vela's notification server provides a visible toast via the standard API.
void notifyProgramLaunchFailure(const QString& filename, const QString& detail)
{
    QDBusMessage message = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.Notifications"),
        QStringLiteral("/org/freedesktop/Notifications"),
        QStringLiteral("org.freedesktop.Notifications"),
        QStringLiteral("Notify"));
    message << QStringLiteral("Vela Desktop") << uint(0) << QStringLiteral("dialog-error")
            << QCoreApplication::translate("Desktop", "Couldn't start “%1”.").arg(filename)
            << detail << QStringList {} << QVariantMap {} << 10000;
    QDBusConnection::sessionBus().asyncCall(message);
}

} // namespace

bool DesktopModel::startTrackedTransfer(const QStringList& sources, const QString& directory, int action,
    const QString& directoryId, const QString& format, const QStringList& keys)
{
    if (action != int(vela::files::TransferAction::Compress) && directoryId.isEmpty()) {
        return false;
    }
    const auto args = vela::files::transferArguments(
        static_cast<vela::files::TransferAction>(action), directory, sources, format, keys, directoryId);
    qint64 pid = 0;
    if (sources.isEmpty() || !launchFileTransfer(args, directory, &pid)) {
        return false;
    }
    if (pid > 0) {
        m_pendingTransferStarts.insert(pid);
        // A detached process can exit before main() or fail during QML load,
        // even though startDetached() returned true. Do not block the shell UI.
        QTimer::singleShot(15000, this, [this, pid] {
            if (m_pendingTransferStarts.remove(pid)) {
                vela::files::notifyTransferStartupFailure(
                    QCoreApplication::translate("Desktop",
                        "Vela Files did not confirm that the transfer window opened."));
            }
        });
    }
    return true;
}

void DesktopModel::acknowledgeTransferStart(qint64 pid)
{
    m_pendingTransferStarts.remove(pid);
}

DesktopModel::DesktopModel(AppModel* apps, QObject* parent)
    : QAbstractListModel(parent)
    , m_apps(apps)
    , m_trashSelection(new vela::files::removal::TrashSelection(this))
{
    m_dir = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    QDir().mkpath(m_dir);

    QSettings settings;
    m_iconSize = std::clamp(settings.value(QStringLiteral("desktop/iconSize"), 1).toInt(), 0, 2);
    m_sortMode = std::clamp(settings.value(QStringLiteral("desktop/sortMode"), 0).toInt(), 0, 3);
    m_autoArrange = settings.value(QStringLiteral("desktop/autoArrange"), false).toBool();
    m_alignToGrid = settings.value(QStringLiteral("desktop/alignToGrid"), true).toBool();
    m_showIcons = settings.value(QStringLiteral("desktop/showIcons"), true).toBool();

    // Changes come in bursts (a copy, a save): reread only once, shortly
    // after.
    m_reloadTimer.setSingleShot(true);
    m_reloadTimer.setInterval(100);
    connect(&m_reloadTimer, &QTimer::timeout, this, &DesktopModel::reload);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, &m_reloadTimer, qOverload<>(&QTimer::start));
    m_watcher.addPath(m_dir);
    QDir().mkpath(trashFilesDir());
    m_watcher.addPath(trashFilesDir()); // the Recycle Bin full or empty

    connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, this, [this] {
        ++m_clipboardRevision;
        emit clipboardChanged();
    });
    reload();
}

int DesktopModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() || !m_showIcons ? 0 : int(m_items.size());
}

QVariant DesktopModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() >= m_items.size()) {
        return {};
    }
    const Item& item = m_items.at(index.row());
    switch (role) {
    case NameRole: return item.name;
    case PathRole: return item.path;
    case UrlRole: return item.isTrash ? item.path : QUrl::fromLocalFile(item.path).toString();
    case IconRole: return item.icon;
    case IsDirRole: return item.isDir;
    case IsAppRole: return item.isApp;
    case IsTrashRole: return item.isTrash;
    case TypeRole: return item.type;
    case ThumbnailRole: return item.hasThumbnail;
    case ModifiedRole: return double(item.modified.isValid() ? item.modified.toSecsSinceEpoch() : 0);
    case XRole: return index.row() < m_layout.size() ? m_layout.at(index.row()).x() : 0.0;
    case YRole: return index.row() < m_layout.size() ? m_layout.at(index.row()).y() : 0.0;
    default: return {};
    }
}

QHash<int, QByteArray> DesktopModel::roleNames() const
{
    return {
        { NameRole, "name" },
        { PathRole, "path" },
        { UrlRole, "url" },
        { IconRole, "iconName" },
        { IsDirRole, "isDir" },
        { IsAppRole, "isApp" },
        { IsTrashRole, "isTrash" },
        { TypeRole, "typeName" },
        { ModifiedRole, "modified" },
        { ThumbnailRole, "hasThumbnail" },
        { XRole, "cellX" },
        { YRole, "cellY" },
    };
}

// ------------------------------------------------------------ the view --

int DesktopModel::iconPixels() const
{
    static constexpr int sizes[] { 96, 48, 32 };
    return sizes[m_iconSize];
}

int DesktopModel::cellWidth() const
{
    static constexpr int widths[] { 124, 80, 76 };
    return widths[m_iconSize];
}

int DesktopModel::cellHeight() const
{
    static constexpr int heights[] { 142, 94, 78 };
    return heights[m_iconSize];
}

void DesktopModel::setIconSize(int size)
{
    size = std::clamp(size, 0, 2);
    if (size != m_iconSize) {
        m_iconSize = size;
        QSettings().setValue(QStringLiteral("desktop/iconSize"), size);
        emit viewChanged();
        layout();
    }
}

void DesktopModel::setAutoArrange(bool on)
{
    if (on == m_autoArrange) {
        return;
    }
    m_autoArrange = on;
    QSettings settings;
    settings.setValue(QStringLiteral("desktop/autoArrange"), on);
    if (on) {
        settings.remove(QStringLiteral("desktop-positions")); // all in a row
        for (Item& item : m_items) {
            item.position = QPointF(-1, -1);
        }
    }
    emit viewChanged();
    layout();
}

void DesktopModel::setAlignToGrid(bool on)
{
    if (on != m_alignToGrid) {
        m_alignToGrid = on;
        QSettings().setValue(QStringLiteral("desktop/alignToGrid"), on);
        emit viewChanged();
        layout();
    }
}

void DesktopModel::setShowIcons(bool on)
{
    if (on != m_showIcons) {
        beginResetModel();
        m_showIcons = on;
        endResetModel();
        QSettings().setValue(QStringLiteral("desktop/showIcons"), on);
        emit viewChanged();
    }
}

void DesktopModel::setAreaWidth(qreal width)
{
    if (!qFuzzyCompare(width, m_areaWidth)) {
        m_areaWidth = width;
        emit areaChanged();
        layout();
    }
}

void DesktopModel::setAreaHeight(qreal height)
{
    if (!qFuzzyCompare(height, m_areaHeight)) {
        m_areaHeight = height;
        emit areaChanged();
        layout();
    }
}

int DesktopModel::rows() const
{
    return std::max(1, int((m_areaHeight - 2 * margin) / cellHeight()));
}

QPointF DesktopModel::cellPosition(int column, int row) const
{
    return QPointF(margin + column * cellWidth(), margin + row * cellHeight());
}

void DesktopModel::sortBy(int mode)
{
    m_sortMode = std::clamp(mode, 0, 3);
    QSettings settings;
    settings.setValue(QStringLiteral("desktop/sortMode"), m_sortMode);
    settings.remove(QStringLiteral("desktop-positions")); // sorted: all in a row
    emit viewChanged();
    reload();
}

void DesktopModel::refresh()
{
    reload();
}

void DesktopModel::reload()
{
    QList<Item> items;
    static const QMimeDatabase mimes;

    // The Recycle Bin, always first, like in Windows.
    Item trash;
    trash.name = QCoreApplication::translate("Desktop", "Recycle Bin");
    trash.path = trashPath;
    trash.isTrash = true;
    trash.icon = trashEmpty() ? QStringLiteral("user-trash") : QStringLiteral("user-trash-full");
    trash.type = QCoreApplication::translate("Desktop", "Recycle Bin");

    QList<Item> files;
    const auto parentId = vela::files::removal::directoryObject(m_dir);
    const QFileInfoList entries = QDir(m_dir).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System);
    for (const QFileInfo& info : entries) {
        Item item;
        item.name = info.fileName();
        item.path = info.absoluteFilePath();
        item.identity = vela::files::removal::identify(item.path, parentId);
        item.isDir = info.isDir();
        item.size = info.size();
        item.modified = info.lastModified();
        const QMimeType mime = mimes.mimeTypeForFile(info);
        item.type = mime.comment();
        item.icon = item.isDir ? QStringLiteral("folder") : mime.iconName();
        if (!item.isDir && !QIcon::hasThemeIcon(item.icon)) {
            item.icon = mime.genericIconName();
        }
        item.hasThumbnail = !item.isDir && hasThumbnail(info, mime);
        if (!item.isDir && info.suffix() == QLatin1String("desktop")) {
            item.isApp = true;
            item.name = info.completeBaseName();
            readDesktopFile(item.path, item.name, item.icon);
        }
        files.append(item);
    }

    // Sort by: name, size, type, date; folders before files.
    QCollator collator;
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    collator.setNumericMode(true);
    const int mode = m_sortMode;
    std::stable_sort(files.begin(), files.end(), [&](const Item& a, const Item& b) {
        if (a.isDir != b.isDir) {
            return a.isDir;
        }
        switch (mode) {
        case 1:
            if (a.size != b.size) {
                return a.size < b.size;
            }
            break;
        case 2:
            if (int c = collator.compare(a.type, b.type); c != 0) {
                return c < 0;
            }
            break;
        case 3:
            if (a.modified != b.modified) {
                return a.modified > b.modified;
            }
            break;
        default:
            break;
        }
        return collator.compare(a.name, b.name) < 0;
    });
    items.append(trash);
    items.append(files);

    // Positions chosen by hand (by file name).
    QSettings settings;
    for (Item& item : items) {
        const QVariant saved = settings.value(positionKey(item.isTrash ? item.path : QFileInfo(item.path).fileName()));
        item.position = saved.isValid() && !m_autoArrange ? saved.toPointF() : QPointF(-1, -1);
    }

    // A replacement may have the same path and visible metadata.
    // Retire selection and any editor before the new row can take input.
    if (!m_items.isEmpty()) {
        QHash<QString, vela::files::removal::Identity> next;
        next.reserve(items.size());
        for (const auto& item : std::as_const(items)) {
            next.insert(item.path, item.identity);
        }
        QStringList changed;
        for (const auto& item : std::as_const(m_items)) {
            if (!item.isTrash && (!next.contains(item.path) || !item.identity.sameEntry(next.value(item.path)))) {
                changed.append(item.path);
            }
        }
        if (!changed.isEmpty()) {
            emit retired(changed);
        }
    }

    // Same files as before: data is updated without redoing the icons (a
    // rename in progress isn't lost).
    const bool sameFiles = items.size() == m_items.size()
        && std::equal(items.cbegin(), items.cend(), m_items.cbegin(),
            [](const Item& a, const Item& b) { return a.path == b.path; });
    if (sameFiles) {
        m_items = items;
        layout();
        if (!m_items.isEmpty() && m_showIcons) {
            emit dataChanged(index(0), index(int(m_items.size()) - 1));
        }
    } else {
        beginResetModel();
        m_items = items;
        layout(false);
        endResetModel();
    }

    if (!m_pendingSelect.isEmpty() && (m_pendingRename || QFileInfo::exists(m_pendingSelect))) {
        const QString path = std::exchange(m_pendingSelect, QString());
        const auto key = std::exchange(m_pendingKey, QString());
        if (!m_pendingRename || (!key.isEmpty() && key == vela::files::removal::entryKey(path))) {
            emit created(path, m_pendingRename);
        }
    }
}

void DesktopModel::layout(bool notify)
{
    if (m_items.isEmpty() || m_areaHeight <= 0) {
        return;
    }
    const int rowCount = rows();
    const qreal cw = cellWidth();
    const qreal ch = cellHeight();
    QSet<qint64> used; // occupied cells: column * 1000 + row
    const auto cellOf = [&](const QPointF& p) {
        return std::pair(std::max(0, int(std::lround((p.x() - margin) / cw))),
            std::clamp(int(std::lround((p.y() - margin) / ch)), 0, rowCount - 1));
    };
    // The free cell closest to the wanted one.
    const auto nearestFree = [&](int column, int row) {
        for (int radius = 0; radius < 200; ++radius) {
            for (int dc = -radius; dc <= radius; ++dc) {
                for (int dr = -radius; dr <= radius; ++dr) {
                    if (std::max(std::abs(dc), std::abs(dr)) != radius) {
                        continue;
                    }
                    const int c = column + dc;
                    const int r = row + dr;
                    if (c >= 0 && r >= 0 && r < rowCount && !used.contains(qint64(c) * 1000 + r)) {
                        return std::pair(c, r);
                    }
                }
            }
        }
        return std::pair(column, row);
    };

    QList<QPointF> positions(m_items.size(), QPointF(-1, -1));
    // Those placed by hand first, then the others in a row by columns.
    for (qsizetype i = 0; i < m_items.size(); ++i) {
        const QPointF saved = m_items.at(i).position;
        if (saved.x() < 0) {
            continue;
        }
        if (m_alignToGrid) {
            const auto [c, r] = cellOf(saved);
            const auto [fc, fr] = nearestFree(c, r);
            used.insert(qint64(fc) * 1000 + fr);
            positions[i] = cellPosition(fc, fr);
        } else {
            const auto [c, r] = cellOf(saved);
            used.insert(qint64(c) * 1000 + r);
            positions[i] = QPointF(std::clamp(saved.x(), 0.0, std::max(0.0, m_areaWidth - cw)),
                std::clamp(saved.y(), 0.0, std::max(0.0, m_areaHeight - ch)));
        }
    }
    int column = 0;
    int row = 0;
    for (qsizetype i = 0; i < m_items.size(); ++i) {
        if (positions[i].x() >= 0) {
            continue;
        }
        while (used.contains(qint64(column) * 1000 + row)) {
            if (++row >= rowCount) {
                row = 0;
                ++column;
            }
        }
        used.insert(qint64(column) * 1000 + row);
        positions[i] = cellPosition(column, row);
    }

    // The positions to show; the saved ones stay in m_items as a request.
    m_layout = positions;
    if (notify && m_showIcons) {
        emit dataChanged(index(0), index(int(m_items.size()) - 1), { XRole, YRole });
    }
}

void DesktopModel::savePosition(const QString& name, const QPointF& position)
{
    QSettings().setValue(positionKey(name), position);
}

void DesktopModel::moveTo(const QString& path, qreal x, qreal y)
{
    if (m_autoArrange) {
        layout(); // back in a row
        return;
    }
    for (Item& item : m_items) {
        if (item.path == path) {
            item.position = QPointF(std::max(0.0, x), std::max(0.0, y));
            savePosition(item.isTrash ? item.path : QFileInfo(item.path).fileName(), item.position);
            break;
        }
    }
    layout();
    // With the grid the saved position becomes the chosen cell's.
    for (qsizetype i = 0; i < m_items.size(); ++i) {
        if (m_items.at(i).path == path && m_alignToGrid) {
            m_items[i].position = m_layout.at(i);
            savePosition(m_items.at(i).isTrash ? path : QFileInfo(path).fileName(), m_layout.at(i));
        }
    }
}

// ----------------------------------------------------------- files --

void DesktopModel::open(const QStringList& paths)
{
    openOnScreen(paths, {});
}

void DesktopModel::openOnScreen(const QStringList& paths, const QString& screen)
{
    for (const QString& path : paths) {
        if (path == trashPath) {
            runDetached(velaFilesExecutable(), { trashFilesDir() }, m_dir);
        } else if (path.endsWith(QLatin1String(".desktop")) && m_apps->launchDesktopFile(path)) {
            continue;
        } else {
            const QFileInfo info(path);
            if (info.isDir()) {
                const QString files = velaFilesExecutable();
                if (files.isEmpty() || !runDetached(files, { path }, m_dir))
                    qWarning("vela-shell: couldn't open folder %s in Vela Files", qPrintable(path));
            } else if (info.isFile()) {
                // Share ELF detection with Vela Files; missing chmod +x is
                // an error to report, not a reason to open the MIME chooser.
                if (vela::files::isProgram(info)) {
                    if (!info.isExecutable()) {
                        qWarning("vela-shell: program is not executable: %s", qPrintable(path));
                        notifyProgramLaunchFailure(info.fileName(),
                            QCoreApplication::translate("Desktop",
                                "“%1” is a program, but it can't be run. In Properties, turn on “Allow executing as a program”.")
                                .arg(info.fileName()));
                    } else if (!runDetached(info.absoluteFilePath(), {}, info.absolutePath())) {
                        qWarning("vela-shell: could not start executable: %s", qPrintable(path));
                        notifyProgramLaunchFailure(info.fileName(),
                            QCoreApplication::translate("Desktop",
                                "Check the executable format and required libraries."));
                    }
                    continue;
                }
                const QString app = defaultAppFor(QMimeDatabase().mimeTypeForFile(info).name());
                if (app.isEmpty() || !m_apps->launchWithFile(app, QUrl::fromLocalFile(path).toString())) {
                    if (screen.isEmpty()) {
                        emit chooseAppRequested(path);
                    } else {
                        emit chooseAppOnScreenRequested(path, screen);
                    }
                }
            } else {
                qWarning("vela-shell: no handler for %s", qPrintable(path));
            }
        }
    }
}

QString DesktopModel::uniqueName(const QString& name) const
{
    return uniqueNameIn(m_dir, name);
}

QString DesktopModel::uniqueNameIn(const QString& directory, const QString& name)
{
    const QDir dir(directory);
    if (!dir.exists(name)) {
        return name;
    }
    // "New folder (2)", "photo (2).jpg", like in Windows.
    const QFileInfo info(name);
    const bool hasSuffix = !info.suffix().isEmpty() && !info.completeBaseName().isEmpty();
    const QString base = hasSuffix ? info.completeBaseName() : name;
    const QString suffix = hasSuffix ? u'.' + info.suffix() : QString();
    for (int n = 2;; ++n) {
        const QString candidate = QStringLiteral("%1 (%2)%3").arg(base).arg(n).arg(suffix);
        if (!dir.exists(candidate)) {
            return candidate;
        }
    }
}

QString DesktopModel::listedKey(const QString& path) const
{
    for (const auto& item : m_items) {
        if (item.path == path) {
            return vela::files::removal::entryKey(item.identity);
        }
    }
    return {};
}

bool DesktopModel::canRename(const QString& path) const
{
    // The name of a direct child also identifies its .trashinfo record.
    using namespace vela::files::removal;
    const auto parent = directoryObject(QFileInfo(path).absolutePath());
    return parent.inode && parent != directoryObject(trashFilesDir());
}

bool DesktopModel::rename(const QString& path, const QString& newName, const QString& key)
{
    return !renameWithKey(path, newName, key).isEmpty();
}

QString DesktopModel::renameWithKey(const QString& path, const QString& newName, const QString& key)
{
    const QString name = newName.trimmed();
    const QFileInfo info(path);
    if (name.isEmpty() || name.contains(u'/') || name == QLatin1String(".") || name == QLatin1String("..")
        || name == info.fileName() || !canRename(path)) {
        return {};
    }
    const QString target = info.absoluteDir().filePath(name);
    const auto result = vela::files::renameItem(path, name, key);
    if (result.status != vela::files::Rename::Renamed) {
        return {};
    }
    // The position follows the file.
    QSettings settings;
    const QVariant position = settings.value(positionKey(info.fileName()));
    if (position.isValid()) {
        settings.remove(positionKey(info.fileName()));
        settings.setValue(positionKey(name), position);
    }
    UndoStep step;
    step.label = QCoreApplication::translate("Desktop", "Rename");
    step.moves.append({ target, path });
    step.entries.insert(target, result.item.undo);
    pushUndo(step);
    reload();
    return vela::files::removal::entryKey(result.item.identity);
}

QVariant DesktopModel::trashPlan(const QStringList& paths) const
{
    using namespace vela::files::removal;
    Plan plan;
    QHash<QString, Identity> listed;
    for (const auto& item : m_items) {
        listed.insert(item.path, item.identity);
    }
    for (const auto& path : paths) {
        plan.targets.append({ path, listed.value(path) });
    }
    return QVariant::fromValue(plan);
}

void DesktopModel::trash(const QStringList& paths, const QVariant& snapshot)
{
    using namespace vela::files::removal;
    UndoStep step;
    step.label = QCoreApplication::translate("Desktop", "Delete");
    BinBatch batch;
    const auto targets = commandTargets(paths, snapshot, false);
    for (const auto& source : targets) {
        if (source.path == trashPath) {
            continue;
        }
        if (auto entry = batch.trash(source)) {
            step.trashed.append(entry->path);
            step.entries.insert(entry->path, entry->undo);
            step.records.insert(entry->path, entry->record);
            step.originals.append(source.path);
        } else {
            qWarning("vela-shell: can't move %s to the Recycle Bin", qPrintable(source.path));
        }
    }
    if (!step.trashed.isEmpty()) {
        pushUndo(step);
    }
    reload();
}

bool DesktopModel::trashEmpty() const
{
    return QDir(trashFilesDir()).isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
}

void DesktopModel::emptyTrash(const QVariant& value)
{
    using namespace vela::files::removal;
    const auto plan = value.value<Plan>();
    if (plan.targets.isEmpty() || !plan.claimed || plan.claimed->exchange(true)) {
        return;
    }
    const auto base = QFileInfo(trashFilesDir()).absolutePath();
    for (const auto& target : plan.targets) {
        const auto parent = target.orphan ? QStringLiteral("/info") : QStringLiteral("/files");
        if (QFileInfo(target.path).absolutePath() != base + parent) {
            return;
        }
    }
    QThreadPool::globalInstance()->start([self = QPointer<DesktopModel>(this), plan, base] {
        std::atomic_bool stop { false };
        const auto results = execute(confirm(plan, stop), base, stop, [](qsizetype, const QString&) {});
        qsizetype failed = 0;
        for (const auto& item : results) {
            if (item.status != Status::Deleted) {
                ++failed;
            }
        }
        QMetaObject::invokeMethod(qApp, [self, failed] {
            if (!self) {
                return;
            }
            self->reload();
            if (failed) {
                emit self->trashRemovalFailed();
            }
        });
    });
}

void DesktopModel::pushUndo(UndoStep step)
{
    // Older transfer clients send only paths. Keep Undo in their
    // originating window rather than adopting the current occupants.
    if (step.entries.isEmpty()) {
        return;
    }
    m_undo.append(std::move(step));
    if (m_undo.size() > 20) {
        m_undo.removeFirst();
    }
    ++m_undoRevision;
    emit undoChanged();
}

QString DesktopModel::undoText() const
{
    return m_undo.isEmpty() ? QString() : m_undo.last().label;
}

// Called by the shell command socket after vela-files commits a desktop
// transfer. Paths come from the actual completed operation, so conflict
// renames, skips and partial failures are reflected accurately.
void DesktopModel::recordExternalTransfer(const QByteArray& json)
{
    QJsonParseError error {};
    const QJsonDocument document = QJsonDocument::fromJson(json, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        return;
    }
    const QJsonObject data = document.object();
    UndoStep step;
    step.label = data.value(QStringLiteral("label")).toString();
    const auto entries = data.value(QStringLiteral("entries")).toObject();
    for (auto it = entries.constBegin(); it != entries.constEnd(); ++it) {
        step.entries.insert(it.key(), it.value().toString());
    }
    for (const QJsonValue& value : data.value(QStringLiteral("moves")).toArray()) {
        const QJsonArray move = value.toArray();
        if (move.size() != 2 || !move.at(0).isString() || !move.at(1).isString()) {
            return;
        }
        step.moves.append({ move.at(0).toString(), move.at(1).toString() });
    }
    for (const QJsonValue& value : data.value(QStringLiteral("created")).toArray()) {
        if (!value.isString()) {
            return;
        }
        step.created.append(value.toString());
    }
    if (step.label.isEmpty() || (step.moves.isEmpty() && step.created.isEmpty())) {
        return;
    }
    const auto selectKey = data.value(QStringLiteral("selectKey")).toString();
    const auto path = step.created.size() == 1 ? step.created.first() : QString();
    pushUndo(std::move(step));
    if (!selectKey.isEmpty() && !path.isEmpty() && QFileInfo(path).absolutePath() == m_dir) {
        reload();
        if (selectKey == listedKey(path)) {
            emit created(path, false);
        }
    }
}

// Even two adjacent operations called "Copy" are different offers. A
// keyboard Undo always operates on the current stack instead.
bool DesktopModel::undoOffered(const QString& token)
{
    if (token != undoToken() || undoText().isEmpty()) {
        return false;
    }
    undo();
    return true;
}

void DesktopModel::undo()
{
    if (m_undo.isEmpty()) {
        return;
    }
    const UndoStep step = m_undo.takeLast();
    ++m_undoRevision;
    emit undoChanged();
    const auto currentEntry = [&](const QString& path) {
        const auto key = step.entries.value(path);
        return !key.isEmpty() && key == vela::files::removal::publication(path).undo;
    };
    using namespace vela::files::removal;
    for (const auto& [current, original] : step.moves) {
        const auto directory = QFileInfo(original).absolutePath();
        const auto folder = directoryKey(directoryObject(directory));
        if (!folder.isEmpty() && currentEntry(current) && !QFileInfo::exists(original)
            && !QFile::rename(current, original)) {
            // An inter-filesystem move cannot be reversed with rename().
            // Route it through the same tracked FileOps worker as any move.
            if (currentEntry(current)) {
                startTrackedTransfer({ current }, directory, 2, folder);
            }
        }
    }
    for (const QString& path : step.created) {
        if (step.newFolder.valid() ? vela::files::stillEmpty(path, step.newFolder) : currentEntry(path)) {
            QFile::moveToTrash(path);
        }
    }
    BinBatch batch;
    for (qsizetype i = 0; i < step.trashed.size(); ++i) {
        const auto& path = step.trashed.at(i);
        const auto item = publication(path);
        if (!item.undo.isEmpty() && item.undo == step.entries.value(path)) {
            batch.restore({ path, item.identity, false, step.records.value(path) }, step.originals.at(i));
        }
    }
    reload();
}

QString DesktopModel::createFolder(const QString& directoryId)
{
    return createItem(uniqueName(QCoreApplication::translate("Desktop", "New folder")), true, directoryId);
}

QString DesktopModel::createFile(const QString& templatePath, const QString& templateKey, const QString& directoryId)
{
    const auto name = templatePath.isEmpty() ? QCoreApplication::translate("Desktop", "New Text Document.txt")
                                             : QFileInfo(templatePath).fileName();
    return createItem(uniqueName(name), false, directoryId, templatePath, templateKey);
}

QString DesktopModel::createItem(
    const QString& name, bool folder, const QString& directoryId, const QString& source, const QString& key)
{
    const int fd = ::open(QFile::encodeName(m_dir).constData(), O_DIRECTORY | O_PATH | O_CLOEXEC);
    if (fd < 0) {
        return {};
    }
    const auto closeParent = qScopeGuard([fd] { ::close(fd); });
    using namespace vela::files::removal;
    if (!directoryId.isEmpty() && directoryKey(directoryObject(fd)) != directoryId) {
        return {};
    }
    if (!source.isEmpty()) {
        vela::files::copyTemplate(QThreadPool::globalInstance(), this, fd, name, source, key,
            [this, name](const auto& item) { itemCreated(name, false, item); });
        return {};
    }
    return itemCreated(name, folder, folder ? vela::files::newFolder(fd, name) : vela::files::newDocument(fd, name));
}

QString DesktopModel::itemCreated(const QString& name, bool folder, const vela::files::removal::Publication& item)
{
    if (!item.identity.valid() || item.identity.parent != vela::files::removal::directoryObject(m_dir)) {
        return {};
    }
    const QString path = QDir(m_dir).filePath(name);
    UndoStep step;
    step.label = QCoreApplication::translate("Desktop", "New");
    step.created.append(path);
    step.entries.insert(path, item.undo);
    if (folder) {
        step.newFolder = item.identity;
    }
    pushUndo(step);
    m_pendingSelect = path;
    m_pendingRename = true;
    m_pendingKey = vela::files::removal::entryKey(item.identity);
    reload();
    return path;
}

QVariantList DesktopModel::templates() const
{
    QVariantList out;
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::TemplatesLocation);
    if (dir.isEmpty() || QDir(dir) == QDir::home()) {
        return out;
    }
    static const QMimeDatabase mimes;
    for (const QFileInfo& info : QDir(dir).entryInfoList(QDir::Files, QDir::Name)) {
        const auto key = vela::files::removal::entryKey(info.absoluteFilePath());
        if (key.isEmpty()) {
            continue;
        }
        out.append(QVariantMap { { QStringLiteral("name"), info.completeBaseName() }, { QStringLiteral("key"), key },
            { QStringLiteral("icon"), mimes.mimeTypeForFile(info).iconName() },
            { QStringLiteral("path"), info.absoluteFilePath() } });
    }
    return out;
}

// --------------------------------------------------------- clipboard --

namespace {

void putFiles(const QStringList& paths, bool cut)
{
    QList<QUrl> urls;
    QByteArray gnome = cut ? "cut" : "copy";
    for (const QString& path : paths) {
        if (path == trashPath) {
            continue;
        }
        const QUrl url = QUrl::fromLocalFile(path);
        urls.append(url);
        gnome += '\n' + url.toEncoded();
    }
    if (urls.isEmpty()) {
        return;
    }
    auto* mime = new QMimeData;
    mime->setUrls(urls);
    // Like Dolphin and Nautilus: they say whether it's "cut" or "copy".
    mime->setData(QStringLiteral("application/x-kde-cutselection"), cut ? "1" : "0");
    mime->setData(QStringLiteral("x-special/gnome-copied-files"), gnome);
    QGuiApplication::clipboard()->setMimeData(mime);
}

} // namespace

void DesktopModel::copy(const QStringList& paths)
{
    putFiles(paths, false);
}

void DesktopModel::cut(const QStringList& paths)
{
    putFiles(paths, true);
}

bool DesktopModel::canPaste() const
{
    const QMimeData* mime = QGuiApplication::clipboard()->mimeData();
    if (!mime || !mime->hasUrls()) {
        return false;
    }
    const QList<QUrl> urls = mime->urls();
    return std::any_of(urls.cbegin(), urls.cend(), [](const QUrl& url) { return url.isLocalFile(); });
}

void DesktopModel::paste(const QString& directoryId)
{
    using namespace vela::files::removal;
    const auto folder = directoryKey(directoryObject(m_dir));
    if (folder.isEmpty() || (!directoryId.isEmpty() && directoryId != folder)) {
        return;
    }
    const QMimeData* mime = QGuiApplication::clipboard()->mimeData();
    if (!mime || !mime->hasUrls()) {
        return;
    }
    const bool cut = mime->data(QStringLiteral("application/x-kde-cutselection")) == "1"
        || mime->data(QStringLiteral("x-special/gnome-copied-files")).startsWith("cut");
    QStringList sources;
    for (const QUrl& url : mime->urls()) {
        if (!url.isLocalFile() || !QFileInfo::exists(url.toLocalFile())) {
            continue;
        }
        const QFileInfo info(url.toLocalFile());
        if (cut && info.absoluteDir() == QDir(m_dir)) {
            continue; // already on the desktop
        }
        sources.append(info.absoluteFilePath());
    }
    if (startTrackedTransfer(sources, m_dir, cut ? 2 : 1, folder) && cut) {
        QGuiApplication::clipboard()->clear(); // only clear if handed to vela-files
    }
}

void DesktopModel::copyAsPath(const QStringList& paths)
{
    QStringList files = paths;
    files.removeAll(trashPath);
    QGuiApplication::clipboard()->setText(vela::shellArguments(files));
}

void DesktopModel::compress(const QStringList& paths, const QString& format, const QVariant& snapshot)
{
    using namespace vela::files;
    const auto targets = removal::commandTargets(paths, snapshot, false);
    QStringList keys;
    for (const auto& source : targets) {
        keys.append(removal::entryKey(source.identity));
    }
    startTrackedTransfer(paths, m_dir, int(TransferAction::Compress), {}, format, keys);
}

// ----------------------------------------------------------- dragging --

// Drag/drop and clipboard paste share exactly the same FileOps transport.
bool DesktopModel::drop(const QStringList& urls, const QString& target, qreal x, qreal y, int action)
{
    using namespace vela::files::removal;
    if (action < 0 || action > int(vela::files::TransferAction::Move)) return false;
    if (QGuiApplication::queryKeyboardModifiers() & Qt::ControlModifier) {
        if (action == int(vela::files::TransferAction::Move)) return false;
        action = int(vela::files::TransferAction::Copy);
    }
    const bool copyOnly = action == int(vela::files::TransferAction::Copy);
    if (copyOnly && target == trashPath) return false;
    const QString dir = target.isEmpty() ? m_dir : target;
    const auto folder = target == trashPath ? QString() : directoryKey(directoryObject(dir));
    if (target != trashPath && folder.isEmpty()) {
        qWarning("vela-shell: drop target is not a directory");
        return false;
    }
    QStringList sources;
    for (const QString& text : urls) {
        const QUrl url(text);
        const QFileInfo info(url.toLocalFile());
        if (url.isLocalFile() && (info.exists() || info.isSymLink())) {
            sources.append(info.absoluteFilePath());
        } else if (copyOnly) {
            return false;
        }
    }
    if (sources.isEmpty()) {
        return false;
    }
    if (target == trashPath) {
        trash(sources);
        return true;
    }

    QStringList valid;
    for (const QString& source : std::as_const(sources)) {
        // Filtering out an enclosing folder would hide an original from
        // Explorer's replacement checks for the rest of the selection.
        if (source == dir || dir.startsWith(source + u'/')) return false;
        // A copy in the same folder gets a fresh name, as in Explorer.
        if (!copyOnly && QFileInfo(source).absolutePath() == QDir(dir).absolutePath()) {
            continue;
        }
        valid.append(source);
    }
    if (!startTrackedTransfer(valid, dir, action, folder)) {
        return false;
    }
    // Retain requested icon placement for conflict-free drops onto the desktop.
    // FileOps will handle collisions itself via the common conflict dialog.
    if (target.isEmpty()) {
        int placed = 0;
        for (const QString& source : std::as_const(valid)) {
            const QString name = QFileInfo(source).fileName();
            if (QFileInfo::exists(QDir(dir).filePath(name))) {
                continue;
            }
            if (!m_autoArrange) {
                savePosition(name, QPointF(std::max(0.0, x), std::max(0.0, y + placed * cellHeight())));
                ++placed;
            }
            if (m_pendingSelect.isEmpty()) {
                m_pendingSelect = QDir(dir).filePath(name);
                m_pendingRename = false;
            }
        }
    }
    return true;
}

#include "moc_desktopmodel.cpp"
