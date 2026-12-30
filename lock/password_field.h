// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Editing the lock screen's password: what the keys do to the field, and
// the repeat of a held Backspace. Pure logic, without Qt or Wayland:
// main.cpp feeds it the keyboard's events and owns the timer.

#include "secret.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace vela::lock {

// The password is edited at its end or selected as a whole. The painter
// places the caret after the last visible dot.
class PasswordField {
public:
    bool empty() const noexcept { return m_secret.empty(); }
    std::string_view view() const noexcept { return m_secret.view(); }
    bool selected() const noexcept { return m_selected; }

    // The functions that edit say whether there is something to redraw.

    // Types a character's UTF-8 bytes, in place of the selection.
    bool type(const char* bytes, size_t length) noexcept
    {
        if (!bytes || length == 0 || length > SecretBuffer::kMaxBytes) {
            return false;
        }
        if (m_selected) {
            clear();
        }
        return m_secret.append(bytes, length);
    }

    // Removes the selection, or the last character.
    bool backspace() noexcept
    {
        if (m_selected) {
            clear();
            return true;
        }
        return m_secret.popUtf8Char();
    }

    // Selects everything, if there is anything.
    bool selectAll() noexcept
    {
        if (m_selected || m_secret.empty()) {
            return false;
        }
        m_selected = true;
        return true;
    }

    // Wipes the password.
    void clear() noexcept
    {
        m_secret.clear();
        m_selected = false;
    }

    // Moves the password out, selected or not, and leaves the field empty.
    SecretBuffer take() noexcept
    {
        m_selected = false;
        return m_secret.take();
    }

private:
    SecretBuffer m_secret;
    bool m_selected = false; // never on an empty field
};

// The repeat of a held key: on Wayland it is the client's job, at the rate
// and delay the compositor sends (wl_keyboard.repeat_info).
class KeyRepeat {
public:
    // Until the compositor says, and with a rate of 0, nothing repeats.
    void setInfo(int32_t rate, int32_t delay) noexcept
    {
        m_rate = std::max(rate, 0);
        m_delay = std::max(delay, 0);
        if (m_rate == 0) {
            stop();
        }
    }

    // A key that repeats is held. False if repeating is off.
    bool press(uint32_t key) noexcept
    {
        m_held = m_rate > 0;
        m_key = key;
        return m_held;
    }

    // A key was released. Whether it was the held one, which ends the repeat.
    bool release(uint32_t key) noexcept
    {
        if (!m_held || key != m_key) {
            return false;
        }
        stop();
        return true;
    }

    void stop() noexcept { m_held = false; }

    bool active() const noexcept { return m_held; }
    // Milliseconds from the press to the first repeat, then between repeats.
    int delay() const noexcept { return m_delay; }
    int interval() const noexcept { return m_rate > 0 ? std::max(1, 1000 / m_rate) : 0; }

private:
    int32_t m_rate = 0;
    int32_t m_delay = 0;
    uint32_t m_key = 0;
    bool m_held = false;
};

} // namespace vela::lock
