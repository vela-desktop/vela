// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "iconprovider.h"
#include "qwayland-vela-toplevel-icon-v1.h"

#include <QHash>
#include <QImage>
#include <QtWaylandClient/QWaylandClientExtensionTemplate>

// An icon can arrive before either window list has reported the identifier.
// Its lifetime is that of the protocol entry, ending at reset or unmap.
class WindowIcons : public QWaylandClientExtensionTemplate<WindowIcons>, public QtWayland::vela_toplevel_icon_v1 {
    Q_OBJECT

public:
    WindowIcons();
    ~WindowIcons() override;

    Q_INVOKABLE QString key(const QStringList& identifiers, const QString& appId, const QString& desktopIcon) const;

signals:
    void changed(const QString& identifier);

protected:
    void vela_toplevel_icon_v1_image(const QString& identifier, const QString& name, uint32_t width, uint32_t height,
        int32_t pixels, uint32_t preferred) override;
    void vela_toplevel_icon_v1_named(const QString& identifier, const QString& name, uint32_t preferred) override;

private:
    friend class WindowIconProvider;
    struct Icon {
        QString name;
        QImage image;
        quint64 revision = 0;
        bool preferred = false;
    };
    void replace(const QString& identifier, const QString& name, const QImage& image, bool preferred);
    QHash<QString, Icon> m_icons;
    quint64 m_revision = 0;
};

// WindowIcon.qml requests these synchronously, on the protocol's GUI thread.
class WindowIconProvider : public IconProvider {
public:
    explicit WindowIconProvider(const WindowIcons* icons)
        : m_icons(icons)
    {
    }

    QPixmap requestPixmap(const QString& id, QSize* size, const QSize& requestedSize) override;

private:
    const WindowIcons* m_icons;
};
