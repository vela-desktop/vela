// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QMultiHash>
#include <QObject>
#include <QString>

#include <functional>
#include <utility>

class QWindow;
struct vela_surface_discovery_v1;
struct vela_surface_watch_v1;
struct wl_surface;

// One watch per showing of a registered window. Only use the borrowed
// surface synchronously in ready(). Later users can request a fresh event.
class SurfaceWatch final : public QObject {
    Q_OBJECT

public:
    // Shared by the windows on one display connection. A role alone
    // cannot identify its window if another showing wants the same key.
    struct Connection {
        vela_surface_discovery_v1* manager = nullptr;
        QMultiHash<std::pair<QString, QString>, SurfaceWatch*> owners;
    };

    static SurfaceWatch* get(QWindow* window);
    ~SurfaceWatch() override;
    void setRole(const QString& scope, std::function<QString()> requestedOutput);
    void setConnection(Connection* connection);
    void refresh();
    // Currently known surface for this showing, or null if not yet discovered
    // or hidden. Valid only synchronously until lost()/Hide/SurfaceAboutToBeDestroyed.
    wl_surface* surface() const { return m_surface; }
    bool isWatching() const { return m_watch != nullptr; }

signals:
    void ready(wl_surface* surface);
    void lost();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    explicit SurfaceWatch(QWindow* window);
    void start();
    void subscribe();
    void unsubscribe();
    void stop();

    QWindow* m_window;
    Connection* m_connection = nullptr;
    vela_surface_watch_v1* m_watch = nullptr;
    wl_surface* m_surface = nullptr;
    QString m_scope;
    std::function<QString()> m_requestedOutput;
    QString m_output;
    bool m_showing = false;
    bool m_pending = false;
};
