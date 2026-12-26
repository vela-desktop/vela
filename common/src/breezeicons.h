// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QList>
#include <QStandardPaths>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <cstdlib>
#include <optional>
#include <tuple>

// Breeze's drawing of an icon the theme in use lacks (iconprovider.h), found
// in Breeze's own directories. Not through QIcon: its fallback theme belongs
// to the whole process, and an Image with asynchronous: true asks for its icon
// from another thread. Meanwhile QIcon::hasThemeIcon() would find Breeze's
// names in every theme, and Files remembers what it answers.
namespace vela::icons {

// Where icon themes are: ~/.icons (the legacy place, which Settings offers
// themes from too), then the XDG data directories.
inline QStringList themeDirectories()
{
    QStringList directories { QDir::homePath() + QStringLiteral("/.icons") };
    for (const QString& data : QStandardPaths::standardLocations(QStandardPaths::GenericDataLocation)) {
        directories.append(data + QStringLiteral("/icons"));
    }
    return directories;
}

// A directory of a theme's index.theme, and the sizes it's drawn for.
struct IconDirectory {
    QString path;
    int size = 0; // what they're drawn at
    int smallest = 0; // and what they're good for
    int largest = 0;
    int scale = 1;

    // How far its drawings are from `pixels`; 0: made for that size.
    int distance(int pixels) const { return std::max({ 0, smallest * scale - pixels, pixels - largest * scale }); }
};

// The directories in the index.theme of `theme`, a theme's directory.
inline QList<IconDirectory> readIconDirectories(const QString& theme)
{
    QFile file(theme + QStringLiteral("/index.theme"));
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    QList<IconDirectory> directories;
    // The keys come in any order: the sizes are settled at a section's end.
    bool scalable = false;
    std::optional<int> smallest;
    std::optional<int> largest;
    const auto endSection = [&] {
        if (!directories.isEmpty()) {
            IconDirectory& directory = directories.last();
            directory.smallest = scalable ? smallest.value_or(directory.size) : directory.size;
            directory.largest = scalable ? largest.value_or(directory.size) : directory.size;
        }
        scalable = false;
        smallest.reset();
        largest.reset();
    };
    while (!file.atEnd()) {
        const QString line = QString::fromUtf8(file.readLine()).trimmed();
        if (line.startsWith(u'[') && line.endsWith(u']')) {
            endSection();
            const QString name = line.mid(1, line.size() - 2);
            directories.append({ name == QLatin1String("Icon Theme") ? QString() : theme + u'/' + name });
            continue;
        }
        const qsizetype equals = line.indexOf(u'=');
        if (directories.isEmpty() || equals < 0) {
            continue;
        }
        IconDirectory& directory = directories.last();
        const QString key = line.first(equals).trimmed();
        const QString value = line.sliced(equals + 1).trimmed();
        if (key == QLatin1String("Size")) {
            directory.size = value.toInt();
        } else if (key == QLatin1String("Scale")) {
            directory.scale = std::max(1, value.toInt());
        } else if (key == QLatin1String("Type")) {
            scalable = value == QLatin1String("Scalable");
        } else if (key == QLatin1String("MinSize")) {
            smallest = value.toInt();
        } else if (key == QLatin1String("MaxSize")) {
            largest = value.toInt();
        }
    }
    endSection();
    directories.removeIf(
        [](const IconDirectory& directory) { return directory.path.isEmpty() || directory.largest <= 0; });
    return directories;
}

// The file of Breeze's drawing of the first of `names` it has, for a square of
// `pixels`, in the light or dark variant (which inherits the light one). With
// `colored` the smallest one drawn at `pixels` or larger, as in
// IconProvider::drawingSize(): the smaller ones and their HiDPI copies, which
// are monochrome, only when there's no other.
// Empty: Breeze isn't installed, or has none of them.
inline QString breezeIcon(const QStringList& names, int pixels, bool light, bool colored)
{
    // Read once per thread: nothing is shared with the GUI's.
    thread_local QHash<QString, QList<IconDirectory>> indexes;
    QList<QList<IconDirectory>> themes;
    const QStringList variants = light ? QStringList { QStringLiteral("breeze") }
                                       : QStringList { QStringLiteral("breeze-dark"), QStringLiteral("breeze") };
    const QStringList roots = themeDirectories();
    for (const QString& variant : variants) {
        for (const QString& root : roots) {
            const QString theme = root + u'/' + variant;
            auto index = indexes.find(theme);
            if (index == indexes.end()) {
                const QList<IconDirectory> read = readIconDirectories(theme);
                if (read.isEmpty()) {
                    continue; // asked again: it may be installed later
                }
                index = indexes.insert(theme, read);
            }
            QList<IconDirectory> directories = index.value();
            // The nearest size. Of those good for it, the one drawn at it (48
            // before a scalable 32), then not the HiDPI copy of a smaller one
            // (32 before 16@2x).
            const auto rank = [&](const IconDirectory& directory) {
                const bool monochrome = colored && (directory.scale > 1 || directory.size < pixels);
                const int distance = colored && !monochrome ? 0 : directory.distance(pixels);
                const int drawnAt = directory.size * directory.scale;
                return std::tuple(monochrome, distance, std::abs(drawnAt - pixels), directory.scale);
            };
            std::stable_sort(directories.begin(), directories.end(),
                [&](const IconDirectory& a, const IconDirectory& b) { return rank(a) < rank(b); });
            themes.append(directories);
        }
    }
    for (const QString& name : names) {
        if (name.isEmpty() || name.contains(u'/')) {
            continue;
        }
        for (const QList<IconDirectory>& directories : std::as_const(themes)) {
            for (const IconDirectory& directory : directories) {
                for (const QLatin1String suffix : { QLatin1String(".svg"), QLatin1String(".png") }) {
                    const QString file = directory.path + u'/' + name + suffix;
                    if (QFileInfo::exists(file)) {
                        return file;
                    }
                }
            }
        }
    }
    return {};
}

} // namespace vela::icons
