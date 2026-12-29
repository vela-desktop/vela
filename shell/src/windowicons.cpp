// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "windowicons.h"
#include "windowiconname.h"
#include "../../common/steamgame.h"

#include <cerrno>
#include <unistd.h>

WindowIcons::WindowIcons()
    : QWaylandClientExtensionTemplate(1)
{
    initialize();
}

WindowIcons::~WindowIcons()
{
    if (isInitialized()) {
        destroy();
    }
}

void WindowIcons::vela_toplevel_icon_v1_image(
    const QString& identifier, const QString& name, uint32_t width, uint32_t height, int32_t pixels, uint32_t preferred)
{
    // At most 64 KiB from the compositor's shared memory. Take an owned
    // copy, so neither the fd nor a mapping survives dispatch.
    QImage image;
    if (width > 0 && width <= 128 && height > 0 && height <= 128) {
        image = QImage(int(width), int(height), QImage::Format_ARGB32_Premultiplied);
        qsizetype offset = 0;
        while (offset < image.sizeInBytes()) {
            const ssize_t count = pread(pixels, image.bits() + offset, image.sizeInBytes() - offset, offset);
            if (count < 0 && errno == EINTR) {
                continue;
            }
            if (count <= 0) {
                image = {};
                break;
            }
            offset += count;
        }
    }
    close(pixels);
    replace(identifier, name, image, preferred == 1);
}

void WindowIcons::vela_toplevel_icon_v1_named(const QString& identifier, const QString& name, uint32_t preferred)
{
    replace(identifier, name, {}, preferred == 1);
}

void WindowIcons::replace(const QString& identifier, const QString& name, const QImage& image, bool preferred)
{
    const QString safe = windowThemeName(name);
    if (!safe.isEmpty() || !image.isNull()) {
        m_icons.insert(identifier, { safe, image, ++m_revision, preferred });
    } else if (!m_icons.remove(identifier)) {
        return;
    }
    emit changed(identifier);
}

QString WindowIcons::key(const QStringList& identifiers, const QString& appId, const QString& desktopIcon) const
{
    // Keep each field a single URL component, even a desktop file's absolute
    // path. In particular a client cannot inject a different field.
    const auto encode = [](const QString& value) {
        return QString::fromLatin1(value.toUtf8().toBase64(QByteArray::Base64UrlEncoding));
    };
    QString result = encode(appId) + u'/' + encode(desktopIcon);
    for (const QString& id : identifiers) {
        const auto it = m_icons.constFind(id);
        if (it != m_icons.cend()) {
            result += u'/' + QString::number(it->revision) + u'.' + encode(id);
        }
    }
    return result;
}

QPixmap WindowIconProvider::requestPixmap(const QString& id, QSize* size, const QSize& requestedSize)
{
    // v<theme revision>/<light or dark>/<app_id>/<desktop icon>[/<revision>.<identifier>...]
    const auto decode = [](const QString& field) {
        return QString::fromUtf8(QByteArray::fromBase64(field.toLatin1(), QByteArray::Base64UrlEncoding));
    };
    const QStringList fields = id.split(u'/');
    const bool light = fields.value(1) == QLatin1String("l");
    const int extent = requestedSize.isValid() ? std::max({ requestedSize.width(), requestedSize.height(), 8 }) : 64;
    const QString appId = windowThemeName(decode(fields.value(2)));
    const QString primary = decode(fields.value(3));
    // A pinned launcher with no window keeps the ordinary icon provider's
    // theme fallbacks. Otherwise try exact names before the window pixels.
    const bool launcherOnly = appId.isEmpty() && fields.size() == 4;
    QPixmap result;
    const auto attempt = [&](const QString& name) {
        if (result.isNull() && !name.isEmpty()) {
            result = draw(name, extent, light, launcherOnly);
        }
    };
    // An explicit xdg-toplevel-icon overrides the launcher until reset.
    // X11 icons are a fallback. Within each set, take the most recent
    // usable icon among the windows represented by this button.
    const auto attemptWindows = [&](bool preferred) {
        for (qsizetype i = 4; result.isNull() && i < fields.size(); ++i) {
            const auto it = m_icons->m_icons.constFind(decode(fields[i].section(u'.', 1)));
            if (it == m_icons->m_icons.cend() || it->preferred != preferred
                || it->revision != fields[i].section(u'.', 0, 0).toULongLong()) {
                continue;
            }
            attempt(it->name);
            if (result.isNull() && !it->image.isNull()) {
                result =
                    QPixmap::fromImage(it->image.scaled(extent, extent, Qt::KeepAspectRatio, Qt::SmoothTransformation));
            }
        }
    };
    attemptWindows(true);
    attempt(primary);
    if (appId != primary) {
        attempt(appId);
    }
    char steam[VELA_STEAM_APP_ID_SIZE];
    if (result.isNull() && vela_steam_icon_name(appId.toUtf8().constData(), steam)) {
        attempt(QString::fromLatin1(steam));
    }
    attemptWindows(false);
    if (result.isNull()) {
        attempt(QStringLiteral("application-x-executable"));
    }
    if (size) {
        *size = result.size();
    }
    return result;
}

#include "moc_windowicons.cpp"
