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
#include <utility>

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
        const auto name = identify(path);
        auto target = name;
        if (info.isSymLink()) {
            // Permissions follow the link, while rename addresses the link itself.
            const int fd = ::open(QFile::encodeName(path).constData(), O_PATH | O_CLOEXEC);
            target = identify(fd, name.parent);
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
        out.insert(QStringLiteral("entryKey"), entryKey(m_entries.first().name));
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

QString FileProperties::setAttributes(int token, int readOnly, int permissions)
{
    using namespace vela::files::removal;
    if (token != m_token || (readOnly < 0 && permissions < 0)) {
        return {};
    }
    for (const auto& entry : std::as_const(m_entries)) {
        if (!entry.name.valid() || !entry.target.valid()) {
            continue;
        }
        // Pin even unreadable files. A path-based chmod could follow a
        // replacement between checking its identity and changing its mode.
        const int fd = ::open(QFile::encodeName(entry.path).constData(), O_PATH | O_CLOEXEC);
        if (fd < 0) {
            continue;
        }
        const auto close = qScopeGuard([fd] { ::close(fd); });
        struct stat st { };
        if (::fstat(fd, &st) != 0 || identify(fd, entry.name.parent) != entry.target
            || identify(entry.path) != entry.name) {
            continue;
        }
        const auto mode = permissions >= 0 ? (st.st_mode & ~mode_t(0777)) | mode_t(permissions & 0777)
            : readOnly                     ? st.st_mode & ~mode_t(0222)
                                           : st.st_mode | mode_t(0200);
        const auto pinned = QByteArray("/proc/self/fd/") + QByteArray::number(fd);
        if (::chmod(pinned.constData(), mode) != 0 || m_entries.size() != 1) {
            continue;
        }
        // chmod changes ctime. Only refresh the key from the very same object.
        const auto current = entry.name == entry.target ? identify(fd, entry.name.parent) : entry.name;
        return current == identify(entry.path) ? entryKey(current) : QString();
    }
    return {};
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
