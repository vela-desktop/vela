// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Shared with Settings' preview. Resolve the choice once per lock. When an
// independent picture disappears, never substitute a personal desktop photo.
#include "defaults.h"

#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QPainter>
#include <QSettings>
#include <QSvgRenderer>

namespace vela::lock {

inline QString wallpaperPath(const QSettings& settings, const QString& lockWallpaper)
{
    QString path = qEnvironmentVariable("VELA_WALLPAPER");
    if (path.isEmpty()) {
        path = lockWallpaper;
    }
    if (path.isEmpty()) {
        path = settings.value(QStringLiteral("appearance/wallpaper")).toString();
    }
    return path.isEmpty() ? vela::defaults::wallpaper() : path;
}

inline QString wallpaperPath(const QSettings& settings)
{
    return wallpaperPath(settings, settings.value(QStringLiteral("lock/wallpaper")).toString());
}

inline bool mediaControlsEnabled(const QSettings& settings)
{
    return settings.value(QStringLiteral("lock/mediaControls")).toString() == QLatin1String("true");
}

// Read regular local files only. Crop to fill, keeping the aspect ratio
// after applying the picture's EXIF orientation.
inline QImage readPicture(const QString& path, QSize target)
{
    if (!QFileInfo(path).isFile() || target.isEmpty()) {
        return {};
    }
    QImage image(target, QImage::Format_RGB32);
    if (image.isNull()) {
        return {};
    }
    image.fill(QColor(6, 24, 45));
    QPainter painter(&image);
    painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
    const auto fill = [target](QSizeF size) {
        size.scale(target, Qt::KeepAspectRatioByExpanding);
        return QRectF(
            (target.width() - size.width()) / 2, (target.height() - size.height()) / 2, size.width(), size.height());
    };
    if (path.endsWith(QLatin1String(".svg"), Qt::CaseInsensitive)
        || path.endsWith(QLatin1String(".svgz"), Qt::CaseInsensitive)) {
        QSvgRenderer svg(path);
        if (!svg.isValid() || svg.viewBoxF().isEmpty()) {
            return {};
        }
        svg.render(&painter, fill(svg.viewBoxF().size()));
    } else {
        QImageReader reader(path);
        reader.setAutoTransform(true);
        const QSize original = reader.size();
        if (original.isEmpty()) {
            return {};
        }
        if (reader.transformation().testFlag(QImageIOHandler::TransformationRotate90)) {
            target.transpose();
        }
        const QSize crop = target.scaled(original, Qt::KeepAspectRatio);
        reader.setClipRect(
            QRect(QPoint((original.width() - crop.width()) / 2, (original.height() - crop.height()) / 2), crop));
        reader.setScaledSize(target);
        const QImage source = reader.read();
        if (source.isNull()) {
            return {};
        }
        painter.drawImage(fill(source.size()), source);
    }
    painter.end();
    return image;
}

inline QImage wallpaperFor(const QString& path, int width, int height)
{
    const QSize size(width, height);
    QImage image = readPicture(path, size);
    if (image.isNull() && path != vela::defaults::wallpaper()) {
        image = readPicture(vela::defaults::wallpaper(), size);
    }
    if (image.isNull()) {
        image = QImage(size, QImage::Format_RGB32);
        image.fill(QColor(6, 24, 45));
    }
    return image;
}

inline QImage accountAvatar(const QString& user)
{
    const QSize size(384, 384);
    if (!user.isEmpty() && !user.contains(u'/')) {
        const QImage image = readPicture(QStringLiteral("/var/lib/AccountsService/icons/") + user, size);
        if (!image.isNull()) {
            return image;
        }
    }
    return readPicture(QDir::home().filePath(QStringLiteral(".face.icon")), size);
}

} // namespace vela::lock
