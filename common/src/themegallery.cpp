// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-FileCopyrightText: 2026 Lowell137
// SPDX-License-Identifier: GPL-3.0-or-later

#include "themefile.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QUrl>

namespace vela::themes {

QVariantList available(const QString& surface)
{
    const Layer layer = layerFor(surface);
    if (layer >= LayerCount) {
        return {};
    }
    QMap<QString, QString> files; // sorted by name; the first root wins, as in candidates()
    for (const QString& root : directories(layer)) {
        for (const QString& file : QDir(root).entryList({ QStringLiteral("*.conf") }, QDir::Files)) {
            if (!files.contains(file.chopped(5)) && validName(file.chopped(5))) {
                files.insert(file.chopped(5), root + u'/' + file);
            }
        }
    }
    QVariantList list;
    for (auto it = files.cbegin(); it != files.cend(); ++it) {
        QString text = it.key();
        QString author;
        QFile file(it.value());
        // A file too large isn't read (resolve() says why): its file name.
        if (file.size() <= maxFileSize && file.open(QIODevice::ReadOnly | QIODevice::Text)) {
            // The leading comments: the name on the first line, the author below.
            for (bool first = true; !file.atEnd(); first = false) {
                const QString line = QString::fromUtf8(file.readLine()).trimmed();
                if (!line.startsWith(u'#')) {
                    break;
                }
                const QString comment = line.mid(1).trimmed();
                const qsizetype colon = comment.indexOf(u':');
                if (first && colon > 0) {
                    text = comment.left(colon).trimmed();
                } else if (comment.startsWith(QLatin1String("Original author:"))) {
                    author = comment.mid(16).trimmed();
                }
            }
        }
        const QVariantMap entry { { QStringLiteral("name"), it.key() }, { QStringLiteral("text"), text },
            { QStringLiteral("author"), author } };
        if (layer == Theme && it.key() == defaultTheme()) {
            list.prepend(entry);
        } else {
            list.append(entry);
        }
    }
    return list;
}

// The pictures of themes and styles, made by scripts/theme-pictures.py, in
// themes/screenshots/:
//   themes/<theme>.png              the desktop in a theme
//   themes/<theme>/<surface>.png    a surface as the theme draws it
//   <surface>/<style>.png           a style
// with two pictures in place of the .png for quick settings and the
// notification center, -qs.png and -nc.png. Each name has a place of its own:
// no theme's or style's name picks another's pictures. Your own themes and
// styles may have theirs in ~/.config/vela/themes/screenshots/, which wins
// over the installed ones. As file URLs; none when there is no picture.
static QStringList pictures(const QString& directory, const QString& name, bool panels)
{
    QStringList urls;
    const QString dir = QStringLiteral("vela/themes/screenshots/") + directory + u'/';
    const QStringList files = panels
        ? QStringList { name + QStringLiteral("-qs.png"), name + QStringLiteral("-nc.png") }
        : QStringList { name + QStringLiteral(".png") };
    for (const QString& file : files) {
        QString path = QStandardPaths::locate(QStandardPaths::GenericConfigLocation, dir + file);
        if (path.isEmpty()) {
            path = QStandardPaths::locate(QStandardPaths::GenericDataLocation, dir + file);
        }
        if (!path.isEmpty()) {
            urls.append(QUrl::fromLocalFile(path).toString());
        }
    }
    return urls;
}

QStringList pictureDirectories()
{
    QStringList dirs;
    for (const QString& root : directories(Theme)) {
        const QString shots = root + QStringLiteral("/screenshots");
        if (!QFileInfo(shots).isDir()) {
            continue;
        }
        dirs.append(shots);
        for (QDirIterator it(shots, QDir::Dirs | QDir::NoDotAndDotDot, QDirIterator::Subdirectories); it.hasNext();) {
            dirs.append(it.next());
        }
    }
    return dirs;
}

QVariantList gallery(const QString& surface)
{
    QVariantList list;
    const Layer layer = layerFor(surface);
    if (layer >= LayerCount) {
        return list;
    }
    const QString directory = layer == Theme ? QStringLiteral("themes") : surface;
    for (const QVariant& entry : available(surface)) {
        QVariantMap item = entry.toMap();
        item.insert(QStringLiteral("images"),
            pictures(directory, item.value(QStringLiteral("name")).toString(), layer == Notifications));
        list.append(item);
    }
    return list;
}

QVariantMap themeSurfacePictures(const QString& theme, const QString& surface)
{
    const Layer layer = layerFor(surface);
    if (!validName(theme) || layer == Theme || layer >= LayerCount) {
        return {};
    }
    const QStringList files = resolve(theme, Theme).files;
    for (const QString& file : files) {
        const QString name = QFileInfo(file).completeBaseName();
        if (const QStringList images = pictures(QStringLiteral("themes/") + name, surface, layer == Notifications);
            !images.isEmpty()) {
            return { { QStringLiteral("images"), images }, { QStringLiteral("from"), name } };
        }
    }
    return {};
}

QString displayName(const QString& surface, const QString& name)
{
    for (const QVariant& entry : available(surface)) {
        const QVariantMap item = entry.toMap();
        if (item.value(QStringLiteral("name")).toString() == name) {
            return item.value(QStringLiteral("text")).toString();
        }
    }
    return {};
}

} // namespace vela::themes
