// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "fileproperties.h"
#include "dates.h"
#include "mimeapps.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImageReader>
#include <QLocale>
#include <QMetaObject>
#include <QMimeDatabase>
#include <QPointer>
#include <QProcess>
#include <QRunnable>
#include <QScopeGuard>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {

struct Count {
    qint64 bytes = 0;
    qint64 onDisk = 0;
    int files = 0;
    int folders = 0;
};

// Real size on disk: the blocks taken (sparse files, full blocks).
qint64 diskUsage(const QString& path)
{
    struct stat st {};
    return ::lstat(QFile::encodeName(path).constData(), &st) == 0 ? qint64(st.st_blocks) * 512 : 0;
}

void countInto(const QString& path, Count& count)
{
    const QFileInfo info(path);
    if (!info.isDir() || info.isSymLink()) {
        count.bytes += info.size();
        count.onDisk += diskUsage(path);
        ++count.files;
        return;
    }
    QDirIterator it(path, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
        QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const QFileInfo entry = it.fileInfo();
        if (entry.isDir() && !entry.isSymLink()) {
            ++count.folders;
        } else {
            count.bytes += entry.size();
            count.onDisk += diskUsage(entry.filePath());
            ++count.files;
        }
    }
}

QString dateText(const QDateTime& when)
{
    return when.isValid()
        ? QLocale().toString(when, vela::dates::Dates::instance()->written() + QStringLiteral(", HH:mm:ss"))
        : QString();
}

} // namespace

FileProperties::FileProperties(QObject* parent)
    : QObject(parent)
{
    m_pool.setMaxThreadCount(1);
}

QString FileProperties::formatSize(double bytes) const
{
    const QLocale locale;
    const QString shortForm = locale.formattedDataSize(qint64(bytes), 2, QLocale::DataSizeTraditionalFormat);
    return QCoreApplication::translate("Properties", "%1 (%2 bytes)").arg(shortForm, locale.toString(qint64(bytes)));
}

QVariantMap FileProperties::describe(const QStringList& paths)
{
    using namespace vela::files::removal;
    m_entries.clear();
    QVariantMap out;
    if (paths.isEmpty()) {
        return out;
    }
    static const QMimeDatabase mimes;
    const int token = ++m_token;
    out.insert(QStringLiteral("token"), token);
    out.insert(QStringLiteral("count"), int(paths.size()));

    bool anyDir = false;
    QStringList types;
    for (const QString& path : paths) {
        const QFileInfo info(path);
        const auto name = identifyForAttributes(path);
        auto target = name;
        if (info.isSymLink()) {
            // Permissions follow the link, while rename addresses the link itself.
            const int fd = ::open(QFile::encodeName(path).constData(), O_PATH | O_CLOEXEC);
            target = identifyForAttributes(fd, name.parent);
            if (fd >= 0) ::close(fd);
        }
        m_entries.append({ path, name, target });
        anyDir = anyDir || info.isDir();
        const QString type = info.isDir() ? QCoreApplication::translate("Properties", "File folder") : mimes.mimeTypeForFile(info).comment();
        if (!types.contains(type)) {
            types.append(type);
        }
    }
    out.insert(QStringLiteral("type"), types.size() == 1 ? types.first() : QCoreApplication::translate("Properties", "Multiple types"));
    out.insert(QStringLiteral("hasFolders"), anyDir);

    const QFileInfo first(paths.first());
    out.insert(QStringLiteral("location"), first.absolutePath());
    bool readOnly = true;
    for (const QString& path : paths) {
        readOnly = readOnly && !(QFileInfo(path).permissions() & QFileDevice::WriteOwner);
    }
    out.insert(QStringLiteral("readOnly"), readOnly);

    if (paths.size() == 1) {
        // A mount root can be chmod'ed, but never offer it for rename.
        auto& entry = m_entries.first();
        const auto& name = entry.name;
        if (name.valid() && name == identify(paths.constFirst())) {
            entry.canRename = true;
            out.insert(QStringLiteral("entryKey"), entryKey(name));
            const auto& target = entry.target;
            if (name != target) {
                out.insert(QStringLiteral("linkTargetKey"), entryKey(target));
            }
        }
        const QMimeType mime = mimes.mimeTypeForFile(first);
        out.insert(QStringLiteral("name"), first.fileName());
        out.insert(QStringLiteral("isDir"), first.isDir());
        out.insert(QStringLiteral("mime"), mime.name());
        out.insert(QStringLiteral("icon"), first.isDir() ? QStringLiteral("folder") : mime.iconName());
        if (!first.isDir() && !first.suffix().isEmpty()) {
            out.insert(QStringLiteral("type"), QStringLiteral("%1 (.%2)").arg(mime.comment(), first.suffix()));
        }
        out.insert(QStringLiteral("hidden"), first.fileName().startsWith(u'.'));
        out.insert(QStringLiteral("created"), dateText(first.birthTime()));
        out.insert(QStringLiteral("modified"), dateText(first.lastModified()));
        out.insert(QStringLiteral("accessed"), dateText(first.lastRead()));
        out.insert(QStringLiteral("owner"), first.owner());
        out.insert(QStringLiteral("group"), first.group());
        // The 9 chmod bits (owner, group, others × read, write, execute).
        struct stat st {};
        const int bits = ::stat(QFile::encodeName(first.absoluteFilePath()).constData(), &st) == 0
            ? int(st.st_mode & 0777)
            : 0;
        out.insert(QStringLiteral("permissions"), bits);
        out.insert(QStringLiteral("mine"), first.ownerId() == ::getuid());
        // Details: images say how large they are.
        QImageReader reader(first.absoluteFilePath());
        if (!first.isDir() && reader.canRead()) {
            const QSize size = reader.size();
            if (size.isValid()) {
                out.insert(QStringLiteral("imageSize"), QStringLiteral("%1 × %2").arg(size.width()).arg(size.height()));
            }
        }
        out.insert(QStringLiteral("mimeName"), mime.name());
    } else {
        out.insert(QStringLiteral("name"), QCoreApplication::translate("Properties", "%1 items").arg(paths.size()));
        out.insert(QStringLiteral("icon"), QStringLiteral("document-multiple"));
    }

    // Sizes: at once for files alone, in a thread if there are folders.
    if (!anyDir) {
        Count count;
        for (const QString& path : paths) {
            countInto(path, count);
        }
        out.insert(QStringLiteral("bytes"), double(count.bytes));
        out.insert(QStringLiteral("onDisk"), double(count.onDisk));
        out.insert(QStringLiteral("files"), count.files);
        out.insert(QStringLiteral("folders"), 0);
    } else {
        QPointer<FileProperties> self(this);
        m_pool.start([self, paths, token] {
            Count count;
            for (const QString& path : paths) {
                countInto(path, count);
            }
            QMetaObject::invokeMethod(
                self.data(),
                [self, token, count] {
                    if (self) {
                        emit self->sizeCounted(token, double(count.bytes), double(count.onDisk), count.files,
                            count.folders);
                    }
                },
                Qt::QueuedConnection);
        });
    }
    return out;
}

QVariantMap FileProperties::setAttributes(int token, int readOnly, int permissions)
{
    using namespace vela::files::removal;
    if (token != m_token || m_entries.isEmpty() || (readOnly < 0 && permissions < 0)) {
        return {};
    }
    QVariantMap result;
    // A chmod also advances ctime for every other name of this inode.
    // Accept only the transition observed on the pinned target in this batch.
    struct ModeChange {
        quint64 birth;
        quint64 before;
        quint64 after;

        bool advance(Entry& entry) const
        {
            if (entry.target.item.birth != birth || entry.target.change != before) {
                return false;
            }
            if (entry.name == entry.target) {
                entry.name.change = after;
            }
            entry.target.change = after;
            return true;
        }
    };
    const auto inode = [](const Entry& entry) { return qMakePair(entry.target.item.device, entry.target.item.inode); };
    QHash<QPair<quint64, quint64>, ModeChange> changes;
    bool reloadRequired = false;
    const auto apply = [&](Entry& entry) {
        if (!entry.name.valid() || !entry.target.valid()) {
            return false;
        }
        const auto key = inode(entry);
        const auto previous = changes.constFind(key);
        if (previous != changes.cend() && !previous->advance(entry)) {
            return false;
        }
        // Pin even unreadable files. A path-based chmod could follow a
        // replacement between checking its identity and changing its mode.
        const int fd = ::open(QFile::encodeName(entry.path).constData(), O_PATH | O_CLOEXEC);
        if (fd < 0) {
            return false;
        }
        const auto close = qScopeGuard([fd] { ::close(fd); });
        struct stat st { };
        if (::fstat(fd, &st) != 0 || identifyForAttributes(fd, entry.name.parent) != entry.target
            || identifyForAttributes(entry.path) != entry.name) {
            return false;
        }
        if (previous != changes.cend()) {
            return true;
        }
        auto mode = st.st_mode;
        if (permissions >= 0) {
            mode = (mode & ~mode_t(0777)) | mode_t(permissions & 0777);
        }
        if (readOnly >= 0) {
            mode = readOnly ? mode & ~mode_t(0222) : mode | mode_t(0200);
        }
        const auto pinned = QByteArray("/proc/self/fd/") + QByteArray::number(fd);
        const bool changed = ::chmod(pinned.constData(), mode) == 0;
        // chmod changes ctime. Keep the updated identity for a retry
        // after another item failed, without adopting a replacement.
        const auto current = identifyForAttributes(fd, entry.name.parent);
        if (!changed && current != entry.target) {
            return false;
        }
        const auto name = entry.name == entry.target ? current : entry.name;
        // Validate the name and its rename key in a single lookup.
        // Only a selection offered for rename needs to exclude mount roots.
        const auto observed = entry.canRename ? identify(entry.path) : identifyForAttributes(entry.path);
        // A write to the target leaves a symlink's identity unchanged.
        // Check the pinned file again after looking up the name.
        if (identifyForAttributes(fd, entry.name.parent) != current) {
            if (changed) {
                reloadRequired = true;
            }
            return false;
        }
        if (changed) {
            // Do not attribute a concurrent edit to our chmod.
            struct stat after { };
            if (current.item != entry.target.item || ::fstat(fd, &after) != 0 || after.st_size != st.st_size
                || after.st_mtim.tv_sec != st.st_mtim.tv_sec || after.st_mtim.tv_nsec != st.st_mtim.tv_nsec
                || (after.st_mode & 0777) != (mode & 0777)) {
                reloadRequired = true;
                return false;
            }
            if (m_entries.size() > 1) {
                changes.insert(key, { current.item.birth, entry.target.change, current.change });
            }
        }
        if (name != observed) {
            if (changed && (m_entries.size() == 1 || (name.item == observed.item && name.parent == observed.parent))) {
                reloadRequired = true;
            }
            return false;
        }
        entry.name = name;
        entry.target = current;
        if (m_entries.size() == 1) {
            // Write access to the parent can still permit rename when
            // the caller does not own the file and chmod was refused.
            if (entry.canRename) {
                result.insert(QStringLiteral("entryKey"), entryKey(name));
                if (name != current) {
                    result.insert(QStringLiteral("linkTargetKey"), entryKey(current));
                }
            }
            if (changed) {
                result.insert(QStringLiteral("permissions"), int(mode & 0777));
            }
        }
        return changed;
    };
    bool success = true;
    for (auto& entry : m_entries) {
        if (!apply(entry)) {
            success = false;
        }
    }
    if (reloadRequired) {
        // The mode may already be on disk. Retire this snapshot before
        // another Apply can operate on any part of the selection.
        m_entries.clear();
        result.insert(QStringLiteral("reloadRequired"), true);
    } else if (!success && !changes.isEmpty()) {
        // An alias may have been unreachable before another name changed
        // its inode. Carry that change into retries without trusting its path.
        for (auto& entry : m_entries) {
            const auto change = changes.constFind(inode(entry));
            if (change != changes.cend()) {
                change->advance(entry);
            }
        }
    }
    result.insert(QStringLiteral("success"), success);
    return result;
}

void FileProperties::setDefaultApp(const QString& path, const QString& desktopId)
{
    static const QMimeDatabase mimes;
    const QString mime = mimes.mimeTypeForFile(path).name();
    // mimeapps.list, the same KDE, GNOME and xdg-open read.
    if (!mime.isEmpty()) {
        MimeApps::setDefault({ mime }, desktopId);
    }
}

#include "moc_fileproperties.cpp"
