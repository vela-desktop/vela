// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "../../lock/background.h"
#include "../../lock/drawing.h"
#include "clockformat.h"
#include "dates.h"
#include "preferences.h"

#include <QMutex>
#include <QQuickImageProvider>

// A snapshot of the lock's clock, using the lock's own painter and settings.
// The image loader thread only reads files and paints. No session or player
// is contacted to show the preview.
class LockPreview : public QQuickImageProvider {
public:
    explicit LockPreview(const Preferences& prefs)
        : QQuickImageProvider(Image, ForceAsynchronousImageLoading)
        , m_lockWallpaper(prefs.lockWallpaper())
    {
        // Preferences can see a newer choice than Qt's file cache. Copy
        // it on the GUI thread before the page requests its next image.
        connect(&prefs, &Preferences::lockScreenChanged, this, [this, &prefs] {
            QMutexLocker locker(&m_mutex);
            m_lockWallpaper = prefs.lockWallpaper();
        });
    }

    QImage requestImage(const QString& id, QSize* size, const QSize&) override
    {
        const QSettings settings(QStringLiteral("Vela"), QStringLiteral("vela-shell"));
        vela::lock::Scene scene;
        scene.now = QDateTime::currentDateTime();
        scene.timeFormat = vela::clock::timeFormat(vela::clock::hour24(settings));
        scene.dateFormat = vela::dates::formats(vela::dates::chosenOrder(settings), QLocale()).fullDayMonth;
        scene.mediaControls = vela::lock::mediaControlsEnabled(settings);

        // A 1280 × 720 desktop at half scale, twice the thumbnail's resolution.
        const auto path = vela::lock::wallpaperPath(settings, lockWallpaper());
        const QImage background = vela::lock::wallpaperFor(path, 640, 360);
        QImage image(640, 360, QImage::Format_RGB32);
        // Use the mode that requested this image. A temporary file change
        // between two watcher updates must not paint the wrong mode.
        const auto look = vela::lock::configuredLook(settings, id.startsWith(QLatin1String("light/")));
        vela::lock::paint(image, background, {}, QSizeF(1280, 720), 60, look, scene);
        if (size) {
            *size = image.size();
        }
        return image;
    }

private:
    QString lockWallpaper()
    {
        QMutexLocker locker(&m_mutex);
        return m_lockWallpaper;
    }

    QMutex m_mutex;
    QString m_lockWallpaper;
};
