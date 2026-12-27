// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// vela-lock: Vela's lock screen.
//
// It uses ext-session-lock-v1: the compositor shows only our surfaces (one per
// output) until we unlock, and if this program fails the screen stays locked.
// Like Windows 11: first the big time and date over the wallpaper; a key or a
// click shows the user and the password.
//
// It draws with QPainter into reused double-buffered wl_shm buffers, at each
// output's exact scale (fractional-scale-v1 + viewporter). Qt is used only for
// fonts and images ("offscreen" platform); the Wayland connection is ours. The
// password is held in a fixed, explicit_bzero-wiped buffer and checked with
// PAM (the "vela-lock" service, or "login" if not installed) on a managed
// joinable worker thread: a failure makes you wait a few seconds.

#include "alloc/new_handler.h"
#include "ext-session-lock-v1-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"

#include "clockformat.h"
#include "dates.h"
#include "coredump.h"
#include "defaults.h"
#include "drawing.h"
#include "language.h"
#include "pam_auth.h"
#include "password_field.h"
#include "secret.h"
#include "shm_pool.h"
#include "velaconf.h"
#include "wallpaperblur.h"

extern "C" {
#include "shortcuts.h"
}

#include <QAbstractEventDispatcher>
#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QSettings>
#include <QSocketNotifier>
#include <QSvgRenderer>
#include <QTimer>

#include <pwd.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

using vela::lock::Authenticator;
using vela::lock::KeyRepeat;
using vela::lock::Mode;
using vela::lock::PasswordField;
using vela::lock::SecretBuffer;
using vela::lock::ShmPool;
using vela::lock::ShmSlot;
using vela::lock::wipeMemory;

struct LockSession;

struct Screen {
    LockSession* session = nullptr;
    uint32_t name = 0;
    wl_output* output = nullptr;
    wl_surface* surface = nullptr;
    ext_session_lock_surface_v1* lockSurface = nullptr;
    wp_viewport* viewport = nullptr;
    wp_fractional_scale_v1* fractional = nullptr;
    int width = 0; // logical, from the configure
    int height = 0;
    uint32_t scale120 = 120;
    bool configured = false;
    QImage background; // wallpaper already scaled and darkened, for this size
    QImage backgroundBlurred;
    uint32_t blurredScale120 = 0; // blur radius depends on output scale, not only pixel dimensions
    ShmPool buffers;
    // A buffer that couldn't be allocated: the scene is drawn again a
    // second later, not only on the next key or clock tick.
    QTimer allocationRetry;

    ~Screen()
    {
        buffers.destroyAll();
        if (lockSurface) {
            ext_session_lock_surface_v1_destroy(lockSurface);
        }
        if (fractional) {
            wp_fractional_scale_v1_destroy(fractional);
        }
        if (viewport) {
            wp_viewport_destroy(viewport);
        }
        if (surface) {
            wl_surface_destroy(surface);
        }
        if (output) {
            wl_output_destroy(output);
        }
    }
};

struct LockSession {
    QGuiApplication* app = nullptr;
    wl_display* display = nullptr;
    wl_registry* registry = nullptr;
    wl_compositor* compositor = nullptr;
    wl_shm* shm = nullptr;
    wl_seat* seat = nullptr;
    wl_keyboard* keyboard = nullptr;
    wl_pointer* pointer = nullptr;
    ext_session_lock_manager_v1* lockManager = nullptr;
    ext_session_lock_v1* lock = nullptr;
    wp_viewporter* viewporter = nullptr;
    wp_fractional_scale_manager_v1* fractionalManager = nullptr;
    std::vector<std::unique_ptr<Screen>> screens;

    xkb_context* xkb = nullptr;
    xkb_keymap* keymap = nullptr;
    xkb_state* xkbState = nullptr;

    Mode mode = Mode::Clock;
    PasswordField password;
    // A held Backspace: the timer runs while the repeat is active.
    KeyRepeat repeat;
    QTimer repeatTimer;
    Authenticator authenticator;
    QString message;
    qint64 lastInputMs = 0;
    bool unlocked = false;
    // The compositor sent `locked`: from then on only unlock_and_destroy may
    // end the lock object (a plain destroy is a protocol error).
    bool locked = false;
    // The compositor sent `finished` and we answered it: the reply must reach
    // it before we disconnect.
    bool finishedAnswered = false;

    bool capsLock = false;
    // The Caps Lock display (docs/keyboard.md §8.3): the first modifiers event
    // says where Caps Lock starts; each change after it shows the display, for
    // `capsHoldMs` then fading in `capsFadeMs`, unless caps-lock-osd=no.
    bool capsKnown = false;
    bool capsDisplayEnabled = true;
    bool capsDisplayOn = false;
    double capsDisplay = 0;
    qint64 capsHoldMs = 1500;
    qint64 capsFadeMs = 200;
    QElapsedTimer capsShown;
    QTimer* capsFrames = nullptr;
    std::string userName;
    QString displayName;
    // 24-hour or 12-hour, as the taskbar shows it (shell/src/clockformat.h).
    QString timeFormat = vela::clock::timeFormat(true);
    // The date, as everywhere in Vela (common/src/dates.h).
    QString dateFormat;
    // The theme's and the accent's (look.h): Vela's blue and the default
    // drawing until main() reads them, and if it can't.
    vela::lock::Look look;

    ~LockSession() { cleanup(); }

    void cleanup()
    {
        // Stop any in-flight PAM thread before destroying Wayland/Qt state.
        authenticator.shutdown();
        password.clear();
        screens.clear();
        if (lock) {
            if (locked) {
                // Leaving without the user's password (a local error): never
                // unlock, and never send destroy (a protocol error once
                // locked). Disconnecting keeps the session locked, as the
                // protocol requires for a client that goes away.
                wl_proxy_destroy(reinterpret_cast<wl_proxy*>(lock));
            } else {
                ext_session_lock_v1_destroy(lock);
            }
            lock = nullptr;
        }
        releaseKeyboard();
        releasePointer();
        if (seat) {
            if (wl_seat_get_version(seat) >= WL_SEAT_RELEASE_SINCE_VERSION) {
                wl_seat_release(seat);
            } else {
                wl_seat_destroy(seat);
            }
            seat = nullptr;
        }
        if (lockManager) {
            ext_session_lock_manager_v1_destroy(lockManager);
            lockManager = nullptr;
        }
        if (fractionalManager) {
            wp_fractional_scale_manager_v1_destroy(fractionalManager);
            fractionalManager = nullptr;
        }
        if (viewporter) {
            wp_viewporter_destroy(viewporter);
            viewporter = nullptr;
        }
        if (shm) {
            wl_shm_destroy(shm);
            shm = nullptr;
        }
        if (compositor) {
            wl_compositor_destroy(compositor);
            compositor = nullptr;
        }
        if (registry) {
            wl_registry_destroy(registry);
            registry = nullptr;
        }
        if (xkbState) {
            xkb_state_unref(xkbState);
            xkbState = nullptr;
        }
        if (keymap) {
            xkb_keymap_unref(keymap);
            keymap = nullptr;
        }
        if (xkb) {
            xkb_context_unref(xkb);
            xkb = nullptr;
        }
        if (display) {
            // Requests sent last (the reply to `finished`, the destructors
            // above) must reach the compositor before the socket closes.
            if (finishedAnswered) {
                wl_display_roundtrip(display);
            } else {
                wl_display_flush(display);
            }
            wl_display_disconnect(display);
            display = nullptr;
        }
    }

    void startRepeat(uint32_t key)
    {
        if (repeat.press(key)) {
            repeatTimer.start(repeat.delay());
        }
    }

    void stopRepeat()
    {
        repeat.stop();
        repeatTimer.stop();
    }

    // The timer: once more what the held Backspace does.
    void repeatBackspace()
    {
        if (!repeat.active() || mode != Mode::Login || !password.backspace()) {
            stopRepeat();
            return;
        }
        activity();
        redrawAll();
        if (password.empty()) {
            stopRepeat();
        } else if (repeatTimer.interval() != repeat.interval()) {
            // After the first delay, or at a rate changed meanwhile.
            repeatTimer.start(repeat.interval());
        }
    }

    void releaseKeyboard()
    {
        // Its keys' releases may never arrive.
        stopRepeat();
        if (!keyboard) {
            return;
        }
        if (seat && wl_seat_get_version(seat) >= WL_KEYBOARD_RELEASE_SINCE_VERSION) {
            wl_keyboard_release(keyboard);
        } else {
            wl_keyboard_destroy(keyboard);
        }
        keyboard = nullptr;
    }

    void releasePointer()
    {
        if (!pointer) {
            return;
        }
        if (seat && wl_seat_get_version(seat) >= WL_POINTER_RELEASE_SINCE_VERSION) {
            wl_pointer_release(pointer);
        } else {
            wl_pointer_destroy(pointer);
        }
        pointer = nullptr;
    }

    void activity() { lastInputMs = QDateTime::currentMSecsSinceEpoch(); }

    void showLogin()
    {
        if (mode == Mode::Clock) {
            mode = Mode::Login;
            message.clear();
            redrawAll();
        }
    }

    void draw(Screen& screen);
    void redrawAll();
    void submit();

    // The answer to `finished` leaves at once: cleanup() first waits for a
    // PAM check still running, which can take seconds. A full socket
    // (EAGAIN) is left to cleanup()'s roundtrip.
    void flushFinishedReply() const
    {
        if (display) {
            wl_display_flush(display);
        }
    }
    void createLockSurface(Screen& screen);
};

// --------------------------------------------------------- wallpaper --

QImage wallpaperFor(int width, int height)
{
    const QString path = qEnvironmentVariable("VELA_WALLPAPER", vela::defaults::wallpaper());
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(QColor(6, 24, 45));
    QPainter p(&image);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    if (path.endsWith(QLatin1String(".svg"), Qt::CaseInsensitive)) {
        QSvgRenderer svg(path);
        if (svg.isValid()) {
            // Fills by cropping the edges, like the shell's wallpaper.
            const QSizeF size = svg.defaultSize().scaled(width, height, Qt::KeepAspectRatioByExpanding);
            svg.render(&p, QRectF((width - size.width()) / 2, (height - size.height()) / 2, size.width(), size.height()));
        }
    } else {
        const QImage source(path);
        if (!source.isNull()) {
            const QImage scaled = source.scaled(width, height, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
            p.drawImage((width - scaled.width()) / 2, (height - scaled.height()) / 2, scaled);
        }
    }
    return image;
}

// ------------------------------------------------------------ drawing --

void LockSession::draw(Screen& screen)
{
    if (!screen.configured || screen.width <= 0 || screen.height <= 0 || !shm) {
        return;
    }
    const int64_t scaledW = (int64_t(screen.width) * screen.scale120 + 60) / 120;
    const int64_t scaledH = (int64_t(screen.height) * screen.scale120 + 60) / 120;
    if (scaledW <= 0 || scaledH <= 0 || scaledW > INT32_MAX / 4 || scaledH > INT32_MAX) {
        return;
    }
    const int w = int(scaledW);
    const int h = int(scaledH);
    screen.buffers.setShm(shm);
    // With every buffer still held by the compositor, the pool calls back on
    // the next wl_buffer.release and this draws the scene as it is then.
    // Otherwise the allocation failed, and the retry timer draws it.
    ShmSlot* slot = screen.buffers.acquire(w, h);
    if (!slot) {
        if (!screen.buffers.waiting()) {
            screen.allocationRetry.start();
        }
        return;
    }
    screen.allocationRetry.stop();

    if (screen.background.size() != QSize(w, h)) {
        screen.background = wallpaperFor(w, h);
        screen.backgroundBlurred = {};
    }
    // A scale change can preserve the physical buffer size while changing
    // logical dimensions. In that case the blur must still be regenerated.
    if (screen.backgroundBlurred.isNull() || screen.blurredScale120 != screen.scale120) {
        screen.backgroundBlurred = vela::lock::blurWallpaper(screen.background, screen.scale120);
        screen.blurredScale120 = screen.scale120;
    }
    {
        QImage image(static_cast<uchar*>(slot->data), w, h, slot->stride, QImage::Format_RGB32);
        vela::lock::Scene scene;
        scene.mode = mode;
        scene.now = QDateTime::currentDateTime();
        scene.timeFormat = timeFormat;
        scene.dateFormat = dateFormat;
        scene.displayName = displayName;
        scene.passwordEmpty = password.empty();
        scene.passwordChars = vela::lock::passwordCharacters(password.view());
        scene.passwordSelected = password.selected();
        scene.message = message;
        scene.capsLock = capsLock;
        scene.capsDisplay = capsDisplay;
        scene.capsDisplayOn = capsDisplayOn;
        vela::lock::paint(image, screen.background, screen.backgroundBlurred, QSizeF(screen.width, screen.height),
            screen.scale120, look, scene);
    }

    if (screen.viewport) {
        wp_viewport_set_destination(screen.viewport, screen.width, screen.height);
    }
    wl_surface_attach(screen.surface, slot->buffer, 0, 0);
    if (wl_surface_get_version(screen.surface) >= WL_SURFACE_DAMAGE_BUFFER_SINCE_VERSION) {
        wl_surface_damage_buffer(screen.surface, 0, 0, w, h);
    } else {
        // wl_surface before version 4: damage in surface coordinates, all of it.
        wl_surface_damage(screen.surface, 0, 0, INT32_MAX, INT32_MAX);
    }
    wl_surface_commit(screen.surface);
}

void LockSession::redrawAll()
{
    for (auto& screen : screens) {
        draw(*screen);
    }
    if (display && wl_display_flush(display) < 0 && errno != EAGAIN) {
        QGuiApplication::exit(1);
    }
}

// ----------------------------------------------------------------- PAM --

void LockSession::submit()
{
    if (mode != Mode::Login || password.empty()) {
        return;
    }
    mode = Mode::Checking;
    message.clear();
    SecretBuffer secret = password.take();
    redrawAll();

    const bool started = authenticator.start(userName, std::move(secret), [this](bool ok) {
        QMetaObject::invokeMethod(
            app,
            [this, ok] {
                if (ok) {
                    unlocked = true;
                    if (lock) {
                        ext_session_lock_v1_unlock_and_destroy(lock);
                        lock = nullptr;
                    }
                    wl_display_roundtrip(display);
                    QGuiApplication::quit();
                    return;
                }
                mode = Mode::Login;
                message = QCoreApplication::translate("Lock", "The password is incorrect. Try again.");
                redrawAll();
            },
            Qt::QueuedConnection);
    });
    if (!started) {
        fprintf(stderr, "vela-lock: failed to start PAM authentication\n");
        mode = Mode::Login;
        message = QCoreApplication::translate("Lock", "The password is incorrect. Try again.");
        redrawAll();
    }
}

// ------------------------------------------------------------- input --

void onKeymap(void* data, wl_keyboard*, uint32_t format, int fd, uint32_t size)
{
    auto* session = static_cast<LockSession*>(data);
    // Another keyboard or other keys: the held one may mean something else.
    session->stopRepeat();
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || size == 0) {
        close(fd);
        return;
    }
    char* map = static_cast<char*>(mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0));
    close(fd);
    if (map == MAP_FAILED) {
        return;
    }
    const size_t length = map[size - 1] == '\0' ? size - 1 : size;
    xkb_keymap* fresh =
        xkb_keymap_new_from_buffer(session->xkb, map, length, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(map, size);
    if (!fresh) {
        return;
    }
    xkb_state_unref(session->xkbState);
    xkb_keymap_unref(session->keymap);
    session->keymap = fresh;
    session->xkbState = xkb_state_new(session->keymap);
}

// Ctrl+A, and no other modifier: the A as Vela's shortcuts find it, with Caps
// Lock on and in layouts without Latin letters too (docs/keyboard.md §9.2).
bool isSelectAll(xkb_state* state, xkb_keycode_t code)
{
    if (vela_shortcut_mods(state) != VELA_MOD_CTRL) {
        return false;
    }
    vela_press press;
    vela_press_from_state(state, code, &press);
    return press.sym == XKB_KEY_a;
}

// Ctrl, Alt or Super with a key is a shortcut, not text. xkb turns only some
// keys into control characters, which onKey() drops: Ctrl+1 or Super+D would
// still type "1"/"d" or wipe a Ctrl+A selection. Text that the layout itself
// puts on the modifier (then consumed) stays.
bool isModifierShortcut(xkb_state* state, xkb_keycode_t code)
{
    xkb_keymap* keymap = xkb_state_get_keymap(state);
    static constexpr const char* kMods[] = { XKB_MOD_NAME_CTRL, XKB_MOD_NAME_ALT, XKB_MOD_NAME_LOGO };
    for (const char* name : kMods) {
        const xkb_mod_index_t mod = xkb_keymap_mod_get_index(keymap, name);
        if (mod != XKB_MOD_INVALID && xkb_state_mod_index_is_active(state, mod, XKB_STATE_MODS_EFFECTIVE) > 0
            && xkb_state_mod_index_is_consumed(state, code, mod) <= 0) {
            return true;
        }
    }
    return false;
}

void onKey(void* data, wl_keyboard*, uint32_t, uint32_t, uint32_t key, uint32_t state)
{
    auto* session = static_cast<LockSession*>(data);
    // As in the apps: another key pressed, or the held one released, ends
    // the repeat.
    if (state == WL_KEYBOARD_KEY_STATE_PRESSED) {
        session->stopRepeat();
    } else if (state == WL_KEYBOARD_KEY_STATE_RELEASED && session->repeat.release(key)) {
        session->stopRepeat();
    }
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED || !session->xkbState) {
        return;
    }
    session->activity();
    const xkb_keycode_t code = key + 8;
    const xkb_keysym_t sym = xkb_state_key_get_one_sym(session->xkbState, code);
    if (session->mode == Mode::Checking || session->mode == Mode::Recovery) {
        return;
    }
    if (session->mode == Mode::Clock) {
        session->showLogin();
        if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter || sym == XKB_KEY_Escape || sym == XKB_KEY_space) {
            return; // only to make the password appear
        }
    }
    switch (sym) {
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter: session->submit(); return;
    case XKB_KEY_Escape:
        session->password.clear();
        session->message.clear();
        session->mode = Mode::Clock;
        session->redrawAll();
        return;
    case XKB_KEY_BackSpace:
        if (session->password.backspace()) {
            session->redrawAll();
            if (!session->password.empty() && xkb_keymap_key_repeats(session->keymap, code)) {
                session->startRepeat(key);
            }
        }
        return;
    default:
        break;
    }
    if (isModifierShortcut(session->xkbState, code)) {
        if (isSelectAll(session->xkbState, code) && session->password.selectAll()) {
            session->redrawAll();
        }
        return;
    }
    char text[16] {};
    const int length = xkb_state_key_get_utf8(session->xkbState, code, text, sizeof(text));
    if (length > 0 && size_t(length) < sizeof(text) && static_cast<unsigned char>(text[0]) >= 0x20 && text[0] != 0x7f) {
        if (session->password.type(text, size_t(length))) {
            session->message.clear();
            session->redrawAll();
        }
    }
    wipeMemory(text, sizeof(text));
}

void onModifiers(
    void* data, wl_keyboard*, uint32_t, uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group)
{
    auto* session = static_cast<LockSession*>(data);
    if (session->xkbState) {
        xkb_state_update_mask(session->xkbState, depressed, latched, locked, 0, 0, group);
        // Caps Lock from the keyboard's real state, not guessed from letters.
        const bool caps = xkb_state_mod_name_is_active(session->xkbState, XKB_MOD_NAME_CAPS, XKB_STATE_MODS_LOCKED) > 0;
        const bool changed = session->capsKnown && caps != session->capsLock;
        session->capsKnown = true;
        if (changed && session->capsDisplayEnabled && session->capsFrames) {
            session->capsDisplayOn = caps;
            session->capsDisplay = 1;
            session->capsShown.start();
            session->capsFrames->start();
        }
        if (caps != session->capsLock || changed) {
            session->capsLock = caps;
            session->redrawAll();
        }
    }
}

void onEnter(void*, wl_keyboard*, uint32_t, wl_surface*, wl_array*) { }
void onLeave(void* data, wl_keyboard*, uint32_t, wl_surface*)
{
    // The release goes to whoever has the keyboard next.
    static_cast<LockSession*>(data)->stopRepeat();
}
void onRepeat(void* data, wl_keyboard*, int32_t rate, int32_t delay)
{
    auto* session = static_cast<LockSession*>(data);
    session->repeat.setInfo(rate, delay);
    if (!session->repeat.active()) {
        session->stopRepeat();
    }
}
const wl_keyboard_listener keyboardListener { onKeymap, onEnter, onLeave, onKey, onModifiers, onRepeat };

void onPointerEnter(void*, wl_pointer*, uint32_t, wl_surface*, wl_fixed_t, wl_fixed_t) { }
void onPointerLeave(void*, wl_pointer*, uint32_t, wl_surface*) { }
void onPointerMotion(void* data, wl_pointer*, uint32_t, wl_fixed_t, wl_fixed_t)
{
    static_cast<LockSession*>(data)->activity();
}
void onPointerButton(void* data, wl_pointer*, uint32_t, uint32_t, uint32_t, uint32_t state)
{
    auto* session = static_cast<LockSession*>(data);
    session->activity();
    if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
        session->showLogin();
    }
}
void onPointerAxis(void*, wl_pointer*, uint32_t, uint32_t, wl_fixed_t) { }
const wl_pointer_listener pointerListener { onPointerEnter, onPointerLeave, onPointerMotion, onPointerButton, onPointerAxis };

void onSeatCapabilities(void* data, wl_seat*, uint32_t capabilities)
{
    auto* session = static_cast<LockSession*>(data);
    if ((capabilities & WL_SEAT_CAPABILITY_KEYBOARD) && !session->keyboard) {
        session->keyboard = wl_seat_get_keyboard(session->seat);
        wl_keyboard_add_listener(session->keyboard, &keyboardListener, session);
    } else if (!(capabilities & WL_SEAT_CAPABILITY_KEYBOARD) && session->keyboard) {
        session->releaseKeyboard();
    }
    if ((capabilities & WL_SEAT_CAPABILITY_POINTER) && !session->pointer) {
        session->pointer = wl_seat_get_pointer(session->seat);
        wl_pointer_add_listener(session->pointer, &pointerListener, session);
    } else if (!(capabilities & WL_SEAT_CAPABILITY_POINTER) && session->pointer) {
        session->releasePointer();
    }
}
void onSeatName(void*, wl_seat*, const char*) { }
const wl_seat_listener seatListener { onSeatCapabilities, onSeatName };

// ------------------------------------------------------------ surfaces --

void onLockSurfaceConfigure(void* data, ext_session_lock_surface_v1* surface, uint32_t serial, uint32_t width,
    uint32_t height)
{
    auto* screen = static_cast<Screen*>(data);
    ext_session_lock_surface_v1_ack_configure(surface, serial);
    screen->width = int(width);
    screen->height = int(height);
    screen->configured = true;
    screen->session->draw(*screen);
}
const ext_session_lock_surface_v1_listener lockSurfaceListener { onLockSurfaceConfigure };

void onPreferredScale(void* data, wp_fractional_scale_v1*, uint32_t scale)
{
    auto* screen = static_cast<Screen*>(data);
    if (screen->scale120 != scale) {
        screen->scale120 = scale;
        screen->session->draw(*screen);
    }
}
const wp_fractional_scale_v1_listener fractionalListener { onPreferredScale };

void LockSession::createLockSurface(Screen& screen)
{
    if (!lock || screen.lockSurface) {
        return;
    }
    screen.surface = wl_compositor_create_surface(compositor);
    if (viewporter) {
        screen.viewport = wp_viewporter_get_viewport(viewporter, screen.surface);
    }
    if (fractionalManager) {
        screen.fractional = wp_fractional_scale_manager_v1_get_fractional_scale(fractionalManager, screen.surface);
        wp_fractional_scale_v1_add_listener(screen.fractional, &fractionalListener, &screen);
    }
    screen.lockSurface = ext_session_lock_v1_get_lock_surface(lock, screen.surface, screen.output);
    ext_session_lock_surface_v1_add_listener(screen.lockSurface, &lockSurfaceListener, &screen);
}

void onLocked(void* data, ext_session_lock_v1*)
{
    static_cast<LockSession*>(data)->locked = true;
}
void onFinished(void* data, ext_session_lock_v1*)
{
    auto* session = static_cast<LockSession*>(data);
    if (session->unlocked || !session->lock) {
        return;
    }
    // The compositor is done with this lock object and asks for the
    // destructor that matches what it told us: unlock_and_destroy if it had
    // sent `locked` (it unlocks, or lets another client take over: its
    // policy, not our decision), destroy if the lock was never granted.
    session->finishedAnswered = true;
    if (session->locked) {
        fprintf(stderr, "vela-lock: the compositor ended the lock\n");
        ext_session_lock_v1_unlock_and_destroy(session->lock);
        session->lock = nullptr;
        session->flushFinishedReply();
        QGuiApplication::quit();
    } else {
        // The compositor didn't give us the lock (another program already has it).
        fprintf(stderr, "vela-lock: the compositor refused the lock\n");
        ext_session_lock_v1_destroy(session->lock);
        session->lock = nullptr;
        session->flushFinishedReply();
        QGuiApplication::exit(1);
    }
}
const ext_session_lock_v1_listener lockListener { onLocked, onFinished };

// ------------------------------------------------------------ registry --

void onGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t version)
{
    auto* session = static_cast<LockSession*>(data);
    if (!strcmp(interface, wl_compositor_interface.name)) {
        session->compositor = static_cast<wl_compositor*>(
            wl_registry_bind(registry, name, &wl_compositor_interface, std::min(version, 4u)));
    } else if (!strcmp(interface, wl_shm_interface.name)) {
        session->shm = static_cast<wl_shm*>(wl_registry_bind(registry, name, &wl_shm_interface, 1));
    } else if (!strcmp(interface, wl_seat_interface.name) && !session->seat) {
        session->seat =
            static_cast<wl_seat*>(wl_registry_bind(registry, name, &wl_seat_interface, std::min(version, 4u)));
        wl_seat_add_listener(session->seat, &seatListener, session);
    } else if (!strcmp(interface, ext_session_lock_manager_v1_interface.name)) {
        session->lockManager = static_cast<ext_session_lock_manager_v1*>(
            wl_registry_bind(registry, name, &ext_session_lock_manager_v1_interface, 1));
    } else if (!strcmp(interface, wp_viewporter_interface.name)) {
        session->viewporter =
            static_cast<wp_viewporter*>(wl_registry_bind(registry, name, &wp_viewporter_interface, 1));
    } else if (!strcmp(interface, wp_fractional_scale_manager_v1_interface.name)) {
        session->fractionalManager = static_cast<wp_fractional_scale_manager_v1*>(
            wl_registry_bind(registry, name, &wp_fractional_scale_manager_v1_interface, 1));
    } else if (!strcmp(interface, wl_output_interface.name)) {
        auto screen = std::make_unique<Screen>();
        screen->session = session;
        screen->name = name;
        screen->output = static_cast<wl_output*>(wl_registry_bind(registry, name, &wl_output_interface, 1));
        Screen* raw = screen.get();
        raw->buffers.setAvailableHandler([raw] { raw->session->draw(*raw); });
        raw->allocationRetry.setSingleShot(true);
        raw->allocationRetry.setInterval(1000);
        QObject::connect(&raw->allocationRetry, &QTimer::timeout, [raw] { raw->session->draw(*raw); });
        session->createLockSurface(*screen); // output plugged in while locked
        session->screens.push_back(std::move(screen));
    }
}

void onGlobalRemove(void* data, wl_registry*, uint32_t name)
{
    auto* session = static_cast<LockSession*>(data);
    for (auto it = session->screens.begin(); it != session->screens.end(); ++it) {
        if ((*it)->name == name) {
            session->screens.erase(it);
            return;
        }
    }
}
const wl_registry_listener registryListener { onGlobal, onGlobalRemove };

} // namespace

int main(int argc, char* argv[])
{
    vela::install_new_handler("vela-lock");
    vela::lock::limitCoreDumps();

    // Qt only for fonts and images: no Qt window.
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    vela::language::install(QStringLiteral("vela-lock")); // draws every frame: nothing to retranslate

    LockSession session;
    if (qEnvironmentVariableIsSet("VELA_LOCK_RECOVERY")) {
        session.mode = Mode::Recovery;
    }
    session.app = &app;
    session.timeFormat =
        vela::clock::timeFormat(vela::clock::hour24(QSettings(QStringLiteral("Vela"), QStringLiteral("vela-shell"))));
    session.dateFormat = vela::dates::Dates::instance()->fullDayMonth();
    // A theme or cache that can't be read leaves the default look: the
    // screen locks whatever happens here.
    try {
        session.look = vela::lock::configuredLook();
    } catch (...) {
        session.look = {};
    }

    if (const passwd* pw = getpwuid(getuid())) {
        session.userName = pw->pw_name ? pw->pw_name : "";
        session.displayName = QString::fromLocal8Bit(pw->pw_gecos).section(QLatin1Char(','), 0, 0);
        if (session.displayName.isEmpty()) {
            session.displayName = QString::fromLocal8Bit(session.userName.c_str());
        }
    }

    session.display = wl_display_connect(nullptr);
    if (!session.display) {
        fprintf(stderr, "vela-lock: no Wayland compositor\n");
        return 1;
    }
    session.xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    session.registry = wl_display_get_registry(session.display);
    wl_registry_add_listener(session.registry, &registryListener, &session);
    wl_display_roundtrip(session.display);
    if (!session.compositor || !session.shm || !session.lockManager) {
        fprintf(stderr, "vela-lock: the compositor doesn't offer ext-session-lock-v1\n");
        return 1;
    }
    // The compositor has checked this connection: dumps can now be disabled
    // entirely (lock/coredump.h). No password exists yet.
    if (!vela::lock::makeUndumpable()) {
        return 1;
    }

    session.lock = ext_session_lock_manager_v1_lock(session.lockManager);
    ext_session_lock_v1_add_listener(session.lock, &lockListener, &session);
    for (auto& screen : session.screens) {
        session.createLockSurface(*screen);
    }
    wl_display_roundtrip(session.display);
    // `finished` usually comes right away (another locker holds the lock):
    // QGuiApplication::exit() does nothing before the loop runs, so leave here.
    if (session.finishedAnswered) {
        const bool ended = session.locked;
        session.cleanup();
        return ended ? 0 : 1;
    }

    // Wayland events inside Qt's loop.
    QSocketNotifier notifier(wl_display_get_fd(session.display), QSocketNotifier::Read);
    QObject::connect(&notifier, &QSocketNotifier::activated, &app, [&session] {
        if (wl_display_dispatch(session.display) < 0) {
            QGuiApplication::exit(1);
        }
    });
    QObject::connect(QAbstractEventDispatcher::instance(), &QAbstractEventDispatcher::aboutToBlock, &app, [&session] {
        if (wl_display_dispatch_pending(session.display) < 0) {
            QGuiApplication::exit(1);
            return;
        }
        if (wl_display_flush(session.display) < 0 && errno != EAGAIN) {
            QGuiApplication::exit(1);
        }
    });

    // The rate the user chose: a coarse timer is up to 5% off.
    session.repeatTimer.setTimerType(Qt::PreciseTimer);
    QObject::connect(&session.repeatTimer, &QTimer::timeout, &app, [&session] { session.repeatBackspace(); });

    // The clock changes every minute; the password disappears after 30 s of
    // nothing.
    QTimer tick;
    QString shownMinute;
    QObject::connect(&tick, &QTimer::timeout, &tick, [&session, &shownMinute] {
        if (session.mode == Mode::Login && QDateTime::currentMSecsSinceEpoch() - session.lastInputMs > 30000) {
            session.password.clear();
            session.message.clear();
            session.mode = Mode::Clock;
            session.redrawAll();
            return;
        }
        const QString minute = QTime::currentTime().toString(QStringLiteral("HH:mm"));
        if (session.mode == Mode::Clock && minute != shownMinute) {
            shownMinute = minute;
            session.redrawAll();
        }
    });
    tick.start(1000);

    // The Caps Lock display: a second and a half at Vela's durations, then
    // the shell's exit fade (Theme.normal), at once without animations.
    {
        const QHash<QString, QString> conf = vela::conf::read(vela::language::configPath());
        session.capsDisplayEnabled = vela::conf::flag(conf, QStringLiteral("caps-lock-osd"), true);
        const vela::conf::Motion motion = vela::conf::motion(conf);
        session.capsHoldMs = qRound(1500 * (motion.effects ? motion.duration : 1.0));
        session.capsFadeMs = motion.effects ? qRound(200 * motion.duration) : 0;
    }
    // Redrawn while it fades, still while it holds.
    QTimer frames;
    frames.setInterval(33);
    session.capsFrames = &frames;
    QObject::connect(&frames, &QTimer::timeout, &frames, [&session, &frames] {
        const double opacity =
            vela::lock::capsDisplayOpacity(session.capsShown.elapsed(), session.capsHoldMs, session.capsFadeMs);
        if (opacity != session.capsDisplay) {
            session.capsDisplay = opacity;
            session.redrawAll();
        }
        if (opacity <= 0) {
            frames.stop();
        }
    });

    const int result = app.exec();
    const bool unlocked = session.unlocked;
    session.cleanup();
    return unlocked ? 0 : result;
}
