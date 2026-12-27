// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "password_field.h"

#include <QString>

#include <cstdlib>
#include <cstring>
#include <memory>
#include <xkbcommon/xkbcommon-compose.h>

namespace vela::lock {

// Caps Lock and the active group belong to one physical keymap. The first
// modifiers event for a replacement is a baseline, never a Caps Lock toggle.
class SeatKeyboard {
public:
    void replace(xkb_keymap* map)
    {
        m_state.reset(map ? xkb_state_new(map) : nullptr);
        m_capsKnown = false;
        m_caps = false;
    }

    xkb_state* state() const { return m_state.get(); }
    bool capsLock() const { return m_caps; }

    struct Changes {
        bool layout;
        bool caps;
        bool showCaps;
    };

    Changes modifiers(xkb_mod_mask_t depressed, xkb_mod_mask_t latched, xkb_mod_mask_t locked, xkb_layout_index_t group)
    {
        if (!m_state) {
            return {};
        }
        const auto updates = xkb_state_update_mask(state(), depressed, latched, locked, 0, 0, group);
        const bool caps = xkb_state_mod_name_is_active(state(), XKB_MOD_NAME_CAPS, XKB_STATE_MODS_LOCKED) > 0;
        const Changes changed { bool(updates & XKB_STATE_LAYOUT_EFFECTIVE), caps != m_caps,
            m_capsKnown && caps != m_caps };
        m_caps = caps;
        m_capsKnown = true;
        return changed;
    }

private:
    std::unique_ptr<xkb_state, decltype(&xkb_state_unref)> m_state { nullptr, xkb_state_unref };
    bool m_capsKnown = false;
    bool m_caps = false;
};

// Use the group the compositor actually selected. A single layout needs no hint.
inline QString layoutName(xkb_state* state)
{
    if (!state) {
        return {};
    }
    xkb_keymap* map = xkb_state_get_keymap(state);
    if (xkb_keymap_num_layouts(map) < 2) {
        return {};
    }
    const auto group = xkb_state_serialize_layout(state, XKB_STATE_LAYOUT_EFFECTIVE);
    return QString::fromUtf8(xkb_keymap_layout_get_name(map, group));
}

// Both keyboards feed the same sequence. Only completed text goes to the
// field, directly from a wiped scratch buffer, never through QString.
class Compose {
public:
    void init(xkb_context* context)
    {
        m_state.reset();
        if (!context) {
            return;
        }
        // Same locale precedence and C locale fallback as KeyboardPreview.
        xkb_compose_table* table = nullptr;
        for (const char* name : { "LC_ALL", "LC_CTYPE", "LANG" }) {
            const char* locale = std::getenv(name);
            if (locale && *locale) {
                if (std::strcmp(locale, "C") != 0 && std::strcmp(locale, "POSIX") != 0) {
                    table = xkb_compose_table_new_from_locale(context, locale, XKB_COMPOSE_COMPILE_NO_FLAGS);
                }
                break;
            }
        }
        if (!table) {
            table = xkb_compose_table_new_from_locale(context, "en_US.UTF-8", XKB_COMPOSE_COMPILE_NO_FLAGS);
        }
        if (table) {
            m_state.reset(xkb_compose_state_new(table, XKB_COMPOSE_STATE_NO_FLAGS));
            xkb_compose_table_unref(table);
        }
    }

    void reset()
    {
        if (m_state) {
            xkb_compose_state_reset(m_state.get());
        }
    }

    // Backspace first cancels a dead key or unfinished Compose sequence.
    bool cancel()
    {
        if (!m_state || xkb_compose_state_get_status(m_state.get()) != XKB_COMPOSE_COMPOSING) {
            return false;
        }
        reset();
        return true;
    }

    // Called after handling edits, shortcuts and submission.
    bool type(PasswordField& field, xkb_state* state, xkb_keycode_t code)
    {
        if (!state) {
            return false;
        }
        auto* compose = m_state.get();
        bool composed = false;
        if (compose
            && xkb_compose_state_feed(compose, xkb_state_key_get_one_sym(state, code)) == XKB_COMPOSE_FEED_ACCEPTED) {
            switch (xkb_compose_state_get_status(compose)) {
            case XKB_COMPOSE_COMPOSING: return false;
            case XKB_COMPOSE_CANCELLED: reset(); return false;
            case XKB_COMPOSE_COMPOSED: composed = true; break;
            case XKB_COMPOSE_NOTHING: break;
            }
        }
        char text[SecretBuffer::kMaxBytes + 1];
        const int length = composed ? xkb_compose_state_get_utf8(compose, text, sizeof(text))
                                    : xkb_state_key_get_utf8(state, code, text, sizeof(text));
        if (composed) {
            reset();
        }
        bool valid = length > 0 && size_t(length) < sizeof(text);
        for (int i = 0; valid && i < length; ++i) {
            valid = static_cast<unsigned char>(text[i]) >= 0x20 && text[i] != 0x7f;
        }
        const bool changed = valid && field.type(text, size_t(length));
        wipeMemory(text, sizeof(text));
        return changed;
    }

private:
    std::unique_ptr<xkb_compose_state, decltype(&xkb_compose_state_unref)> m_state { nullptr, xkb_compose_state_unref };
};

} // namespace vela::lock
