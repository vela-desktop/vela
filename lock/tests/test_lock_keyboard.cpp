// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Offscreen XKB tests, with private keymaps and a deterministic Compose
// table. No Wayland server, input method, clipboard or authentication.

#include "../keyboard.h"
#include "../onscreenkeyboard.h"

#include <QFile>
#include <QGuiApplication>
#include <QTemporaryDir>

#include <iostream>

namespace {

using namespace vela::lock;

int failures = 0;

void check(bool condition, const char* description)
{
    if (!condition) {
        std::cerr << "FAIL: " << description << '\n';
        ++failures;
    }
}

using State = std::unique_ptr<xkb_state, decltype(&xkb_state_unref)>;

State keyboard(xkb_context* context, const char* layout, const char* variant = "")
{
    const xkb_rule_names rules { "evdev", "pc105", layout, variant, "compose:menu" };
    auto* map = xkb_keymap_new_from_names(context, &rules, XKB_KEYMAP_COMPILE_NO_FLAGS);
    State state(map ? xkb_state_new(map) : nullptr, xkb_state_unref);
    xkb_keymap_unref(map);
    return state;
}

void testCompose(xkb_context* context, xkb_state* state)
{
    check(layoutName(nullptr).isEmpty() && layoutName(state).isEmpty(), "no hint for one layout or no keyboard");
    PasswordField field;
    Compose compose;
    auto type = [&](const char* name) {
        const auto key = xkb_keymap_key_by_name(xkb_state_get_keymap(state), name);
        return compose.type(field, state, key);
    };
    check(type("AC01") && field.view() == "a", "ordinary text also works without a Compose table");
    compose.init(context);
    check(field.selectAll() && !type("AC11") && field.selected(), "a dead key keeps the selection");
    check(!type("LFSH") && type("AD03") && field.view() == "é", "dead acute, ignored modifier, e replaces selection");
    check(!type("COMP") && !type("AC01") && type("AD03") && field.view() == "éæ", "Compose sequence");
    check(!type("AC11") && compose.cancel() && !compose.cancel() && field.view() == "éæ", "Backspace cancels once");
    check(!type("COMP") && !type("AC01"), "unfinished sequence");
    compose.reset();
    check(type("AD03") && field.view() == "éæe", "reset clears the pending sequence");
    check(!type("AC11") && !type("AB05") && type("AD03") && field.view() == "éæee", "invalid sequence is dropped");
    check(!type("TAB") && !type("RTRN"), "control bytes are rejected");
    check(!type("COMP") && !type("AB03") && !type("AB03") && field.view() == "éæee",
        "a Compose result containing a control byte is rejected in full");
}

void testPanel(xkb_context* context, xkb_state* state)
{
    xkb_keymap* map = xkb_state_get_keymap(state);
    check(!layoutName(state).isEmpty() && layoutName(state) == QString::fromUtf8(xkb_keymap_layout_get_name(map, 0)),
        "first group shown when several exist");
    const auto ctrl = xkb_mod_mask_t(1) << xkb_keymap_mod_get_index(map, XKB_MOD_NAME_CTRL);
    const auto caps = xkb_mod_mask_t(1) << xkb_keymap_mod_get_index(map, XKB_MOD_NAME_CAPS);
    xkb_state_update_mask(state, ctrl, 0, 0, 0, 0, 1);
    check(layoutName(state) == QString::fromUtf8(xkb_keymap_layout_get_name(map, 1)), "hint follows group switches");
    OnScreenKeyboard panel;
    panel.init(context);
    Compose compose;
    compose.init(context);
    PasswordField field;
    int submits = 0;
    auto* source = state;
    const auto box = OnScreenKeyboard::bounds({ 800, 600 });
    const auto inner = box.adjusted(8, 8, -8, -8);
    const auto point = [inner](double col, double row) {
        return inner.topLeft() + QPointF(inner.width() * col / 13, inner.height() * row / 5);
    };
    const auto tap = [&](double col, double row) {
        return panel.activate(
            point(col, row), box, source,
            [&](xkb_state* local, xkb_keycode_t code) { compose.type(field, local, code); },
            [&] {
                if (!compose.cancel()) {
                    field.backspace();
                }
            },
            [&] { ++submits; }, [&] { compose.reset(); });
    };
    check(!tap(-1, -1) && tap(0, 0) && field.empty(), "outside ignores, padding consumes without typing");
    check(tap(9.5, 2.5) && field.view() == "ò", "uses the active Italian group and ignores physical Ctrl");
    tap(1, 4.5);
    tap(9.5, 2.5);
    tap(9.5, 2.5);
    check(field.view() == "ò@ò", "one-shot AltGr");
    tap(1, 3.5);
    tap(0.5, 2.5);
    tap(0.5, 2.5);
    check(field.view() == "ò@òAa", "one-shot Shift");
    tap(1.5, 0.5);
    tap(6, 4.5);
    check(field.view() == "ò@òAa1 ", "number row and Space");
    tap(12, 2.5);
    tap(12, 4.5);
    check(field.view() == "ò@òAa1" && submits == 1, "Backspace and Enter each dispatch once");
    field.clear();
    tap(8.5, 4.5);
    tap(9.5, 2.5);
    tap(9.5, 2.5);
    check(field.view() == ";;", "the panel can stay on another group without changing the seat");
    panel.reset();
    tap(9.5, 2.5);
    check(field.view() == ";;ò", "reset follows the physical group again");
    check(xkb_state_serialize_mods(state, XKB_STATE_MODS_EFFECTIVE) == ctrl
            && xkb_state_serialize_layout(state, XKB_STATE_LAYOUT_EFFECTIVE) == 1,
        "taps leave the physical state untouched");
    field.clear();
    xkb_state_update_mask(state, 0, 0, caps, 0, 0, 0);
    tap(1, 3.5);
    panel.reset();
    tap(0.5, 2.5);
    check(field.view() == "A", "reset drops virtual Shift and mirrors Caps Lock");
    tap(10.5, 2.5);
    tap(2.5, 1.5);
    check(field.view() == "AÉ", "virtual dead key sequence");
    xkb_state_update_mask(state, 0, 0, 0, 0, 0, 0);
    tap(1, 3.5);
    tap(1, 4.5);
    // US international: Shift+AltGr+minus is a combining dot below.
    // Its keysym has no standalone Unicode character.
    QImage image(800, 600, QImage::Format_RGB32);
    image.fill(Qt::black);
    QPainter painter(&image);
    panel.draw(painter, box, state, Look {});
    painter.end();
    check(image.pixelColor(point(11.2, 0.5).toPoint()).red() > image.pixelColor(point(11, 0.5).toPoint()).red(),
        "the dead key has a visible button");
    tap(11.5, 0.5);
    tap(0.5, 2.5);
    check(field.view() == "AÉạ", "a fourth-level dead key composes and consumes both virtual modifiers");
    field.clear();
    source = nullptr;
    tap(1, 3.5);
    tap(1.5, 0.5);
    check(field.view() == "!", "touch-only seat uses the default map");
    panel.init(nullptr);
    check(tap(12, 4.5) && submits == 1, "without either keymap a tap cannot submit an invisible key");
}

void testExtraKeys(xkb_context* context)
{
    qunsetenv("XKB_DEFAULT_LAYOUT");
    OnScreenKeyboard panel;
    const auto box = OnScreenKeyboard::bounds({ 800, 600 });
    const auto inner = box.adjusted(8, 8, -8, -8);
    xkb_state* physical = nullptr;
    Compose compose;
    PasswordField field;
    const auto tap = [&](double column, double row, int columns = 13) {
        const auto pos = inner.topLeft() + QPointF(inner.width() * column / columns, inner.height() * row / 5);
        panel.activate(
            pos, box, physical, [&](xkb_state* state, xkb_keycode_t code) { compose.type(field, state, code); }, [] {},
            [] {}, [] {});
    };
    const auto shift = [&] { tap(1, 3.5, 14); };
    const auto ab11 = [&] { tap(13.5, 3.5, 14); };
    panel.init(context, { { QStringLiteral("keyboard-layout"), QStringLiteral("jp") } });
    shift();
    ab11();
    ab11();
    tap(12.5, 3.5, 14);
    check(field.view() == "_\\/", "JIS underscore with one-shot Shift, backslash and adjacent slash without a seat");

    field.clear();
    panel.init(context, { { QStringLiteral("keyboard-layout"), QStringLiteral("br") } });
    tap(2.5, 3.5, 14);
    tap(12.5, 3.5, 14);
    ab11();
    shift();
    ab11();
    tap(1, 4.5);
    ab11();
    shift();
    tap(1, 4.5);
    ab11();
    check(field.view() == "\\;/?°¿", "ABNT2 keeps LSGT, AB10 and all four levels of AB11");

    const auto groups = keyboard(context, "us,jp", ",OADG109A");
    check(bool(groups), "US and Japanese keymaps compile");
    if (!groups) {
        return;
    }
    physical = groups.get();
    field.clear();
    tap(12.5, 0.5);
    tap(12.5, 3.5);
    tap(8.5, 4.5);
    QImage image(1000, 750, QImage::Format_RGB32);
    image.fill(Qt::black);
    QPainter painter(&image);
    painter.scale(1.25, 1.25);
    panel.draw(painter, box, physical, Look {});
    painter.end();
    for (double row : { 0.5, 3.5 }) {
        const auto red = [&](double column) {
            const auto point = inner.topLeft() + QPointF(inner.width() * column / 14, inner.height() * row / 5);
            return image.pixelColor((point * 1.25).toPoint()).red();
        };
        check(red(13.2) > red(13), "the extra key is drawn after the gap at 125%");
    }
    tap(13.5, 0.5, 14);
    shift();
    ab11();
    check(field.view() == "=/¥_" && xkb_state_serialize_layout(physical, XKB_STATE_LAYOUT_EFFECTIVE) == 0,
        "only the panel switches from 13 US columns to the JIS yen and underscore keys");

    // A shifted-only key still reserves its place before Shift is pressed.
    const char* shifted = R"xkb(xkb_keymap {
        xkb_keycodes { include "evdev+aliases(qwerty)" };
        xkb_types { include "complete" };
        xkb_compatibility { include "complete" };
        xkb_symbols { include "pc+us" key <AB11> { [ NoSymbol, underscore ] }; };
    };)xkb";
    auto* map = xkb_keymap_new_from_string(context, shifted, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    const State partial(map ? xkb_state_new(map) : nullptr, xkb_state_unref);
    xkb_keymap_unref(map);
    check(bool(partial), "shifted-only keymap compiles");
    if (partial) {
        physical = partial.get();
        panel.reset();
        field.clear();
        tap(12.5, 3.5, 14);
        ab11();
        shift();
        ab11();
        check(field.view() == "/_", "a blank base level neither moves the adjacent key nor types text");
    }
}

void testMultipleSymbols(xkb_context* context)
{
    const char* source = R"xkb(xkb_keymap {
        xkb_keycodes { include "evdev+aliases(qwerty)" };
        xkb_types { include "complete" };
        xkb_compatibility { include "complete" };
        xkb_symbols {
            include "pc+us"
            replace key <AC01> { symbols[Group1] = [ { U0061, U0062 } ] };
            replace key <AC02> { symbols[Group1] = [ { U0061, Tab } ] };
            replace key <AE13> { symbols[Group1] = [ { U00E9, U20AC } ] };
            replace key <AB11> { symbols[Group1] = [ { W, W, W, W, W, W } ] };
        };
    };)xkb";
    auto* map = xkb_keymap_new_from_string(context, source, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    const State physical(map ? xkb_state_new(map) : nullptr, xkb_state_unref);
    xkb_keymap_unref(map);
    if (!physical) {
        check(false, "multi-symbol keymap compiles");
        return;
    }

    OnScreenKeyboard panel;
    Compose compose;
    compose.init(context);
    PasswordField hardware;
    PasswordField touch;
    const auto box = OnScreenKeyboard::bounds({ 360, 640 });
    const auto inner = box.adjusted(8, 8, -8, -8);
    QImage image(360, 640, QImage::Format_RGB32);
    image.fill(Qt::black);
    QPainter painter(&image);
    panel.draw(painter, box, physical.get(), Look {});
    painter.end();
    const auto compare = [&](const char* key, double column, double row, int columns, std::string_view expected) {
        const auto code = xkb_keymap_key_by_name(xkb_state_get_keymap(physical.get()), key);
        hardware.clear();
        touch.clear();
        compose.type(hardware, physical.get(), code);
        check(hardware.view() == expected, "physical key emits the whole sequence or rejects it in full");
        const double width = inner.width() / columns;
        const auto center = inner.topLeft() + QPointF(width * column, inner.height() * row / 5);
        int calls = 0;
        panel.activate(
            center, box, physical.get(),
            [&](xkb_state* state, xkb_keycode_t pressed) {
                ++calls;
                compose.type(touch, state, pressed);
            },
            [] {}, [] {}, [] {});
        check(calls == (expected.empty() ? 0 : 1) && touch.view() == hardware.view(),
            "panel dispatches one printable sequence just like its physical key");
        bool ink = false;
        for (int y = int(center.y()) - 8; y <= int(center.y()) + 8; ++y) {
            for (int x = int(center.x() - width / 2); x < center.x() + width / 2; ++x) {
                if (qRed(image.pixel(x, y)) > 120) {
                    ink = true;
                    check(std::abs(x + 0.5 - center.x()) < width / 2 - 1, "the legend stays inside its key");
                }
            }
        }
        check(ink == !expected.empty(), "printable multi-symbol keys have visible legends on a narrow panel");
    };
    compare("AC01", 0.5, 2.5, 13, "ab");
    compare("AC02", 1.5, 2.5, 13, "");
    compare("AE13", 13.5, 0.5, 14, "é€");
    compare("AB11", 13.5, 3.5, 14, "WWWWWW");
}

void testFallback(xkb_context* context, const QString& path)
{
    QFile file(path);
    const QByteArray text = R"(Section "InputClass"
    Option "XkbLayout" "it"
    Option "XkbOptions" "eurosign:e"
EndSection
)";
    if (!file.open(QIODevice::WriteOnly) || file.write(text) != text.size()) {
        check(false, "private localed configuration");
        return;
    }
    file.close();
    qunsetenv("XKB_DEFAULT_LAYOUT");
    OnScreenKeyboard panel;
    SeatKeyboard seat;
    int switches = 0;
    const auto box = OnScreenKeyboard::bounds({ 800, 600 });
    const auto inner = box.adjusted(8, 8, -8, -8);
    const auto tap = [&](double col, double row) {
        const auto pos = inner.topLeft() + QPointF(inner.width() * col / 13, inner.height() * row / 5);
        xkb_keysym_t sym = XKB_KEY_NoSymbol;
        panel.activate(
            pos, box, seat.state(),
            [&](xkb_state* state, xkb_keycode_t code) { sym = xkb_state_key_get_one_sym(state, code); }, [] {}, [] {},
            [&] { ++switches; });
        return sym;
    };
    panel.init(context);
    check(tap(9.5, 2.5) == XKB_KEY_ograve, "touch-only seat inherits localed layout");
    check(tap(8.5, 4.5) == XKB_KEY_space && !switches, "one group keeps a full-width space bar");
    const auto us = keyboard(context, "us");
    if (!us) {
        check(false, "physical keymap compiles");
        return;
    }
    auto* map = xkb_state_get_keymap(us.get());
    const auto caps = xkb_mod_mask_t(1) << xkb_keymap_mod_get_index(map, XKB_MOD_NAME_CAPS);
    seat.replace(map);
    check(!seat.modifiers(0, 0, caps, 0).showCaps && seat.capsLock(), "first Caps state is silent");
    check(tap(9.5, 2.5) == XKB_KEY_semicolon && tap(0.5, 2.5) == XKB_KEY_A, "seat layout and Caps take priority");
    seat.replace(nullptr);
    check(!seat.capsLock() && !seat.modifiers(0, 0, caps, 0).caps && tap(9.5, 2.5) == XKB_KEY_ograve
            && tap(0.5, 2.5) == XKB_KEY_a,
        "losing the keymap drops Caps and restores the configured fallback");
    seat.replace(map);
    check(!seat.modifiers(0, 0, caps, 0).showCaps && seat.modifiers(0, 0, 0, 0).showCaps,
        "only a subsequent Caps change is announced after reconnection");
    seat.replace(nullptr);
    QHash<QString, QString> conf { { QStringLiteral("keyboard-layout"), QStringLiteral("us") } };
    panel.init(context, conf);
    tap(1, 4.5);
    check(tap(2.5, 1.5) == XKB_KEY_EuroSign, "system options apply independently of the chosen layout");
    conf.insert(QStringLiteral("keyboard-options"), QString());
    panel.init(context, conf);
    tap(1, 4.5);
    check(tap(2.5, 1.5) == XKB_KEY_e, "an explicit empty option overrides localed");
    conf.insert(QStringLiteral("keyboard-options"), QStringLiteral("eurosign:e"));
    panel.init(context, conf);
    tap(1, 4.5);
    check(tap(2.5, 1.5) == XKB_KEY_EuroSign, "Vela keyboard options");
    conf.insert(QStringLiteral("keyboard-layout"), QStringLiteral("us,it"));
    conf.insert(QStringLiteral("keyboard-variant"), QStringLiteral("intl,"));
    panel.init(context, conf);
    check(tap(10.5, 2.5) == XKB_KEY_dead_acute, "Vela layout and variant override localed");
    tap(1, 3.5);
    tap(8.5, 4.5);
    check(switches == 1 && tap(9.5, 2.5) == XKB_KEY_ograve, "touch-only layout switch also clears Shift");
    tap(12, 4.5);
    check(tap(9.5, 2.5) == XKB_KEY_ograve, "an ignored Enter keeps the selected layout");
    tap(8.5, 4.5);
    check(switches == 2 && tap(10.5, 2.5) == XKB_KEY_dead_acute, "touch-only layouts cycle");
    qputenv("XKB_DEFAULT_LAYOUT", "de");
    qputenv("XKB_DEFAULT_VARIANT", "nodeadkeys");
    qputenv("XKB_DEFAULT_OPTIONS", "eurosign:5");
    panel.init(context, conf);
    check(tap(5.5, 1.5) == XKB_KEY_z && tap(0.5, 0.5) == XKB_KEY_asciicircum,
        "environment layout and variant have priority");
    tap(1, 4.5);
    check(tap(5.5, 0.5) == XKB_KEY_EuroSign, "environment options have priority");
}

void testDrawing(xkb_state* state)
{
    OnScreenKeyboard panel;
    for (QSize size : { QSize(360, 640), QSize(800, 480), QSize(1280, 720) }) {
        const QRectF box = OnScreenKeyboard::bounds(size);
        check(QRectF(QPointF(), size).contains(box) && box.top() > size.height() / 2, "panel fits below the login");
        for (double scale : { 1.0, 1.25, 1.5 }) {
            QImage image(size * scale, QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::transparent);
            QPainter painter(&image);
            painter.scale(scale, scale);
            const Look look;
            panel.draw(painter, box, state, look);
            painter.end();
            const auto inner = box.adjusted(8, 8, -8, -8);
            const QPointF enter = inner.topLeft() + QPointF(inner.width() * 12.25 / 13, inner.height() * 4.5 / 5);
            check(image.pixelColor((enter * scale).toPoint()) == look.accent
                    && image.pixelColor((size * scale).width() / 2, 0).alpha() == 0,
                "Enter is painted at its hit target in logical coordinates");
        }
    }
}

} // namespace

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    QTemporaryDir dir;
    QFile file(dir.filePath(QStringLiteral("Compose")));
    const QByteArray table = R"(<dead_acute> <e> : "é"
<dead_acute> <E> : "É"
<dead_belowdot> <a> : "ạ"
<Multi_key> <a> <e> : "æ"
<Multi_key> <c> <c> : "a\011b"
)";
    if (!dir.isValid() || !file.open(QIODevice::WriteOnly) || file.write(table) != table.size()) {
        return 1;
    }
    file.close();
    qputenv("XCOMPOSEFILE", QFile::encodeName(file.fileName()));
    qputenv("LC_ALL", "C");
    const auto localed = dir.filePath(QStringLiteral("00-keyboard.conf"));
    qputenv("VELA_LOCALED_KEYBOARD", QFile::encodeName(localed));
    qunsetenv("XKB_DEFAULT_RULES");
    qunsetenv("XKB_DEFAULT_MODEL");
    qputenv("XKB_DEFAULT_LAYOUT", "us");
    qunsetenv("XKB_DEFAULT_VARIANT");
    qunsetenv("XKB_DEFAULT_OPTIONS");
    auto* context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (!context) {
        return 1;
    }
    const auto single = keyboard(context, "us", "intl");
    const auto multiple = keyboard(context, "us,it", "intl,");
    check(single && multiple, "test keymaps compile");
    if (single && multiple) {
        testCompose(context, single.get());
        testPanel(context, multiple.get());
        testDrawing(multiple.get());
        testExtraKeys(context);
        testMultipleSymbols(context);
        testFallback(context, localed);
    }
    xkb_context_unref(context);
    return failures ? 1 : 0;
}
