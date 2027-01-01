// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "asyncprocess.h"
#include "processlaunch.h"
#include "fileactions.h"
#include "mimeapps.h"

#include "links.h"
#include "permanentremoval.h"

#include <QCoreApplication>
#include <QClipboard>
#include <QGuiApplication>
#include <QMimeData>
#include <QMimeDatabase>
#include <QStandardPaths>
#include <QVariantMap>

namespace {

bool has(const char* program)
{
    return !QStandardPaths::findExecutable(QLatin1String(program)).isEmpty();
}

} // namespace

FileActions::FileActions(QObject* parent)
    : QObject(parent)
{
}

bool FileActions::canKdeConnect() const
{
    return has("kdeconnect-cli");
}

bool FileActions::canEmail() const
{
    return has("xdg-email");
}

/** Discover available KDE Connect recipients asynchronously and publish their names. */
void FileActions::findDevices()
{
    if (m_searching) {
        return;
    }
    m_searching = canKdeConnect();
    if (!m_searching && m_devices.isEmpty()) {
        return;
    }
    // A previous recipient may no longer be reachable.
    m_devices.clear();
    emit devicesChanged();
    if (!m_searching) {
        return;
    }
    // kdeconnect-cli -a --id-name-only: "<id> <name>", one per line.
    vela::runProcess(this, QStringLiteral("kdeconnect-cli"), { QStringLiteral("-a"), QStringLiteral("--id-name-only") },
        5000, [this](vela::ProcessResult result) {
            if (result.ok) {
                const auto lines = QString::fromUtf8(result.output).split(u'\n', Qt::SkipEmptyParts);
                for (const QString& line : lines) {
                    const qsizetype space = line.indexOf(u' ');
                    if (space > 0) {
                        m_devices.append(QVariantMap { { QStringLiteral("id"), line.left(space) },
                            { QStringLiteral("name"), line.mid(space + 1).trimmed() } });
                    }
                }
            }
            m_searching = false;
            emit devicesChanged();
        });
}

/** Share each selected path with the requested KDE Connect device. */
void FileActions::sendToDevice(const QString& id, const QStringList& paths)
{
    for (const QString& path : paths) {
        vela::process::startDetached(QStringLiteral("kdeconnect-cli"), { QStringLiteral("-d"), id, QStringLiteral("--share"), path });
    }
}

/** Open the user's mail client with each selected path as a separate attachment. */
void FileActions::sendByEmail(const QStringList& paths)
{
    QStringList arguments;
    for (const QString& path : paths) {
        arguments << QStringLiteral("--attach") << path;
    }
    vela::process::startDetached(QStringLiteral("xdg-email"), arguments);
}

QString FileActions::typeName(const QString& path) const
{
    static const QMimeDatabase mimes;
    return mimes.mimeTypeForFile(path).comment();
}

QString FileActions::iconFor(const QString& path) const
{
    static const QMimeDatabase mimes;
    return QFileInfo(path).isDir() ? QStringLiteral("folder") : mimes.mimeTypeForFile(path).iconName();
}

QString FileActions::extension(const QString& path) const
{
    const QString suffix = QFileInfo(path).suffix();
    return suffix.isEmpty() ? QString() : u'.' + suffix.toLower();
}

void FileActions::setDefaultApp(const QString& appId, const QString& path) const
{
    static const QMimeDatabase mimes;
    const QString mime = mimes.mimeTypeForFile(path).name();
    if (!mime.isEmpty() && !appId.isEmpty()) {
        MimeApps::setDefault({ mime }, appId);
    }
}

QString FileActions::directoryId(const QString& directory) const
{
    using namespace vela::files::removal;
    return directoryKey(directoryObject(directory));
}

QString FileActions::createShortcut(
    const QString& directory, const QString& target, const QString& name, const QString& directoryId) const
{
    QString error;
    const QString path = ::createShortcut(directory, target, name.trimmed(), &error, directoryId);
    return path.isEmpty() ? (error.isEmpty() ? QCoreApplication::translate("Desktop", "Couldn't create the shortcut.") : error) : QString();
}

QString FileActions::shortcutName(const QString& target, const QString& directory) const
{
    QString text = target.trimmed();
    if (text.startsWith(QLatin1String("~/"))) {
        text = QDir::homePath() + text.mid(1);
    }
    const QUrl url(text);
    if (!url.scheme().isEmpty() && url.scheme() != QLatin1String("file") && !text.startsWith(u'/')) {
        return url.host();
    }
    const QFileInfo info(url.isLocalFile() ? url.toLocalFile() : text);
    // Next to the original the name says it's a shortcut.
    if (info.absolutePath() == QDir(directory).absolutePath()) {
        const QString name = linkNameFor(info);
        return info.isDir() || info.suffix().isEmpty() ? name : name.chopped(info.suffix().size() + 1);
    }
    return info.isDir() ? info.fileName() : info.completeBaseName();
}

void FileActions::createLinks(const QStringList& paths, const QString& directory, const QVariant& snapshot) const
{
    using namespace vela::files::removal;
    const auto selected = commandTargets(paths, snapshot, false);
    for (const auto& source : selected) {
        if (source.identity.valid() && source.identity == identify(source.path)) {
            linkSelected(
                directory, source.path, linkNameFor(QFileInfo(source.path)), directoryKey(source.identity.parent));
        }
    }
}

bool FileActions::pasteLinks(const QString& directory, const QString& directoryId) const
{
    const QMimeData* mime = QGuiApplication::clipboard()->mimeData();
    if (!mime || !mime->hasUrls()) {
        return false;
    }
    bool any = false;
    for (const QUrl& url : mime->urls()) {
        if (url.isLocalFile() && QFileInfo::exists(url.toLocalFile())) {
            const QFileInfo info(url.toLocalFile());
            const auto name =
                info.absolutePath() == QDir(directory).absolutePath() ? linkNameFor(info) : info.fileName();
            any = !linkSelected(directory, info.absoluteFilePath(), name, directoryId).isEmpty() || any;
        }
    }
    return any;
}

bool FileActions::allFavorites(const QStringList& paths) const
{
    return ::allFavorites(paths);
}

void FileActions::setFavorites(const QStringList& paths, bool on) const
{
    ::setFavorites(paths, on);
}
