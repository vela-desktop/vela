// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Double-buffered Wayland SHM swapchain per lock screen output.
//
// Steady-state redraws (keystrokes, minute ticks, Caps Lock fade frames) reuse
// an already-mapped free buffer without calling memfd_create/ftruncate/mmap or
// creating a new wl_shm_pool. Busy buffers displaced by a resize are retired
// and freed on wl_buffer.release, and every allocation error closes its memfd
// without leaking descriptors.
//
// The number of buffers is bounded (kSlotCount persistent + kMaxRetired
// retired): when none is free, acquire() returns nullptr and the pool calls
// its available handler on the next wl_buffer.release, so the owner paints
// its latest scene then. A compositor that withholds releases makes redraws
// wait instead of piling up mappings.

#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <vector>

namespace vela::lock {

class ShmPool;

struct ShmSlot {
    ShmPool* pool = nullptr;
    wl_buffer* buffer = nullptr;
    void* data = nullptr;
    size_t size = 0;
    int width = 0;
    int height = 0;
    int stride = 0;
    bool busy = false;
    bool retired = false;
};

struct ShmOps {
    int (*createMemfd)(const char* name) = nullptr;
    int (*truncateFd)(int fd, off_t size) = nullptr;
    int (*closeFd)(int fd) = nullptr;
    void* (*mapMemory)(size_t size, int fd) = nullptr;
    int (*unmapMemory)(void* data, size_t size) = nullptr;
    wl_buffer* (*createBuffer)(
        wl_shm* shm, int fd, int width, int height, int stride, int32_t size, ShmSlot* slot) = nullptr;
    void (*destroyBuffer)(wl_buffer* buffer) = nullptr;
};

class ShmPool {
public:
    static constexpr size_t kSlotCount = 2;
    // Busy buffers of an old size still held by the compositor.
    static constexpr size_t kMaxRetired = 2;

    explicit ShmPool(wl_shm* shm = nullptr, ShmOps ops = defaultOps())
        : m_shm(shm)
        , m_ops(ops)
    {
    }

    ~ShmPool() { destroyAll(); }

    ShmPool(const ShmPool&) = delete;
    ShmPool& operator=(const ShmPool&) = delete;

    void setShm(wl_shm* shm) noexcept { m_shm = shm; }

    // Called (once) on the first release after acquire() found every buffer
    // busy: the owner redraws its latest scene from there.
    void setAvailableHandler(std::function<void()> handler) { m_onAvailable = std::move(handler); }

    // Acquires a writable buffer of `width` x `height` (XRGB8888) and marks it
    // busy until onReleased() runs. Returns nullptr on invalid/overflowing
    // dimensions, on allocation failure (waiting() is then false: no release
    // will retry it), or when every buffer is busy (then waiting() is true
    // until the next release, or until a later acquire() succeeds: that draw
    // already paints the latest scene).
    ShmSlot* acquire(int width, int height)
    {
        if (!m_shm || width <= 0 || height <= 0) {
            return nullptr;
        }
        constexpr int32_t kMaxInt32 = std::numeric_limits<int32_t>::max();
        if (width > kMaxInt32 / 4) {
            return nullptr;
        }
        const int32_t stride = width * 4;
        if (height > kMaxInt32 / stride) {
            return nullptr;
        }
        const size_t size = size_t(stride) * size_t(height);

        // 1. Reuse an already-mapped free slot of the same dimensions.
        for (auto& slot : m_slots) {
            if (slot && !slot->busy && slot->width == width && slot->height == height) {
                slot->busy = true;
                m_waiting = false; // every successful acquire clears it (the release that freed this slot already has)
                return slot.get();
            }
        }

        // 2. Free any slot whose dimensions no longer match: at once if the
        // compositor doesn't hold it, else retire it until its release (up to
        // kMaxRetired; past that it stays and the redraw waits).
        for (auto& slot : m_slots) {
            if (slot && (slot->width != width || slot->height != height)) {
                if (!slot->busy) {
                    destroySlot(std::move(slot));
                } else if (m_retired.size() < kMaxRetired) {
                    slot->retired = true;
                    m_retired.push_back(std::move(slot));
                }
            }
        }

        // 3. Populate an empty persistent slot if available.
        for (auto& slot : m_slots) {
            if (!slot) {
                slot = allocateSlot(width, height, stride, size);
                if (!slot) {
                    // No release retries a failed allocation (one may never
                    // come): the owner retries it itself.
                    m_waiting = false;
                    return nullptr;
                }
                slot->busy = true;
                m_waiting = false;
                return slot.get();
            }
        }

        // 4. Every buffer is busy: wait for the compositor to release one
        // (wl_buffer.release) instead of allocating another.
        m_waiting = true;
        return nullptr;
    }

    bool waiting() const noexcept { return m_waiting; }

    // Releases a previously acquired slot if the caller decides not to commit.
    void cancel(ShmSlot* slot)
    {
        if (slot) {
            onReleased(slot);
        }
    }

    // Called from wl_buffer.release (or directly in unit tests).
    void onReleased(ShmSlot* slot)
    {
        if (!slot) {
            return;
        }
        slot->busy = false;
        if (slot->retired) {
            const auto it = std::find_if(m_retired.begin(), m_retired.end(),
                [slot](const std::unique_ptr<ShmSlot>& entry) { return entry.get() == slot; });
            if (it != m_retired.end()) {
                auto owned = std::move(*it);
                m_retired.erase(it);
                destroySlot(std::move(owned));
            }
        }
        // Last: the handler may acquire() again, and must see the freed slot.
        if (m_waiting) {
            m_waiting = false;
            if (m_onAvailable) {
                m_onAvailable();
            }
        }
    }

    void destroyAll()
    {
        m_waiting = false;
        for (auto& slot : m_slots) {
            if (slot) {
                destroySlot(std::move(slot));
            }
        }
        while (!m_retired.empty()) {
            auto owned = std::move(m_retired.back());
            m_retired.pop_back();
            destroySlot(std::move(owned));
        }
    }

    size_t retiredCount() const noexcept { return m_retired.size(); }

    // Mapped buffers, persistent and retired.
    size_t bufferCount() const noexcept
    {
        return m_retired.size()
            + size_t(std::count_if(m_slots.begin(), m_slots.end(), [](const auto& s) { return bool(s); }));
    }

    static void onWaylandBufferRelease(void* data, wl_buffer*)
    {
        auto* slot = static_cast<ShmSlot*>(data);
        if (slot && slot->pool) {
            slot->pool->onReleased(slot);
        }
    }

    static ShmOps defaultOps() noexcept
    {
        static const wl_buffer_listener bufferListener { onWaylandBufferRelease };
        ShmOps ops;
        ops.createMemfd = [](const char* name) { return ::memfd_create(name, MFD_CLOEXEC); };
        ops.truncateFd = [](int fd, off_t size) { return ::ftruncate(fd, size); };
        ops.closeFd = [](int fd) { return ::close(fd); };
        ops.mapMemory = [](size_t size, int fd) {
            return ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        };
        ops.unmapMemory = [](void* data, size_t size) { return ::munmap(data, size); };
        ops.createBuffer = [](wl_shm* shm, int fd, int width, int height, int stride, int32_t size,
                               ShmSlot* slot) -> wl_buffer* {
            wl_shm_pool* pool = wl_shm_create_pool(shm, fd, size);
            if (!pool) {
                return nullptr;
            }
            wl_buffer* buffer = wl_shm_pool_create_buffer(pool, 0, width, height, stride, WL_SHM_FORMAT_XRGB8888);
            wl_shm_pool_destroy(pool);
            if (!buffer) {
                return nullptr;
            }
            // Fails only on a proxy that already has a listener: never a
            // new buffer, but a buffer without one would stay busy forever.
            if (wl_buffer_add_listener(buffer, &bufferListener, slot) != 0) {
                wl_buffer_destroy(buffer);
                return nullptr;
            }
            return buffer;
        };
        ops.destroyBuffer = [](wl_buffer* buffer) { wl_buffer_destroy(buffer); };
        return ops;
    }

private:
    std::unique_ptr<ShmSlot> allocateSlot(int width, int height, int stride, size_t size)
    {
        const int fd = m_ops.createMemfd("vela-lock");
        if (fd < 0) {
            return nullptr;
        }
        if (m_ops.truncateFd(fd, off_t(size)) < 0) {
            m_ops.closeFd(fd);
            return nullptr;
        }
        void* data = m_ops.mapMemory(size, fd);
        if (data == MAP_FAILED || !data) {
            m_ops.closeFd(fd);
            return nullptr;
        }
        auto slot = std::make_unique<ShmSlot>();
        slot->pool = this;
        slot->data = data;
        slot->size = size;
        slot->width = width;
        slot->height = height;
        slot->stride = stride;
        slot->buffer = m_ops.createBuffer(m_shm, fd, width, height, stride, int32_t(size), slot.get());
        m_ops.closeFd(fd);
        if (!slot->buffer) {
            m_ops.unmapMemory(data, size);
            slot->data = nullptr;
            return nullptr;
        }
        return slot;
    }

    void destroySlot(std::unique_ptr<ShmSlot> slot)
    {
        if (!slot) {
            return;
        }
        if (slot->buffer && m_ops.destroyBuffer) {
            m_ops.destroyBuffer(slot->buffer);
            slot->buffer = nullptr;
        }
        if (slot->data && slot->size > 0 && m_ops.unmapMemory) {
            m_ops.unmapMemory(slot->data, slot->size);
            slot->data = nullptr;
            slot->size = 0;
        }
    }

    wl_shm* m_shm = nullptr;
    ShmOps m_ops;
    std::array<std::unique_ptr<ShmSlot>, kSlotCount> m_slots {};
    std::vector<std::unique_ptr<ShmSlot>> m_retired;
    std::function<void()> m_onAvailable;
    bool m_waiting = false;
};

} // namespace vela::lock
