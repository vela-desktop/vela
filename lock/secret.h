// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Fixed-capacity secret buffer for vela-lock.
//
// Avoids heap reallocations that could leave password prefixes behind in freed
// memory, and zeroes removed, moved, or destroyed bytes with explicit_bzero()
// so optimizing compilers cannot elide the wipe.

#include <cstddef>
#include <cstring>
#include <string_view>

#include <strings.h>

namespace vela::lock {

inline void wipeMemory(void* data, size_t size) noexcept
{
    if (data && size > 0) {
        ::explicit_bzero(data, size);
    }
}

class SecretBuffer {
public:
    static constexpr size_t kMaxBytes = 512;

    SecretBuffer() noexcept = default;

    ~SecretBuffer() noexcept
    {
        wipeMemory(m_data, sizeof(m_data));
        m_size = 0;
    }

    SecretBuffer(const SecretBuffer&) = delete;
    SecretBuffer& operator=(const SecretBuffer&) = delete;

    SecretBuffer(SecretBuffer&& other) noexcept { moveFrom(other); }

    SecretBuffer& operator=(SecretBuffer&& other) noexcept
    {
        if (this != &other) {
            clear();
            moveFrom(other);
        }
        return *this;
    }

    bool empty() const noexcept { return m_size == 0; }
    size_t size() const noexcept { return m_size; }
    const char* c_str() const noexcept { return m_data; }
    std::string_view view() const noexcept { return { m_data, m_size }; }

    // Appends `length` bytes if the entire sequence fits without truncating a
    // multi-byte UTF-8 character or exceeding kMaxBytes.
    bool append(const char* bytes, size_t length) noexcept
    {
        if (!bytes || length == 0 || length > kMaxBytes - m_size) {
            return false;
        }
        std::memcpy(m_data + m_size, bytes, length);
        m_size += length;
        m_data[m_size] = '\0';
        return true;
    }

    // Removes the last complete UTF-8 code point and wipes its bytes in place.
    bool popUtf8Char() noexcept
    {
        if (m_size == 0) {
            return false;
        }
        const size_t oldSize = m_size;
        while (m_size > 0) {
            const unsigned char last = static_cast<unsigned char>(m_data[m_size - 1]);
            --m_size;
            if ((last & 0xC0u) != 0x80u) {
                break;
            }
        }
        wipeMemory(m_data + m_size, oldSize - m_size);
        m_data[m_size] = '\0';
        return true;
    }

    void clear() noexcept
    {
        wipeMemory(m_data, sizeof(m_data));
        m_size = 0;
    }

    // Moves the secret out into a new buffer and wipes this buffer.
    SecretBuffer take() noexcept
    {
        SecretBuffer out;
        out.moveFrom(*this);
        return out;
    }

private:
    void moveFrom(SecretBuffer& other) noexcept
    {
        if (other.m_size > 0) {
            std::memcpy(m_data, other.m_data, other.m_size);
        }
        m_size = other.m_size;
        m_data[m_size] = '\0';
        other.clear();
    }

    char m_data[kMaxBytes + 1] {};
    size_t m_size = 0;
};

} // namespace vela::lock
