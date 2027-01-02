// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "windowpreviews.h"

#include <QTimer>

#include <utility>

QString PreviewFrame::source() const
{
    return image.isNull() ? QString() : QStringLiteral("image://thumbnail/") + QString::number(token);
}

PreviewSession::~PreviewSession()
{
    if (m_pool) {
        m_pool->release(this);
    }
}

void PreviewSession::finishScreens()
{
    if (!m_pool || m_screens == 0) {
        return;
    }
    for (auto* frame : std::as_const(m_frames)) {
        if (frame->screen) {
            m_pool->cancel(frame);
        }
    }
    m_pool->dispatch();
}

void PreviewSession::close()
{
    if (m_pool) {
        m_pool->release(this);
    }
    deleteLater();
}

PreviewSession* PreviewPool::open(QObject* owner, const QStringList& windows, const QStringList& screens)
{
    auto* session = new PreviewSession(owner);
    session->m_pool = this;
    const auto request = [this, session](const QString& id, bool screen) {
        if (id.isEmpty() || session->m_frames.contains(id)) {
            return;
        }
        // Share work in flight. A later opening always takes a fresh photo.
        auto* frame = m_pending.value(id);
        if (!frame) {
            frame = new PreviewFrame(this);
            frame->id = id;
            frame->token = ++m_serial;
            frame->screen = screen;
            m_pending.insert(id, frame);
            m_frames.insert(frame->token, frame);
            if (screen) {
                m_queue.prepend(frame->token); // photograph outputs before showing the chooser
            } else {
                m_queue.enqueue(frame->token);
            }
        }
        ++frame->users;
        session->m_frames.insert(id, frame);
        if (screen) {
            ++session->m_screens;
            connect(frame, &PreviewFrame::ready, session, [session] {
                if (!session->m_pool) {
                    return;
                }
                --session->m_screens;
                if (session->m_screens == 0) {
                    emit session->screensReady();
                }
            });
        }
    };
    for (const QString& id : screens) {
        request(id, true);
    }
    for (const QString& id : windows) {
        request(id, false);
    }
    dispatch();
    return session;
}

void PreviewPool::dispatch()
{
    while (m_running < limit && !m_queue.isEmpty()) {
        const quint64 token = m_queue.dequeue();
        PreviewFrame* frame = m_frames.value(token);
        if (!frame || m_pending.value(frame->id) != frame) {
            continue;
        }
        if (!m_backend.startPreview(token, frame->id, frame->screen)) {
            m_pending.remove(frame->id);
            continue;
        }
        ++m_running;
        frame->running = true;
        // A stalled client must not keep the remaining windows queued forever.
        QTimer::singleShot(2000, frame, [this, frame] {
            if (frame->running) {
                cancel(frame);
                dispatch();
            }
        });
    }
}

void PreviewPool::cancel(PreviewFrame* frame)
{
    if (m_pending.value(frame->id) == frame) {
        m_pending.remove(frame->id);
    }
    if (frame->running) {
        frame->running = false;
        --m_running;
        m_backend.cancelPreview(frame->token);
    }
}

void PreviewPool::forget(const QString& id)
{
    if (auto* frame = m_pending.value(id)) {
        cancel(frame);
        dispatch();
    }
}

void PreviewPool::complete(quint64 token, QImage image)
{
    auto* frame = m_frames.value(token);
    if (!frame || !frame->running) {
        return;
    }
    --m_running;
    frame->running = false;
    m_pending.remove(frame->id);
    frame->image = std::move(image);
    dispatch();
    if (!frame->image.isNull()) {
        emit frame->ready();
    }
}

void PreviewPool::release(PreviewSession* session)
{
    session->m_pool = nullptr;
    for (auto* frame : std::as_const(session->m_frames)) {
        if (--frame->users == 0) {
            cancel(frame);
            m_frames.remove(frame->token);
            frame->image = {};
            frame->deleteLater();
        }
    }
    session->m_frames.clear();
    m_queue.removeIf([this](quint64 token) { return !m_frames.contains(token); });
    // Never launch another panel's capture inside an owner's destructor.
    if (!m_queue.isEmpty() && m_running < limit) {
        QMetaObject::invokeMethod(this, &PreviewPool::dispatch, Qt::QueuedConnection);
    }
}

QImage PreviewPool::image(quint64 token) const
{
    const auto* frame = m_frames.value(token);
    return frame ? frame->image : QImage();
}
