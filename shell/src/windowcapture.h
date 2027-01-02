// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QHash>
#include <QImage>
#include <QObject>
#include "windowpreviews.h"
#include <QString>
#include <QStringList>
#include <QVariantList>

struct vela_capture_job;
struct wl_registry;
struct wl_shm;
struct ext_foreign_toplevel_list_v1;
struct ext_foreign_toplevel_handle_v1;
struct ext_foreign_toplevel_image_capture_source_manager_v1;
struct ext_output_image_capture_source_manager_v1;
struct ext_image_copy_capture_manager_v1;
struct ext_image_capture_source_v1;

// Window previews (for Alt+Tab), with the standard ext-foreign-toplevel-list
// (every window has an identifier) and ext-image-copy-capture protocols. Each
// capture is a photo: taken when the switcher opens, then only the thumbnail
// is kept.
//
// It uses libwayland directly, on Qt's connection: events arrive on the
// default queue, which Qt dispatches in the main thread.
class WindowCapture : public QObject, private PreviewPool::Backend {
    Q_OBJECT

public:
    explicit WindowCapture(QObject* parent = nullptr);
    ~WindowCapture() override;

    Q_INVOKABLE QObject* previews(QObject* owner, const QStringList& windows, const QStringList& screens)
    {
        return m_previews.open(owner, windows, screens);
    }
    ThumbnailProvider* provider() { return new ThumbnailProvider(&m_previews); }
    // The same at full resolution (the Snipping Tool): then screenCaptured and
    // fullImage(name). The number of outputs captured.
    int captureScreensFull();
    QImage fullImage(const QString& screen) const { return m_full.value(screen); }
    void clearFull();
    // The open windows: [{id, title, appId}], in opening order.
    Q_INVOKABLE QVariantList windowList() const;
    Q_INVOKABLE QString title(const QString& identifier) const;
    Q_INVOKABLE QString appId(const QString& identifier) const;
    Q_INVOKABLE QVariantList windowsById(const QStringList& ids) const;

    // Longest side of the thumbnails, in pixels.
    static constexpr int thumbnailSize = 400;

signals:
    void windowAppIdChanged(const QString& identifier);
    void windowClosed(const QString& identifier);
    void screenCaptured(const QString& screen, bool ok);

private:
    struct Window;
    struct Job;
    friend struct CaptureCallbacks;

    bool beginCapture(ext_image_capture_source_v1* source, Job request);
    void finishJob(Job* job, bool ok);
    bool startPreview(quint64 token, const QString& id, bool screen) override;
    void cancelPreview(quint64 token) noexcept override;

    wl_registry* m_registry = nullptr;
    wl_shm* m_shm = nullptr;
    ext_foreign_toplevel_list_v1* m_list = nullptr;
    ext_foreign_toplevel_image_capture_source_manager_v1* m_sources = nullptr;
    ext_output_image_capture_source_manager_v1* m_outputSources = nullptr;
    ext_image_copy_capture_manager_v1* m_copier = nullptr;

    QHash<ext_foreign_toplevel_handle_v1*, Window*> m_windows;
    QHash<QString, Window*> m_byId;
    PreviewPool m_previews;
    QHash<QString, QImage> m_full; // output -> whole image
    QList<Job*> m_jobs;
};
