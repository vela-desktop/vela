// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QObject>
#include <QString>

#include <functional>

class QWindow;
struct vela_surface_discovery_v1;
struct vela_surface_watch_v1;
struct wl_surface;

// One watch per showing of a registered window. Only use the borrowed
// surface synchronously in ready(). Later users can request a fresh event.
class SurfaceWatch final : public QObject {
    Q_OBJECT

public:
    static SurfaceWatch* get(QWindow* window);
    ~SurfaceWatch() override;
    void setRole(const QString& scope, std::function<QString()> requestedOutput);
    void setManager(vela_surface_discovery_v1* manager);
    void refresh();
    // Currently known surface for this showing, or null if not yet discovered
    // or hidden. Valid only synchronously until lost()/Hide/SurfaceAboutToBeDestroyed.
    wl_surface* surface() const { return m_available ? m_surface : nullptr; }
    bool isWatching() const { return m_watch != nullptr; }

signals:
    void ready(wl_surface* surface);
    void lost();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    explicit SurfaceWatch(QWindow* window);
    void start();
    void stop();

    QWindow* m_window;
    vela_surface_discovery_v1* m_manager = nullptr;
    vela_surface_watch_v1* m_watch = nullptr;
    wl_surface* m_surface = nullptr;
    QString m_scope;
    std::function<QString()> m_requestedOutput;
    bool m_available = false;
    bool m_pending = false;
};
