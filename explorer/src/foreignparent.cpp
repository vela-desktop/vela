// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "foreignparent.h"

#include "surfacewatch.h"
#include "xdg-foreign-unstable-v2-client-protocol.h"

#include <QGuiApplication>
#include <QTimer>
#include <QWindow>
#include <QtGui/qguiapplication_platform.h>

#include <cstring>
#include <utility>
#include <wayland-client.h>

namespace vela::files {
namespace {

class ForeignParent final : public QObject {
public:
    ForeignParent(QWindow* window, wl_display* display, QByteArray handle)
        : QObject(window)
        , m_window(window)
        , m_handle(std::move(handle))
    {
        // Reuse the toolkit's watch. Two separate toplevel watches would
        // make discovery ambiguous on this connection.
        SurfaceWatch* watch = SurfaceWatch::get(window);
        connect(watch, &SurfaceWatch::ready, this, [this](wl_surface* surface) {
            if (m_parent && !m_set) {
                zxdg_imported_v2_set_parent_of(m_parent, surface);
                m_set = true;
            }
        });
        connect(watch, &SurfaceWatch::lost, this, [this] { m_set = false; });

        // Also orders the registry events for the earlier effects watch.
        // Never block the GUI thread in a Wayland roundtrip.
        m_registry = wl_display_get_registry(display);
        static const wl_registry_listener globals { global, removed };
        wl_registry_add_listener(m_registry, &globals, this);
        m_sync = wl_display_sync(display);
        static const wl_callback_listener barrier { ready };
        wl_callback_add_listener(m_sync, &barrier, this);
        QTimer::singleShot(500, this, [this] { present(); });
    }

    ~ForeignParent() override
    {
        stopDiscovery();
        release();
    }

private:
    static void global(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t)
    {
        auto* self = static_cast<ForeignParent*>(data);
        if (!self->m_parent && !std::strcmp(interface, zxdg_importer_v2_interface.name)) {
            auto* importer =
                static_cast<zxdg_importer_v2*>(wl_registry_bind(registry, name, &zxdg_importer_v2_interface, 1));
            self->m_parent = zxdg_importer_v2_import_toplevel(importer, self->m_handle.constData());
            static const zxdg_imported_v2_listener listener { retired };
            zxdg_imported_v2_add_listener(self->m_parent, &listener, self);
            zxdg_importer_v2_destroy(importer);
        }
    }

    static void removed(void*, wl_registry*, uint32_t) { }

    static void ready(void* data, wl_callback*, uint32_t) { static_cast<ForeignParent*>(data)->present(); }

    static void retired(void* data, zxdg_imported_v2*) { static_cast<ForeignParent*>(data)->release(); }

    void release()
    {
        if (m_parent) {
            zxdg_imported_v2_destroy(std::exchange(m_parent, nullptr));
        }
    }

    void stopDiscovery()
    {
        if (m_sync) {
            wl_callback_destroy(std::exchange(m_sync, nullptr));
            wl_registry_destroy(std::exchange(m_registry, nullptr));
        }
    }

    void present()
    {
        if (m_sync) {
            stopDiscovery();
            m_window->show();
        }
    }

    QWindow* m_window;
    QByteArray m_handle;
    wl_registry* m_registry = nullptr;
    wl_callback* m_sync = nullptr;
    zxdg_imported_v2* m_parent = nullptr;
    bool m_set = false;
};

} // namespace

void showPicker(QWindow* window, const QString& parent, bool modal)
{
    window->setFlag(Qt::Dialog);
    window->setModality(modal ? Qt::ApplicationModal : Qt::NonModal);
    auto* wayland = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
    if (wayland && wayland->display() && parent.startsWith(QLatin1String("wayland:")) && parent.size() > 8
        && parent.size() <= 1024 && !parent.contains(QChar::Null)) {
        new ForeignParent(window, wayland->display(), parent.mid(8).toUtf8());
    } else {
        window->show();
    }
}

} // namespace vela::files
