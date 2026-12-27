// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "glyphs.h"
#include "look.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QPainter>
#include <QRegularExpression>

#include <algorithm>
#include <limits>
#include <memory>
#include <span>
#include <xkbcommon/xkbcommon.h>

namespace vela::lock {

// A local keyboard for the lock surface. Neither the keys nor the resulting
// text leave the locker. There is no input method, history or key preview.
class OnScreenKeyboard {
public:
    // A seat with only touch or a pointer may never receive a wl_keyboard
    // keymap. Compile its own once, outside painting and input.
    void init(xkb_context* context, const QHash<QString, QString>& conf = {})
    {
        reset();
        m_fallback.reset(context ? fallbackKeymap(context, conf) : nullptr);
    }

    void reset()
    {
        resetModifiers();
        m_group = XKB_LAYOUT_INVALID;
    }

    static QRectF bounds(QSizeF size)
    {
        const double width = std::min(820.0, size.width() - 24);
        const double height = std::min(300.0, size.height() * 0.4);
        return { (size.width() - width) / 2, size.height() - height - 12, width, height };
    }

    void draw(QPainter& painter, QRectF box, xkb_state* physical, const Look& look) const
    {
        const auto state = virtualState(physical);
        if (!state || box.isEmpty()) {
            return;
        }
        painter.save();
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(look.expressive ? look.surfaceContainerHighest : QColor(24, 26, 32, 235));
        const double radius = look.expressive ? 20 : 12;
        painter.drawRoundedRect(box, radius, radius);
        const auto accent = look.expressive ? look.primary : look.accent;
        const auto ink = look.expressive ? look.onSurface : QColor(Qt::white);
        QFont font = painter.font();
        font.setWeight(QFont::Medium);
        auto* map = xkb_state_get_keymap(state.get());
        forEachKey(box, state.get(), [&](Key key, QRectF rect) {
            QString text;
            const char* glyphPath = nullptr;
            switch (key.action) {
            case Action::Shift: glyphPath = "M3 12 12 3l9 9h-5v8H8v-8Z"; break;
            case Action::Enter: glyphPath = "M20 5v10H4m6-6-6 6 6 6"; break;
            case Action::Backspace: glyphPath = "M9 5h12v14H9l-7-7Z M12 9l6 6m0-6-6 6"; break;
            case Action::AltGr: text = QCoreApplication::translate("Lock", "AltGr"); break;
            case Action::Layout: {
                const auto group = xkb_state_serialize_layout(state.get(), XKB_STATE_LAYOUT_EFFECTIVE);
                text = QString::fromUtf8(xkb_keymap_layout_get_name(map, group));
                if (text.isEmpty()) {
                    text = QString::number(group + 1);
                }
                break;
            }
            case Action::Text:
                text = legend(key, state.get());
                if (text.isEmpty()) {
                    return;
                }
                break;
            }
            const bool active = key.action == Action::Enter || (key.action == Action::Shift && m_shift)
                || (key.action == Action::AltGr && m_altGr);
            painter.setPen(Qt::NoPen);
            painter.setBrush(active ? accent : QColor(255, 255, 255, key.action == Action::Text ? 32 : 52));
            const double rounding = look.expressive ? rect.height() / 3 : 6;
            painter.drawRoundedRect(rect, rounding, rounding);
            const double unit = std::min(rect.height(), rect.width() / key.width);
            font.setPixelSize(std::clamp(int(unit * 0.48), 9, 20));
            const auto color = active ? (look.expressive ? look.onPrimary : readableOn(accent)) : ink;
            if (glyphPath) {
                paintGlyph(painter, rect.center(), glyphPath, color, font.pixelSize() * 1.15);
            } else {
                if (key.action == Action::Layout) {
                    font.setPixelSize(std::min(font.pixelSize(), 15));
                    const double icon = font.pixelSize() * 1.2;
                    paintGlyph(
                        painter, { rect.left() + icon, rect.center().y() }, "M3 8h17l-4-4M21 16H4l4 4", color, icon);
                    rect.adjust(icon * 1.8, 0, -4, 0);
                    text = QFontMetricsF(font).elidedText(text, Qt::ElideMiddle, rect.width());
                } else if (key.action == Action::Text && text.size() > 1) {
                    text = QFontMetricsF(font).elidedText(text, Qt::ElideMiddle, rect.width() - 2);
                    if (text.isEmpty()) {
                        text = QStringLiteral("…");
                    }
                }
                painter.setFont(font);
                painter.setPen(color);
                painter.drawText(rect, Qt::AlignCenter | Qt::TextSingleLine, text);
            }
        });
        painter.restore();
    }

    // Consume the panel's gaps too. A single tap can trigger at most one
    // callback. The borrowed XKB state is valid only during onText.
    template <typename Text, typename Backspace, typename Enter, typename Layout>
    bool activate(QPointF pos, QRectF box, xkb_state* physical, Text onText, Backspace onBackspace, Enter onEnter,
        Layout onLayout)
    {
        if (box.isEmpty() || !box.contains(pos)) {
            return false;
        }
        const auto state = virtualState(physical);
        if (!state) {
            return true;
        }
        const auto groups = xkb_keymap_num_layouts(xkb_state_get_keymap(state.get()));
        forEachKey(box, state.get(), [&](Key key, QRectF rect) {
            if (!rect.contains(pos)) {
                return;
            }
            switch (key.action) {
            case Action::Shift: m_shift = !m_shift; break;
            case Action::AltGr: m_altGr = !m_altGr; break;
            case Action::Layout:
                resetModifiers();
                m_group = (xkb_state_serialize_layout(state.get(), XKB_STATE_LAYOUT_EFFECTIVE) + 1) % groups;
                onLayout();
                break;
            case Action::Backspace:
                resetModifiers();
                onBackspace();
                break;
            case Action::Enter:
                resetModifiers(); // Only a submission that starts a check resets the layout.
                onEnter();
                break;
            case Action::Text: {
                const auto code = xkb_keymap_key_by_name(xkb_state_get_keymap(state.get()), key.name);
                if (!printableSymbols(state.get(), code).empty()) {
                    resetModifiers();
                    onText(state.get(), code);
                }
                break;
            }
            }
        });
        return true;
    }

private:
    // Match compositor/src/keyboard.c. Layout and variant come together,
    // options are independent (including an explicitly empty setting), and
    // each environment variable takes priority over just its own field.
    static xkb_keymap* fallbackKeymap(xkb_context* context, const QHash<QString, QString>& conf)
    {
        const auto path = qEnvironmentVariable("VELA_LOCALED_KEYBOARD");
        QFile file(path.isEmpty() ? QStringLiteral("/etc/X11/xorg.conf.d/00-keyboard.conf") : path);
        QHash<QString, QString> system;
        if (QFileInfo(file).isFile() && file.open(QIODevice::ReadOnly)) {
            static const QRegularExpression option(QStringLiteral(R"re(^\s*Option\s+"([^"]*)"\s+"([^"]*)")re"));
            const auto lines = QString::fromUtf8(file.read(64 * 1024)).split(u'\n');
            for (const auto& line : lines) {
                const auto match = option.match(line);
                if (match.hasMatch()) {
                    system.insert(match.captured(1), match.captured(2));
                }
            }
        }
        const auto pick = [](const char* name, const QString& value) {
            const auto env = qgetenv(name);
            return env.isEmpty() ? value.toUtf8() : env;
        };
        const auto own = conf.value(QStringLiteral("keyboard-layout"));
        const auto layout = pick("XKB_DEFAULT_LAYOUT", own.isEmpty() ? system.value(QStringLiteral("XkbLayout")) : own);
        const auto model =
            pick("XKB_DEFAULT_MODEL", own.isEmpty() ? system.value(QStringLiteral("XkbModel")) : QString());
        const auto variant = pick("XKB_DEFAULT_VARIANT",
            own.isEmpty() ? system.value(QStringLiteral("XkbVariant"))
                          : conf.value(QStringLiteral("keyboard-variant")));
        const auto options = pick("XKB_DEFAULT_OPTIONS",
            conf.value(QStringLiteral("keyboard-options"), system.value(QStringLiteral("XkbOptions"))));
        const xkb_rule_names rules { nullptr, model.constData(), layout.constData(), variant.constData(),
            options.constData() };
        auto* map = xkb_keymap_new_from_names(context, &rules, XKB_KEYMAP_COMPILE_NO_FLAGS);
        if (!map) {
            if (auto* clean = xkb_context_new(XKB_CONTEXT_NO_ENVIRONMENT_NAMES)) {
                const xkb_rule_names fallback { nullptr, nullptr, "us", nullptr, nullptr };
                map = xkb_keymap_new_from_names(clean, &fallback, XKB_KEYMAP_COMPILE_NO_FLAGS);
                xkb_context_unref(clean);
            }
        }
        return map;
    }

    void resetModifiers() { m_shift = m_altGr = false; }

    enum class Action { Text, Shift, AltGr, Backspace, Enter, Layout };
    struct Key {
        const char* name = nullptr;
        Action action = Action::Text;
        int width = 1;
    };
    struct Row {
        const char* extra = nullptr;
        Key keys[13];
    };

    // Keep the table outside the visitor template. GCC 16.2.1 (20260810)
    // crashes while instantiating the partially filled rows inside it.
    static const auto& keyRows()
    {
        static constexpr Row rows[] = {
            { "AE13",
                { { "TLDE" }, { "AE01" }, { "AE02" }, { "AE03" }, { "AE04" }, { "AE05" }, { "AE06" }, { "AE07" },
                    { "AE08" }, { "AE09" }, { "AE10" }, { "AE11" }, { "AE12" } } },
            { nullptr,
                { { "AD01" }, { "AD02" }, { "AD03" }, { "AD04" }, { "AD05" }, { "AD06" }, { "AD07" }, { "AD08" },
                    { "AD09" }, { "AD10" }, { "AD11" }, { "AD12" }, { "BKSL" } } },
            { nullptr,
                { { "AC01" }, { "AC02" }, { "AC03" }, { "AC04" }, { "AC05" }, { "AC06" }, { "AC07" }, { "AC08" },
                    { "AC09" }, { "AC10" }, { "AC11" }, { "BKSP", Action::Backspace, 2 } } },
            { "AB11",
                { { "LFSH", Action::Shift, 2 }, { "LSGT" }, { "AB01" }, { "AB02" }, { "AB03" }, { "AB04" }, { "AB05" },
                    { "AB06" }, { "AB07" }, { "AB08" }, { "AB09" }, { "AB10" } } },
            { nullptr,
                { { "RALT", Action::AltGr, 3 }, { "SPCE", Action::Text, 4 }, { "GRP", Action::Layout, 3 },
                    { "RTRN", Action::Enter, 3 } } },
        };
        return rows;
    }

    // JIS and ABNT2 use extra positions that also have keycodes on a US
    // keyboard. Check every level so Shift and AltGr never move the keys.
    static bool hasText(xkb_state* state, const char* name)
    {
        auto* map = xkb_state_get_keymap(state);
        const auto code = xkb_keymap_key_by_name(map, name);
        if (code == XKB_KEYCODE_INVALID) {
            return false;
        }
        const auto group = xkb_state_key_get_layout(state, code);
        if (group == XKB_LAYOUT_INVALID) {
            return false;
        }
        const auto levels = xkb_keymap_num_levels_for_key(map, code, group);
        for (xkb_level_index_t level = 0; level < levels; ++level) {
            const xkb_keysym_t* syms = nullptr;
            const int count = xkb_keymap_key_get_syms_by_level(map, code, group, level, &syms);
            if (!printable(syms, count).empty()) {
                return true;
            }
        }
        return false;
    }

    // Rendering and hit-testing share the physical XKB keys and their
    // geometry in logical surface coordinates.
    template <typename Visit> static void forEachKey(QRectF box, xkb_state* state, Visit visit)
    {
        const QRectF inner = box.adjusted(8, 8, -8, -8);
        if (inner.isEmpty()) {
            return;
        }
        const auto groups = xkb_keymap_num_layouts(xkb_state_get_keymap(state));
        const double h = inner.height() / 5;
        double y = inner.top();
        for (const auto& row : keyRows()) {
            const bool extra = row.extra && hasText(state, row.extra);
            const double w = inner.width() / (extra ? 14 : 13);
            const double gap = std::min({ 3.0, w / 12, h / 12 });
            double x = inner.left();
            const auto place = [&](Key key) {
                visit(key, QRectF(x + gap, y + gap, key.width * w - 2 * gap, h - 2 * gap));
                x += key.width * w;
            };
            for (auto key : row.keys) {
                if (!key.name) {
                    break;
                }
                if (groups < 2) {
                    if (key.action == Action::Layout) {
                        continue;
                    }
                    if (key.action == Action::Text && key.width == 4) {
                        key.width += 3; // Space takes the layout button's place.
                    }
                }
                place(key);
            }
            if (extra) {
                place({ row.extra });
            }
            y += h;
        }
    }

    using State = std::unique_ptr<xkb_state, decltype(&xkb_state_unref)>;
    State virtualState(xkb_state* physical) const
    {
        xkb_keymap* map = physical ? xkb_state_get_keymap(physical) : m_fallback.get();
        State state(map ? xkb_state_new(map) : nullptr, xkb_state_unref);
        if (state) {
            // Mirror the current group and Caps Lock. Depressed hardware
            // modifiers (including Ctrl) must never change a touch target.
            const auto mask = [map](const char* name) -> xkb_mod_mask_t {
                const auto bit = xkb_keymap_mod_get_index(map, name);
                return bit < std::numeric_limits<xkb_mod_mask_t>::digits ? xkb_mod_mask_t(1) << bit : 0;
            };
            const auto mods = (m_shift ? mask(XKB_MOD_NAME_SHIFT) : 0) | (m_altGr ? mask("LevelThree") : 0);
            const auto caps =
                physical ? xkb_state_serialize_mods(physical, XKB_STATE_MODS_LOCKED) & mask(XKB_MOD_NAME_CAPS) : 0;
            const auto group = m_group != XKB_LAYOUT_INVALID ? m_group
                : physical ? xkb_state_serialize_layout(physical, XKB_STATE_LAYOUT_EFFECTIVE)
                           : 0;
            xkb_state_update_mask(state.get(), mods, 0, caps, 0, 0, group);
        }
        return state;
    }

    // Both drawing and hit testing need a mark even when the keysym
    // has no Unicode value. Show combining marks on a dotted circle.
    static const char* deadMark(xkb_keysym_t sym)
    {
        switch (sym) {
        case XKB_KEY_dead_grave: return "`";
        case XKB_KEY_dead_acute: return "´";
        case XKB_KEY_dead_circumflex: return "^";
        case XKB_KEY_dead_tilde: return "~";
        case XKB_KEY_dead_macron: return "¯";
        case XKB_KEY_dead_breve: return "˘";
        case XKB_KEY_dead_abovedot: return "˙";
        case XKB_KEY_dead_diaeresis: return "¨";
        case XKB_KEY_dead_abovering: return "°";
        case XKB_KEY_dead_doubleacute: return "˝";
        case XKB_KEY_dead_caron: return "ˇ";
        case XKB_KEY_dead_cedilla: return "¸";
        case XKB_KEY_dead_ogonek: return "˛";
        case XKB_KEY_dead_iota: return "◌\u0345";
        case XKB_KEY_dead_voiced_sound: return "゛";
        case XKB_KEY_dead_semivoiced_sound: return "゜";
        case XKB_KEY_dead_belowdot: return "◌\u0323";
        case XKB_KEY_dead_hook: return "◌\u0309";
        case XKB_KEY_dead_horn: return "◌\u031b";
        case XKB_KEY_dead_stroke: return "◌\u0337";
        case XKB_KEY_dead_abovecomma: return "◌\u0313";
        case XKB_KEY_dead_abovereversedcomma: return "◌\u0314";
        case XKB_KEY_dead_doublegrave: return "◌\u030f";
        case XKB_KEY_dead_belowring: return "◌\u0325";
        case XKB_KEY_dead_belowmacron: return "◌\u0331";
        case XKB_KEY_dead_belowcircumflex: return "◌\u032d";
        case XKB_KEY_dead_belowtilde: return "◌\u0330";
        case XKB_KEY_dead_belowbreve: return "◌\u032e";
        case XKB_KEY_dead_belowdiaeresis: return "◌\u0324";
        case XKB_KEY_dead_invertedbreve: return "◌\u0311";
        case XKB_KEY_dead_belowcomma: return "◌\u0326";
        case XKB_KEY_dead_currency: return "¤";
        case XKB_KEY_dead_a: return "a";
        case XKB_KEY_dead_A: return "A";
        case XKB_KEY_dead_e: return "e";
        case XKB_KEY_dead_E: return "E";
        case XKB_KEY_dead_i: return "i";
        case XKB_KEY_dead_I: return "I";
        case XKB_KEY_dead_o: return "o";
        case XKB_KEY_dead_O: return "O";
        case XKB_KEY_dead_u: return "u";
        case XKB_KEY_dead_U: return "U";
        case XKB_KEY_dead_small_schwa: return "ə";
        case XKB_KEY_dead_capital_schwa: return "Ə";
        case XKB_KEY_dead_greek: return "µ";
#ifdef XKB_KEY_dead_hamza
        case XKB_KEY_dead_hamza: return "ء";
#endif
#ifdef XKB_KEY_dead_apostrophe
        case XKB_KEY_dead_apostrophe: return "'";
#endif
#ifdef XKB_KEY_dead_lowline
        case XKB_KEY_dead_lowline: return "◌\u0332";
        case XKB_KEY_dead_aboveverticalline: return "◌\u030d";
        case XKB_KEY_dead_belowverticalline: return "◌\u0329";
        case XKB_KEY_dead_longsolidusoverlay: return "◌\u0338";
#endif
        default: return nullptr;
        }
    }

    // A level can emit a whole sequence. Compose handles a lone dead key,
    // but every symbol in a sequence must produce printable text.
    using Symbols = std::span<const xkb_keysym_t>;
    static Symbols printable(const xkb_keysym_t* syms, int count)
    {
        if (count <= 0) {
            return {};
        }
        const Symbols symbols(syms, size_t(count));
        for (const auto sym : symbols) {
            const auto ch = xkb_keysym_to_utf32(sym);
            if (ch < 0x20 || ch == 0x7f) {
                return count == 1 && deadMark(sym) ? symbols : Symbols {};
            }
        }
        return symbols;
    }

    static Symbols printableSymbols(xkb_state* state, xkb_keycode_t code)
    {
        if (code == XKB_KEYCODE_INVALID) {
            return {};
        }
        const xkb_keysym_t* syms = nullptr;
        const int count = xkb_state_key_get_syms(state, code, &syms);
        return printable(syms, count);
    }

    static QString legend(Key key, xkb_state* state)
    {
        const auto code = xkb_keymap_key_by_name(xkb_state_get_keymap(state), key.name);
        const auto symbols = printableSymbols(state, code);
        if (symbols.size() == 1) {
            // Before xkbcommon 1.9 only get_one_sym applies Caps Lock.
            const auto sym = xkb_state_key_get_one_sym(state, code);
            if (sym == XKB_KEY_space) {
                return QCoreApplication::translate("Lock", "Space");
            }
            if (const char* mark = deadMark(sym)) {
                return QString::fromUtf8(mark);
            }
            const char32_t ch = xkb_keysym_to_utf32(sym);
            return QString::fromUcs4(&ch, 1);
        }
        QString text;
        for (const auto sym : symbols) {
            text.append(QChar::fromUcs4(xkb_keysym_to_utf32(sym)));
        }
        return text;
    }

    bool m_shift = false;
    bool m_altGr = false;
    xkb_layout_index_t m_group = XKB_LAYOUT_INVALID;
    std::unique_ptr<xkb_keymap, decltype(&xkb_keymap_unref)> m_fallback { nullptr, xkb_keymap_unref };
};

} // namespace vela::lock
