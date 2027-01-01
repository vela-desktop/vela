// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QHash>
#include <QImage>
#include <QObject>
#include <QPointer>
#include <QQueue>
#include <QQuickImageProvider>

class PreviewPool;

// One immutable snapshot. Only delegates bound to this frame see its completion.
class PreviewFrame : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString source READ source NOTIFY ready)

public:
    QString source() const;

signals:
    void ready();

private:
    friend class PreviewPool;
    friend class PreviewSession;
    using QObject::QObject;
    QString id;
    quint64 token = 0;
    int users = 0;
    bool screen = false;
    bool running = false;
    QImage image;
};

// One opening of a panel, including any delay before the panel is shown.
class PreviewSession : public QObject {
    Q_OBJECT

public:
    ~PreviewSession() override;
    Q_INVOKABLE QObject* frame(const QString& id) const { return m_pool ? m_frames.value(id) : nullptr; }
    Q_INVOKABLE void finishScreens();
    Q_INVOKABLE void close();

signals:
    void screensReady();

private:
    friend class PreviewPool;
    using QObject::QObject;
    QPointer<PreviewPool> m_pool;
    QHash<QString, PreviewFrame*> m_frames;
    int m_screens = 0;
};

// All operations, including synchronous provider lookups, run on the GUI thread.
class PreviewPool : public QObject {
    Q_OBJECT

public:
    // The backend owns the pool. Releasing the last session can cancel
    // work during destruction, when an absent or throwing callback is unsafe.
    class Backend {
    public:
        virtual bool startPreview(quint64 token, const QString& id, bool screen) = 0;
        virtual void cancelPreview(quint64 token) noexcept = 0;

    protected:
        ~Backend() = default;
    };

    explicit PreviewPool(Backend& backend)
        : m_backend(backend)
    {
    }

    PreviewSession* open(QObject* owner, const QStringList& windows, const QStringList& screens);
    void complete(quint64 token, QImage image);
    void forget(const QString& id);
    QImage image(quint64 token) const;

    // Match the compositor readback queue (VELA_READBACK_MAX_JOBS).
    // More simultaneous SHM transfers can fail even for small windows.
    static constexpr int limit = 4;

private:
    friend class PreviewSession;
    void release(PreviewSession* session);
    void dispatch();
    void cancel(PreviewFrame* frame);

    Backend& m_backend;
    quint64 m_serial = 0;
    int m_running = 0;
    QQueue<quint64> m_queue;
    QHash<QString, PreviewFrame*> m_pending;
    QHash<quint64, PreviewFrame*> m_frames;
};

class ThumbnailProvider : public QQuickImageProvider {
public:
    explicit ThumbnailProvider(PreviewPool* pool)
        : QQuickImageProvider(QQuickImageProvider::Image)
        , m_pool(pool)
    {
    }

    QImage requestImage(const QString& id, QSize* size, const QSize&) override
    {
        const QImage image = m_pool->image(id.toULongLong());
        if (size) {
            *size = image.size();
        }
        return image;
    }

private:
    PreviewPool* m_pool;
};
