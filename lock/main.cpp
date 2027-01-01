// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// vela-lock: Vela's lock screen.
//
// It uses ext-session-lock-v1: the compositor shows only our surfaces (one per
// output) until we unlock, and if this program fails the screen stays locked.
// A key or a click opens the password field on one output at a time.
//
// It draws with QPainter into reused double-buffered wl_shm buffers, at each
// output's exact scale (fractional-scale-v1 + viewporter). Qt uses the offscreen
// platform. The Wayland connection is ours. The
// password is held in a fixed, explicit_bzero-wiped buffer and checked with
// PAM (the "vela-lock" service, or "login" if not installed) on a managed
// joinable worker thread: a failure makes you wait a few seconds.

#include "alloc/new_handler.h"
#include "cursor-shape-v1-client-protocol.h"
#include "ext-session-lock-v1-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"

#include "artwork.h"
#include "clockformat.h"
#include "dates.h"
#include "coredump.h"
#include "drawing.h"
#include "handshake.h"
#include "keyboard.h"
#include "language.h"
#include "onscreenkeyboard.h"
#include "pam_auth.h"
#include "password_field.h"
#include "secret.h"
#include "shm_pool.h"
#include "velaconf.h"
#include "status.h"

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
#include <QTimer>

#include <linux/input-event-codes.h>
#include <pwd.h>
#include <sys/mman.h>
#include <sys/stat.h>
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
using vela::lock::AuthResult;
using vela::lock::KeyRepeat;
using vela::lock::Mode;
using vela::lock::OnScreenKeyboard;
using vela::lock::PasswordField;
using vela::lock::Scene;
using vela::lock::SecretBuffer;
using vela::lock::ShmPool;
using vela::lock::ShmSlot;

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
    std::shared_ptr<vela::lock::Artwork> art;
    vela::lock::ContrastCache contrastCache;
    wl_callback* frame = nullptr;
    uint64_t revision = 1;

    QSizeF logical() const { return QSizeF(width, height); }

    ShmPool buffers;
    // A buffer that couldn't be allocated: the scene is drawn again a
    // second later, not only on the next key or clock tick.
    QTimer allocationRetry;

    ~Screen()
    {
        if (frame) {
            wl_callback_destroy(frame);
        }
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
    wp_cursor_shape_manager_v1* cursorManager = nullptr;
    wp_cursor_shape_device_v1* cursorDevice = nullptr;
    wl_touch* touch = nullptr;
    Screen* active = nullptr;
    Screen* focused = nullptr;
    Screen* hovered = nullptr;
    QPointF cursor;
    Screen* touched = nullptr;
    int32_t touchId = 0;
    QPointF touchOrigin;
    ext_session_lock_manager_v1* lockManager = nullptr;
    ext_session_lock_v1* lock = nullptr;
    wp_viewporter* viewporter = nullptr;
    wp_fractional_scale_manager_v1* fractionalManager = nullptr;
    std::vector<std::unique_ptr<Screen>> screens;

    xkb_context* xkb = nullptr;
    vela::lock::SeatKeyboard physical;

    Mode mode = Mode::Clock;
    PasswordField password;
    // A held Backspace: the timer runs while the repeat is active.
    KeyRepeat repeat;
    QTimer repeatTimer;
    Authenticator authenticator;
    QString message;
    vela::lock::Compose compose;
    OnScreenKeyboard panel;
    bool panelVisible = false;
    bool automaticPanel = false;
    QTimer inactivity;
    QTimer minute;
    QElapsedTimer transition;
    int transitionMs = 0;
    vela::lock::ArtworkLoader loader;
    QString wallpaper;
    QImage avatar;
    bool mediaControls = false;
    vela::lock::BatteryMonitor battery;
    vela::lock::LockHandshake handshake;

    // The Caps Lock display (docs/keyboard.md §8.3): the first modifiers event
    // says where Caps Lock starts; each change after it shows the display, for
    // `capsHoldMs` then fading in `capsFadeMs`, unless caps-lock-osd=no.
    bool capsDisplayEnabled = true;
    bool capsDisplayOn = false;
    qint64 capsHoldMs = 1500;
    qint64 capsFadeMs = 200;
    QElapsedTimer capsShown;
    QTimer capsHold;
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

    bool cleanup()
    {
        bool succeeded = false;
        // Stop any in-flight PAM thread before destroying Wayland/Qt state.
        authenticator.shutdown();
        password.clear();
        screens.clear();
        if (lock) {
            if (handshake.canAuthenticate()) {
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
        releaseTouch();
        if (cursorManager) {
            wp_cursor_shape_manager_v1_destroy(cursorManager);
            cursorManager = nullptr;
        }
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
        if (xkb) {
            xkb_context_unref(xkb);
            xkb = nullptr;
        }
        if (display) {
            // Requests sent last (the reply to `finished`, the destructors
            // above) must reach the compositor before the socket closes.
            if (handshake.answered()) {
                succeeded = handshake.succeeded(wl_display_roundtrip(display));
            } else {
                wl_display_flush(display);
            }
            wl_display_disconnect(display);
            display = nullptr;
        }
        return succeeded;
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
        redrawField();
        if (password.empty()) {
            stopRepeat();
        } else if (repeatTimer.interval() != repeat.interval()) {
            // After the first delay, or at a rate changed meanwhile.
            repeatTimer.start(repeat.interval());
        }
    }

    void replaceKeymap(xkb_keymap* map)
    {
        // Neither the held key nor an unfinished tap or Compose sequence
        // belongs to the new map. A missing map restores the panel fallback.
        stopRepeat();
        touched = nullptr;
        compose.reset();
        panel.reset();
        physical.replace(map);
        capsShown.invalidate();
        capsHold.stop();
        capsDisplayOn = false;
    }

    void releaseKeyboard()
    {
        focused = nullptr;
        replaceKeymap(nullptr);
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
        hovered = nullptr;
        if (cursorDevice) {
            wp_cursor_shape_device_v1_destroy(cursorDevice);
            cursorDevice = nullptr;
        }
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

    void releaseTouch()
    {
        touched = nullptr;
        if (touch) {
            if (wl_touch_get_version(touch) >= WL_TOUCH_RELEASE_SINCE_VERSION) {
                wl_touch_release(touch);
            } else {
                wl_touch_destroy(touch);
            }
            touch = nullptr;
        }
    }

    Screen* find(wl_surface* surface) const
    {
        for (const auto& screen : screens) {
            if (screen->surface == surface) {
                return screen.get();
            }
        }
        return nullptr;
    }

    // The recovery locker only displays the wait message. The compositor
    // replaces it with a fresh locker once the session can accept input.
    bool acceptsInput() const { return mode == Mode::Clock || mode == Mode::Login; }

    Mode modeFor(const Screen& screen) const
    {
        return mode == Mode::Recovery || active == &screen ? mode : Mode::Clock;
    }

    void activity()
    {
        if (mode == Mode::Login) {
            inactivity.start();
        }
    }

    void clock()
    {
        touched = nullptr;
        stopRepeat();
        compose.reset();
        panel.reset();
        panelVisible = false;
        automaticPanel = false;
        password.clear();
        message.clear();
        mode = Mode::Clock;
        inactivity.stop();
        transition.invalidate();
        redrawAll();
    }

    void showLogin(Screen* screen, bool fromTouch = false)
    {
        if (!screen || !acceptsInput()) {
            return;
        }
        if (mode == Mode::Clock || active != screen) {
            active = screen;
            mode = Mode::Login;
            stopRepeat();
            compose.reset();
            panel.reset();
            automaticPanel = panelVisible = fromTouch;
            if (transitionMs > 0 && !fromTouch) {
                transition.start();
            } else {
                transition.invalidate();
            }
            redrawAll();
        }
        // A non-left press also counts when this output already shows the form.
        activity();
    }

    void redrawField()
    {
        if (active) {
            draw(*active, true);
        }
    }

    void scheduleMinute();
    Scene sceneFor(Screen& screen) const;
    void activate(Screen& screen, QPointF pos, bool fromTouch);
    void draw(Screen& screen, bool edit = false);
    void redrawAll();
    void submit();

    void finishLock()
    {
        using Reply = vela::lock::LockHandshake::Reply;
        switch (handshake.finish()) {
        case Reply::None: return;
        case Reply::Destroy: ext_session_lock_v1_destroy(lock); break;
        case Reply::UnlockAndDestroy: ext_session_lock_v1_unlock_and_destroy(lock); break;
        }
        lock = nullptr;
        // Flush before cleanup waits for any pending PAM check. Its roundtrip
        // also handles a full socket and verifies delivery before we exit.
        wl_display_flush(display);
        QGuiApplication::quit();
    }
    void createLockSurface(Screen& screen);
};

// Only animation frames use wl_surface.frame. An output that is asleep
// never paces the others, and an outstanding callback never gates input.
void frameDone(void* data, wl_callback* callback, uint32_t)
{
    auto* screen = static_cast<Screen*>(data);
    wl_callback_destroy(callback);
    screen->frame = nullptr;
    screen->session->draw(*screen);
}
const wl_callback_listener frameListener { frameDone };

Scene LockSession::sceneFor(Screen& screen) const
{
    Scene scene;
    scene.mode = modeFor(screen);
    scene.now = QDateTime::currentDateTime();
    scene.timeFormat = timeFormat;
    scene.dateFormat = dateFormat;
    scene.contrastCache = &screen.contrastCache;
    scene.mediaControls = mediaControls;
    scene.battery = battery.reading.text;
    scene.charging = battery.reading.charging;
    scene.capsDisplayOn = capsDisplayOn;
    if (capsShown.isValid()) {
        scene.capsDisplay = vela::lock::capsDisplayOpacity(capsShown.elapsed(), capsHoldMs, capsFadeMs);
    }
    if (scene.mode != Mode::Clock) {
        scene.displayName = displayName;
        scene.avatar = avatar;
        scene.passwordEmpty = password.empty();
        scene.passwordChars = vela::lock::passwordCharacters(password.view());
        scene.passwordSelected = password.selected();
        scene.message = message;
        scene.capsLock = physical.capsLock();
        scene.layout = vela::lock::layoutName(physical.state());
        scene.keyboardAvailable = true;
        if (panelVisible && scene.mode == Mode::Login) {
            scene.keyboardHeight = screen.height - OnScreenKeyboard::bounds(screen.logical()).top() + 4;
        }
        if (scene.mode == Mode::Login && transition.isValid() && transitionMs > 0) {
            const double t = std::min(1.0, double(transition.elapsed()) / transitionMs);
            scene.loginProgress = t * (2 - t);
        }
    }
    return scene;
}

void LockSession::draw(Screen& screen, bool edit)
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
    // Invalidate before acquiring: a busy pool can postpone a full update
    // until the next keystroke.
    if (!edit) {
        ++screen.revision;
    }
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

    const QSize size(w, h);
    if (!screen.art || screen.art->size != size || screen.art->scale != screen.scale120) {
        screen.art.reset();
        for (const auto& other : screens) {
            if (other->art && other->art->size == size && other->art->scale == screen.scale120) {
                screen.art = other->art;
                break;
            }
        }
        if (!screen.art) {
            screen.art = loader.request(wallpaper, size, screen.scale120);
        }
        edit = false;
    }
    const Scene scene = sceneFor(screen);
    const bool animate = scene.loginProgress < 1 || (scene.capsDisplay > 0 && !capsHold.isActive());
    // Each SHM slot keeps its own history. After a full scene change both
    // slots must be painted in full once, even when alternating rapidly.
    const bool steadyEdit = edit && scene.mode == Mode::Login && !animate && !panelVisible;
    const QRectF damage = steadyEdit && slot->sceneRevision == screen.revision
        ? vela::lock::loginDamage(screen.logical(), look, scene)
        : QRectF();
    QImage image(static_cast<uchar*>(slot->data), w, h, slot->stride, QImage::Format_RGB32);
    vela::lock::paint(
        image, screen.art->sharp, screen.art->blurred, screen.logical(), screen.scale120, look, scene, damage);
    if (scene.keyboardHeight > 0) {
        QPainter painter(&image);
        const double scale = double(screen.scale120) / 120;
        painter.scale(scale, scale);
        panel.draw(painter, OnScreenKeyboard::bounds(screen.logical()), physical.state(), look);
    }
    slot->sceneRevision = animate ? 0 : screen.revision;
    if (animate && !screen.frame) {
        screen.frame = wl_surface_frame(screen.surface);
        if (screen.frame) {
            wl_callback_add_listener(screen.frame, &frameListener, &screen);
        }
    }
    if (screen.viewport) {
        wp_viewport_set_destination(screen.viewport, screen.width, screen.height);
    }
    wl_surface_attach(screen.surface, slot->buffer, 0, 0);
    if (wl_surface_get_version(screen.surface) >= WL_SURFACE_DAMAGE_BUFFER_SINCE_VERSION) {
        const double scale = double(screen.scale120) / 120;
        const QRect pixels = damage.isEmpty()
            ? image.rect()
            : QTransform::fromScale(scale, scale).mapRect(damage).toAlignedRect().intersected(image.rect());
        wl_surface_damage_buffer(screen.surface, pixels.x(), pixels.y(), pixels.width(), pixels.height());
    } else {
        // wl_surface before version 4: damage in surface coordinates, all of it.
        wl_surface_damage(screen.surface, 0, 0, INT32_MAX, INT32_MAX);
    }
    wl_surface_commit(screen.surface);
}

void LockSession::scheduleMinute()
{
    if (std::ranges::any_of(screens, [this](const auto& screen) { return modeFor(*screen) == Mode::Clock; })) {
        minute.start(60000 - int(QDateTime::currentMSecsSinceEpoch() % 60000));
    } else {
        minute.stop();
    }
}

void LockSession::redrawAll()
{
    scheduleMinute();
    for (auto& screen : screens) {
        draw(*screen);
    }
}

// ----------------------------------------------------------------- PAM --

void LockSession::submit()
{
    compose.reset();
    if (!handshake.canAuthenticate() || mode != Mode::Login || password.empty()) {
        return;
    }
    mode = Mode::Checking;
    inactivity.stop();
    stopRepeat();
    panel.reset();
    transition.invalidate();
    message.clear();
    SecretBuffer secret = password.take();
    redrawAll();

    const bool started = authenticator.start(userName, std::move(secret), [this](AuthResult result) {
        QMetaObject::invokeMethod(
            app,
            [this, result] {
                if (!handshake.canAuthenticate()) {
                    return;
                }
                if (result == AuthResult::Accepted) {
                    finishLock();
                    return;
                }
                mode = Mode::Login;
                activity();
                message = result == AuthResult::Rejected
                    ? QCoreApplication::translate("Lock", "The password is incorrect. Try again.")
                    : QCoreApplication::translate("Lock", "Authentication is unavailable. Try again.");
                redrawAll();
            },
            Qt::QueuedConnection);
    });
    if (!started) {
        fprintf(stderr, "vela-lock: failed to start PAM authentication\n");
        mode = Mode::Login;
        activity();
        message = QCoreApplication::translate("Lock", "Authentication is unavailable. Try again.");
        redrawAll();
    }
}

// ------------------------------------------------------------- input --

xkb_keymap* readKeymap(xkb_context* context, uint32_t format, int fd, uint32_t size)
{
    struct stat info { };
    if (!context || format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || size == 0 || fstat(fd, &info) < 0
        || info.st_size < size) {
        return nullptr;
    }
    auto* map = static_cast<char*>(mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0));
    if (map == MAP_FAILED) {
        return nullptr;
    }
    const size_t length = map[size - 1] == '\0' ? size - 1 : size;
    xkb_keymap* fresh =
        xkb_keymap_new_from_buffer(context, map, length, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(map, size);
    return fresh;
}

void onKeymap(void* data, wl_keyboard*, uint32_t format, int fd, uint32_t size)
{
    auto* session = static_cast<LockSession*>(data);
    xkb_keymap* map = readKeymap(session->xkb, format, fd, size);
    close(fd);
    session->replaceKeymap(map);
    xkb_keymap_unref(map);
    session->redrawAll();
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
        session->touched = nullptr;
        session->stopRepeat();
    } else if (state == WL_KEYBOARD_KEY_STATE_RELEASED && session->repeat.release(key)) {
        session->stopRepeat();
    }
    auto* keys = session->physical.state();
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED || !keys || !session->acceptsInput()) {
        return;
    }
    session->activity();
    const xkb_keycode_t code = key + 8;
    const xkb_keysym_t sym = xkb_state_key_get_one_sym(keys, code);
    if (session->automaticPanel) {
        session->automaticPanel = session->panelVisible = false;
        session->panel.reset();
        session->redrawAll();
    }
    if (session->mode == Mode::Clock) {
        session->showLogin(session->focused ? session->focused : session->active);
        if (session->mode == Mode::Clock) {
            return;
        }
        if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter || sym == XKB_KEY_Escape || sym == XKB_KEY_space) {
            return; // only to make the password appear
        }
    }
    switch (sym) {
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter: session->submit(); return;
    case XKB_KEY_Escape: session->clock(); return;
    case XKB_KEY_BackSpace:
        if (!session->compose.cancel() && session->password.backspace()) {
            session->redrawField();
            if (!session->password.empty() && xkb_keymap_key_repeats(xkb_state_get_keymap(keys), code)) {
                session->startRepeat(key);
            }
        }
        return;
    default:
        break;
    }
    if (isModifierShortcut(keys, code)) {
        if (isSelectAll(keys, code)) {
            session->compose.reset();
            if (session->password.selectAll()) {
                session->redrawField();
            }
        }
        return;
    }
    if (session->compose.type(session->password, keys, code)) {
        session->message.clear();
        session->redrawField();
    }
}

void onModifiers(
    void* data, wl_keyboard*, uint32_t, uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group)
{
    auto* session = static_cast<LockSession*>(data);
    const auto changed = session->physical.modifiers(depressed, latched, locked, group);
    if (changed.layout) {
        session->compose.reset();
        session->panel.reset();
    }
    if (changed.showCaps && session->capsDisplayEnabled) {
        session->capsDisplayOn = session->physical.capsLock();
        session->capsShown.start();
        session->capsHold.start();
    }
    if (changed.caps || changed.layout) {
        session->touched = nullptr;
        session->redrawAll();
    }
}

void onEnter(void* data, wl_keyboard*, uint32_t, wl_surface* surface, wl_array*)
{
    auto* session = static_cast<LockSession*>(data);
    session->focused = session->find(surface);
}
void onLeave(void* data, wl_keyboard*, uint32_t, wl_surface*)
{
    // The release goes to whoever has the keyboard next.
    auto* session = static_cast<LockSession*>(data);
    session->stopRepeat();
    session->compose.reset();
    session->focused = nullptr;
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

// Hit tests use the same logical rectangles as the painter. The first
// press on a different output only moves the form, never submits it.
void LockSession::activate(Screen& screen, QPointF pos, bool fromTouch)
{
    if (!acceptsInput()) {
        return;
    }
    activity();
    stopRepeat();
    const QSizeF size = screen.logical();
    const Scene scene = sceneFor(screen);
    if (scene.mode == Mode::Clock) {
        const QRectF media = vela::lock::mediaRect(size, look, scene);
        if (!media.isEmpty() && media.contains(pos)) {
            vela::lock::mediaKey(std::min(2, int((pos.x() - media.left()) * 3 / media.width())));
        } else {
            showLogin(&screen, fromTouch);
        }
        return;
    }

    if (panelVisible
        && panel.activate(
            pos, OnScreenKeyboard::bounds(size), physical.state(),
            [this](xkb_state* state, xkb_keycode_t code) {
                if (compose.type(password, state, code)) {
                    message.clear();
                }
            },
            [this] {
                if (!compose.cancel()) {
                    password.backspace();
                }
            },
            [this] { submit(); }, [this] { compose.reset(); })) {
        if (mode == Mode::Login) {
            draw(screen);
        }
        return;
    }
    const bool tapField = fromTouch && !panelVisible && vela::lock::fieldRect(size, look, scene).contains(pos);
    if (tapField || vela::lock::keyboardButtonRect(size, look, scene).contains(pos)) {
        panelVisible = !panelVisible;
        automaticPanel = tapField;
        transition.invalidate();
        panel.reset();
        compose.reset();
        draw(screen);
    } else if (vela::lock::submitRect(size, look, scene).contains(pos)) {
        submit();
    }
}

QPointF position(wl_fixed_t x, wl_fixed_t y)
{
    return QPointF(wl_fixed_to_double(x), wl_fixed_to_double(y));
}

void onPointerEnter(void* data, wl_pointer* pointer, uint32_t serial, wl_surface* surface, wl_fixed_t x, wl_fixed_t y)
{
    auto* session = static_cast<LockSession*>(data);
    session->hovered = session->find(surface);
    session->cursor = position(x, y);
    // Wayland leaves the image undefined on every enter, including when
    // the lock surface maps under a stationary mouse.
    if (session->cursorManager && !session->cursorDevice) {
        session->cursorDevice = wp_cursor_shape_manager_v1_get_pointer(session->cursorManager, pointer);
    }
    if (session->cursorDevice) {
        wp_cursor_shape_device_v1_set_shape(session->cursorDevice, serial, WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
    }
}
void onPointerLeave(void* data, wl_pointer*, uint32_t, wl_surface*)
{
    static_cast<LockSession*>(data)->hovered = nullptr;
}
void onPointerMotion(void* data, wl_pointer*, uint32_t, wl_fixed_t x, wl_fixed_t y)
{
    auto* session = static_cast<LockSession*>(data);
    session->cursor = position(x, y);
    session->activity();
}
void onPointerButton(void* data, wl_pointer*, uint32_t, uint32_t, uint32_t button, uint32_t state)
{
    auto* session = static_cast<LockSession*>(data);
    if (state == WL_POINTER_BUTTON_STATE_PRESSED && session->hovered) {
        session->touched = nullptr;
        if (button == BTN_LEFT) {
            session->activate(*session->hovered, session->cursor, false);
        } else {
            session->showLogin(session->hovered);
        }
    }
}
void onPointerAxis(void*, wl_pointer*, uint32_t, uint32_t, wl_fixed_t) { }
const wl_pointer_listener pointerListener { onPointerEnter, onPointerLeave, onPointerMotion, onPointerButton, onPointerAxis };

// Only a completed tap activates a key. A drag, cancellation or output
// removal between down and up must not submit or type anything.
void touchDown(void* data, wl_touch*, uint32_t, uint32_t, wl_surface* surface, int32_t id, wl_fixed_t x, wl_fixed_t y)
{
    auto* session = static_cast<LockSession*>(data);
    session->activity();
    if (!session->touched && session->acceptsInput()) {
        session->touched = session->find(surface);
        session->touchId = id;
        session->touchOrigin = position(x, y);
    }
}
void touchUp(void* data, wl_touch*, uint32_t, uint32_t, int32_t id)
{
    auto* session = static_cast<LockSession*>(data);
    if (session->touched && session->touchId == id) {
        Screen* screen = session->touched;
        session->touched = nullptr;
        session->activate(*screen, session->touchOrigin, true);
    }
}
void touchMotion(void* data, wl_touch*, uint32_t, int32_t id, wl_fixed_t x, wl_fixed_t y)
{
    auto* session = static_cast<LockSession*>(data);
    if (id == session->touchId && (session->touchOrigin - position(x, y)).manhattanLength() > 12) {
        session->touched = nullptr;
    }
}
void touchFrame(void*, wl_touch*)
{
}
void touchCancel(void* data, wl_touch*)
{
    static_cast<LockSession*>(data)->touched = nullptr;
}
const wl_touch_listener touchListener { touchDown, touchUp, touchMotion, touchFrame, touchCancel };

void onSeatCapabilities(void* data, wl_seat*, uint32_t capabilities)
{
    auto* session = static_cast<LockSession*>(data);
    if ((capabilities & WL_SEAT_CAPABILITY_KEYBOARD) && !session->keyboard) {
        session->keyboard = wl_seat_get_keyboard(session->seat);
        wl_keyboard_add_listener(session->keyboard, &keyboardListener, session);
    } else if (!(capabilities & WL_SEAT_CAPABILITY_KEYBOARD) && session->keyboard) {
        session->releaseKeyboard();
        session->redrawAll();
    }
    if ((capabilities & WL_SEAT_CAPABILITY_TOUCH) && !session->touch) {
        session->touch = wl_seat_get_touch(session->seat);
        wl_touch_add_listener(session->touch, &touchListener, session);
    } else if (!(capabilities & WL_SEAT_CAPABILITY_TOUCH)) {
        session->releaseTouch();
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
    if (screen->session->touched == screen) {
        screen->session->touched = nullptr;
    }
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
    static_cast<LockSession*>(data)->handshake.confirm();
}
void onFinished(void* data, ext_session_lock_v1*)
{
    auto* session = static_cast<LockSession*>(data);
    if (!session->lock) {
        return;
    }
    if (session->handshake.canAuthenticate()) {
        fprintf(stderr, "vela-lock: the compositor ended the lock\n");
    } else {
        fprintf(stderr, "vela-lock: the compositor refused the lock\n");
    }
    session->finishLock();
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
    } else if (!strcmp(interface, wp_cursor_shape_manager_v1_interface.name) && !session->cursorManager) {
        session->cursorManager = static_cast<wp_cursor_shape_manager_v1*>(
            wl_registry_bind(registry, name, &wp_cursor_shape_manager_v1_interface, 1));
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
        if (!session->active) {
            session->active = raw;
        }
        session->scheduleMinute();
    }
}

void onGlobalRemove(void* data, wl_registry*, uint32_t name)
{
    auto* session = static_cast<LockSession*>(data);
    for (auto it = session->screens.begin(); it != session->screens.end(); ++it) {
        if ((*it)->name == name) {
            Screen* gone = it->get();
            const bool move = gone == session->active;
            if (gone == session->hovered) {
                session->hovered = nullptr;
            }
            if (gone == session->focused) {
                session->focused = nullptr;
            }
            // Moving the form can put a different control under a held finger.
            if (move || gone == session->touched) {
                session->touched = nullptr;
            }
            session->screens.erase(it);
            if (move) {
                session->active = session->focused ? session->focused
                    : session->screens.empty()     ? nullptr
                                                   : session->screens.front().get();
                session->stopRepeat();
                session->compose.reset();
                session->panel.reset();
                session->redrawAll();
            } else {
                session->scheduleMinute();
            }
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

    // The session lock owns its Wayland connection. No Qt windows.
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    vela::language::install(QStringLiteral("vela-lock")); // draws every frame: nothing to retranslate

    LockSession session;
    if (qEnvironmentVariableIsSet("VELA_LOCK_RECOVERY")) {
        session.mode = Mode::Recovery;
    }
    session.app = &app;
    const QSettings settings(QStringLiteral("Vela"), QStringLiteral("vela-shell"));
    session.timeFormat = vela::clock::timeFormat(vela::clock::hour24(settings));
    session.wallpaper = vela::lock::wallpaperPath(settings);
    session.mediaControls = vela::lock::mediaControlsEnabled(settings);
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

    session.loader.changed = [&session](const vela::lock::Artwork& art) {
        for (auto& screen : session.screens) {
            if (screen->art.get() == &art && (art.blurred.isNull() || session.modeFor(*screen) != Mode::Clock)) {
                session.draw(*screen);
            }
        }
    };
    session.loader.avatarReady = [&session](const QImage& image) {
        session.avatar = image;
        for (auto& screen : session.screens) {
            if (session.modeFor(*screen) != Mode::Clock) {
                session.draw(*screen);
            }
        }
    };

    const auto conf = vela::conf::read(vela::language::configPath());
    session.capsDisplayEnabled = vela::conf::flag(conf, QStringLiteral("caps-lock-osd"), true);
    const auto motion = vela::conf::motion(conf);
    session.transitionMs = motion.effects ? qRound(200 * motion.duration) : 0;
    session.capsHoldMs = qRound(1500 * (motion.effects ? motion.duration : 1.0));
    session.capsFadeMs = session.transitionMs;
    for (QTimer* timer : { &session.minute, &session.inactivity, &session.capsHold }) {
        timer->setSingleShot(true);
        timer->setTimerType(Qt::PreciseTimer);
    }
    session.inactivity.setInterval(30000);
    session.capsHold.setInterval(int(session.capsHoldMs));
    QObject::connect(&session.inactivity, &QTimer::timeout, &app, [&session] {
        if (session.mode == Mode::Login) {
            session.clock();
        }
    });
    QObject::connect(&session.capsHold, &QTimer::timeout, &app, [&session] { session.redrawAll(); });
    QObject::connect(&session.minute, &QTimer::timeout, &app, [&session] {
        for (auto& screen : session.screens) {
            if (session.modeFor(*screen) == Mode::Clock) {
                session.draw(*screen);
            }
        }
        session.scheduleMinute();
    });

    session.display = wl_display_connect(nullptr);
    if (!session.display) {
        fprintf(stderr, "vela-lock: no Wayland compositor\n");
        return 1;
    }
    session.xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    session.registry = wl_display_get_registry(session.display);
    wl_registry_add_listener(session.registry, &registryListener, &session);
    if (wl_display_roundtrip(session.display) < 0) {
        return 1;
    }
    if (!session.compositor || !session.shm || !session.lockManager) {
        fprintf(stderr, "vela-lock: the compositor doesn't offer ext-session-lock-v1\n");
        return 1;
    }
    // The compositor has checked this connection: dumps can now be disabled
    // entirely (lock/coredump.h). No password exists yet.
    if (!vela::lock::makeUndumpable()) {
        return 1;
    }

    session.compose.init(session.xkb);
    session.panel.init(session.xkb, conf);
    session.loader.loadAvatar(QString::fromLocal8Bit(session.userName.c_str()));
    session.lock = ext_session_lock_manager_v1_lock(session.lockManager);
    ext_session_lock_v1_add_listener(session.lock, &lockListener, &session);
    for (auto& screen : session.screens) {
        session.createLockSurface(*screen);
    }
    if (wl_display_roundtrip(session.display) < 0) {
        return 1;
    }
    // `finished` usually comes right away (another locker holds the lock):
    // QGuiApplication::exit() does nothing before the loop runs, so leave here.
    if (session.handshake.answered()) {
        return session.cleanup() ? 0 : 1;
    }

    // Wayland events inside Qt's loop.
    QSocketNotifier notifier(wl_display_get_fd(session.display), QSocketNotifier::Read);
    QObject::connect(&notifier, &QSocketNotifier::activated, &app, [&session] {
        if (wl_display_dispatch(session.display) < 0) {
            QGuiApplication::exit(1);
        }
    });
    // If the compositor fell behind, retry as soon as the socket drains.
    // No periodic timer wakes an otherwise idle locker.
    QSocketNotifier writable(wl_display_get_fd(session.display), QSocketNotifier::Write);
    writable.setEnabled(false);
    const auto flush = [&session, &writable] {
        const int result = wl_display_flush(session.display);
        if (result < 0 && errno != EAGAIN) {
            QGuiApplication::exit(1);
            return;
        }
        writable.setEnabled(result < 0);
    };
    QObject::connect(&writable, &QSocketNotifier::activated, &app, flush);
    QObject::connect(
        QAbstractEventDispatcher::instance(), &QAbstractEventDispatcher::aboutToBlock, &app, [&session, flush] {
            if (wl_display_dispatch_pending(session.display) < 0) {
                QGuiApplication::exit(1);
                return;
            }
            flush();
        });

    // The rate the user chose: a coarse timer is up to 5% off.
    session.repeatTimer.setTimerType(Qt::PreciseTimer);
    QObject::connect(&session.repeatTimer, &QTimer::timeout, &app, [&session] { session.repeatBackspace(); });

    QObject::connect(&session.battery, &vela::lock::BatteryMonitor::changed, &app, [&session] { session.redrawAll(); });
    QObject::connect(&session.battery, &vela::lock::BatteryMonitor::sleepChanged, &app, [&session](bool starting) {
        // Qt's relative timers pause in suspend. Discard any partial input
        // and realign the wall clock on resume without cancelling a check.
        if (session.mode == Mode::Login) {
            session.clock();
        } else if (!starting) {
            session.redrawAll();
        }
    });
    session.battery.start(QDBusConnection::systemBus());

    const int result = app.exec();
    writable.setEnabled(false);
    notifier.setEnabled(false);
    const bool succeeded = session.cleanup();
    return succeeded && result == 0 ? 0 : 1;
}
