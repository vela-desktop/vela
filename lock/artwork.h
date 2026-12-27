// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "background.h"
#include "wallpaperblur.h"

#include <QThreadPool>

#include <functional>
#include <memory>

namespace vela::lock {

// Only the GUI thread accesses these fields. Equal outputs can share both
// images. Dropping the last owner invalidates outstanding work on a resize.
struct Artwork {
    QSize size;
    uint32_t scale = 120;
    QImage sharp;
    QImage blurred;
};

class ArtworkLoader : public QObject {
public:
    ArtworkLoader() { m_pool.setMaxThreadCount(2); }

    ~ArtworkLoader() override
    {
        m_pool.clear();
        // Keep the receiver of the queued deliveries alive until all jobs end.
        m_pool.waitForDone();
    }

    std::function<void(const Artwork&)> changed;
    std::function<void(const QImage&)> avatarReady;

    void loadAvatar(const QString& user)
    {
        m_pool.start([this, user] {
            const QImage avatar = accountAvatar(user);
            if (!avatar.isNull()) {
                QMetaObject::invokeMethod(this, [this, avatar] { avatarReady(avatar); }, Qt::QueuedConnection);
            }
        });
    }

    std::shared_ptr<Artwork> request(const QString& path, QSize size, uint32_t scale)
    {
        auto result = std::make_shared<Artwork>(Artwork { size, scale, {}, {} });
        const std::weak_ptr<Artwork> target = result;
        m_pool.start([this, target, path, size, scale] {
            if (target.expired()) {
                return;
            }
            const QImage sharp = wallpaperFor(path, size.width(), size.height());
            deliver(target, sharp, false);
            if (!target.expired()) {
                deliver(target, blurWallpaper(sharp, scale), true);
            }
        });
        return result;
    }

private:
    void deliver(const std::weak_ptr<Artwork>& target, const QImage& image, bool blur)
    {
        QMetaObject::invokeMethod(
            this,
            [this, target, image, blur] {
                if (const auto art = target.lock()) {
                    (blur ? art->blurred : art->sharp) = image;
                    changed(*art);
                }
            },
            Qt::QueuedConnection);
    }

    QThreadPool m_pool;
};

} // namespace vela::lock
