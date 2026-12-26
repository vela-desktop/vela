// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// A touchscreen's sequences and the pen as a mouse (touch_sequence.c,
// docs/touch.md §5.3–§5.6), with a recorder in place of wlroots: what
// reaches the pointer, wl_touch and the timers, and in which order.

extern "C" {
#include "touch_sequence.h"
}

#include <climits>
#include <cstdint>
#include <gtest/gtest.h>
#include <initializer_list>
#include <linux/input-event-codes.h>
#include <string>
#include <vector>

namespace {

// What touch.c would do, written down.
struct World {
    vela_touch_core core {};
    vela_touch_sequence screen {}; // a touchscreen
    vela_touch_sequence other {}; // a second one
    vela_touch_pen pen {};
    std::vector<std::string> log;

    // What route_at() answers, and the rest of the world's state.
    enum vela_touch_route route = VELA_TOUCH_ROUTE_EMULATED; // the function vela_touch_route() hides the tag
    bool constrained = false;
    bool shell = false;
    bool allowSwipe = true;
    enum vela_touch_edge edge = VELA_EDGE_COUNT;
    std::vector<uint32_t> times;
    std::vector<uint32_t> releasedSerials;
    bool sameTarget = true;
    bool locked = false;
    bool timers = true; // arm_release() succeeds
    int schedules = 0;

    World()
    {
        const vela_touch_ops ops = {
            .data = this,
            .route_at =
                [](void *data, vela_touch_sequence *, double lx, double ly) {
                    auto *w = static_cast<World *>(data);
                    w->record("route " + xy(lx, ly));
                    return vela_touch_pick { w->route, w->constrained, w->shell };
                },
            .same_target = [](void *data, const vela_touch_sequence *, double, double,
                               bool) { return static_cast<World *>(data)->sameTarget; },
            .locked = [](void *data) { return static_cast<World *>(data)->locked; },
            .seat_id_live =
                [](void *data, int32_t seat_id) {
                    auto *w = static_cast<World *>(data);
                    for (vela_touch_sequence *s : { &w->screen, &w->other }) {
                        for (const auto &f : s->fingers) {
                            if (f.down && f.seat_id == seat_id) {
                                return true;
                            }
                        }
                    }
                    return false;
                },
            .hide_cursor = [](void *data) { static_cast<World *>(data)->record("hide"); },
            .show_cursor = [](void *data) { static_cast<World *>(data)->record("show"); },
            .native_down =
                [](void *data, vela_touch_finger *finger, uint32_t t) {
                    if (static_cast<World *>(data)->shell) {
                        finger->tap_serial = t;
                    }
                    static_cast<World *>(data)->times.push_back(t);
                    static_cast<World *>(data)->record("native-down " + std::to_string(finger->seat_id));
                },
            .native_motion =
                [](void *data, vela_touch_finger *finger, uint32_t t) {
                    static_cast<World *>(data)->times.push_back(t);
                    static_cast<World *>(data)->record("native-motion " + std::to_string(finger->seat_id));
                },
            .native_up =
                [](void *data, vela_touch_finger *finger, uint32_t t) {
                    static_cast<World *>(data)->releasedSerials.push_back(finger->tap_serial);
                    static_cast<World *>(data)->times.push_back(t);
                    static_cast<World *>(data)->record("native-up " + std::to_string(finger->seat_id));
                },
            // One client owns every native finger here: its cancel ends them
            // all, as wl_touch.cancel does.
            .native_cancel =
                [](void *data, vela_touch_finger *finger) {
                    auto *w = static_cast<World *>(data);
                    w->record("native-cancel " + std::to_string(finger->seat_id));
                    for (vela_touch_sequence *s : { &w->screen, &w->other }) {
                        for (auto &f : s->fingers) {
                            if (f.down && f.native) {
                                f.ignored = true;
                            }
                        }
                    }
                },
            .native_frame = [](void *data) { static_cast<World *>(data)->record("frame"); },
            .edge_at = [](void *data, vela_touch_sequence *, double,
                           double) { return static_cast<World *>(data)->edge; },
            .edge_swipe = [](void *data, vela_touch_sequence *) { static_cast<World *>(data)->record("edge"); },
            .allow_swipe = [](void *data,
                               const vela_touch_sequence *) { return static_cast<World *>(data)->allowSwipe; },
            .swipe =
                [](void *data, vela_touch_sequence *s, vela_touch_swipe_phase phase) {
                    static_cast<World *>(data)->record(phase == VELA_TOUCH_SWIPE_CANCEL ? "swipe-cancel"
                            : phase == VELA_TOUCH_SWIPE_FINISH                          ? "swipe-finish"
                                                               : "swipe " + xy(s->swipe.dx, s->swipe.dy));
                },
            .pointer_motion =
                [](void *data, vela_pointer_source source, double lx, double ly, uint32_t) {
                    static_cast<World *>(data)->record(std::string("motion ") + name(source) + " " + xy(lx, ly));
                },
            .pointer_button =
                [](void *data, vela_pointer_source source, uint32_t button, bool pressed, uint32_t) {
                    static_cast<World *>(data)->record(std::string("button ") + name(source) + " " + button_name(button)
                        + (pressed ? " down" : " up"));
                },
            .abandon_press = [](void *data, uint32_t) { static_cast<World *>(data)->record("abandon"); },
            .scroll =
                [](void *data, double dx, double dy, uint32_t, bool stop) {
                    static_cast<World *>(data)->record(stop ? std::string("scroll-stop") : "scroll " + xy(dx, dy));
                },
            .arm_release =
                [](void *data, uint32_t delay_ms) {
                    auto *w = static_cast<World *>(data);
                    w->record("arm " + std::to_string(delay_ms));
                    return w->timers;
                },
            .disarm_release = [](void *data) { static_cast<World *>(data)->record("disarm"); },
            .schedule = [](void *data, vela_touch_sequence *) { ++static_cast<World *>(data)->schedules; },
        };
        vela_touch_core_init(&core, &ops);
    }

    static std::string xy(double x, double y) { return std::to_string((int)x) + "," + std::to_string((int)y); }
    static const char *name(vela_pointer_source source)
    {
        switch (source) {
        case VELA_POINTER_SOURCE_MOUSE: return "mouse";
        case VELA_POINTER_SOURCE_FINGER: return "finger";
        case VELA_POINTER_SOURCE_PEN: return "pen";
        }
        return "?";
    }
    static std::string button_name(uint32_t button)
    {
        switch (button) {
        case BTN_LEFT: return "left";
        case BTN_RIGHT: return "right";
        case BTN_MIDDLE: return "middle";
        default: return std::to_string(button);
        }
    }

    void record(const std::string &line) { log.push_back(line); }

    // The log without the bookkeeping (routing, disarming), then cleared.
    std::vector<std::string> take()
    {
        std::vector<std::string> out;
        for (const auto &line : log) {
            if (line.rfind("route ", 0) != 0 && line != "disarm") {
                out.push_back(line);
            }
        }
        log.clear();
        return out;
    }

    void down(int32_t id, double x, double y, uint32_t t, vela_touch_sequence *s = nullptr)
    {
        vela_touch_sequence_down(&core, s ? s : &screen, id, x, y, t);
    }
    void move(int32_t id, double x, double y, uint32_t t, vela_touch_sequence *s = nullptr)
    {
        vela_touch_sequence_motion(&core, s ? s : &screen, id, x, y, t);
    }
    void up(int32_t id, uint32_t t, vela_touch_sequence *s = nullptr)
    {
        vela_touch_sequence_up(&core, s ? s : &screen, id, t);
    }
    void cancel(int32_t id, uint32_t t, vela_touch_sequence *s = nullptr)
    {
        vela_touch_sequence_cancel(&core, s ? s : &screen, id, t);
    }
    void tick(uint32_t t, vela_touch_sequence *s = nullptr) { vela_touch_sequence_tick(&core, s ? s : &screen, t); }
};

using Log = std::vector<std::string>;

// --------------------------------------------------------------- gestures --

TEST(TouchSequence, OnlyActiveDisplayedEdgesWait)
{
    World w;
    auto edge = [&](int x, int y, bool fullscreen = false) {
        return vela_touch_edge_at(&w.core.settings, x, y, 800, 600, fullscreen);
    };
    EXPECT_EQ(edge(2, 300), VELA_EDGE_LEFT);
    EXPECT_EQ(edge(799, 300), VELA_EDGE_RIGHT);
    EXPECT_EQ(edge(400, 599), VELA_EDGE_BOTTOM);
    EXPECT_EQ(edge(400, 1), VELA_EDGE_COUNT);
    EXPECT_EQ(edge(6, 599), VELA_EDGE_BOTTOM);
    EXPECT_EQ(edge(2, 590), VELA_EDGE_LEFT);
    EXPECT_EQ(edge(400, 300), VELA_EDGE_COUNT);
    EXPECT_EQ(edge(800, 599), VELA_EDGE_COUNT);
    w.core.settings.edges[VELA_EDGE_LEFT] = VELA_EDGE_KEYBOARD;
    w.core.settings.edges[VELA_EDGE_BOTTOM] = VELA_EDGE_OFF;
    EXPECT_EQ(edge(1, 599), VELA_EDGE_COUNT);
    EXPECT_EQ(edge(799, 300, true), VELA_EDGE_RIGHT);
    w.core.settings.fullscreen = VELA_FULLSCREEN_OFF;
    EXPECT_EQ(edge(799, 300, true), VELA_EDGE_COUNT);
    EXPECT_EQ(edge(799, 300), VELA_EDGE_RIGHT);
}

TEST(TouchSequence, InwardSwipeNeverReachesTheApp)
{
    for (auto route : { VELA_TOUCH_ROUTE_NATIVE, VELA_TOUCH_ROUTE_EMULATED }) {
        World w;
        w.edge = VELA_EDGE_RIGHT;
        w.route = route;
        w.down(1, 799, 100, 1000);
        uint32_t when = 0;
        ASSERT_TRUE(vela_touch_sequence_deadline(&w.screen, &when));
        EXPECT_EQ(when, 1200u);
        w.move(1, 780, 103, 1050);
        EXPECT_EQ(w.take(), (Log { "hide" }));
        w.move(1, 750, 105, 1100);
        w.move(1, 700, 110, 1150);
        w.tick(1201);
        w.up(1, 1210);
        EXPECT_EQ(w.take(), (Log { "edge" }));
        EXPECT_FALSE(vela_touch_sequence_deadline(&w.screen, &when));
        EXPECT_FALSE(w.screen.active);
        EXPECT_FALSE(w.core.release_pending);
    }
}

TEST(TouchSequence, NativeReplayKeepsOriginalTimesAndFramesAcrossWrap)
{
    World w;
    w.edge = VELA_EDGE_BOTTOM;
    w.route = VELA_TOUCH_ROUTE_NATIVE;
    w.down(1, 100, 599, UINT32_MAX - 30);
    w.move(1, 103, 593, UINT32_MAX - 10);
    w.move(1, 109, 590, 12);
    EXPECT_TRUE(w.times.empty());
    w.move(1, 139, 589, 27); // along the edge
    w.up(1, 91);
    EXPECT_EQ(w.take(),
        (Log { "hide", "native-down 0", "frame", "native-motion 0", "frame", "native-motion 0", "frame",
            "native-motion 0", "native-up 0" }));
    EXPECT_EQ(w.times, (std::vector<uint32_t> { UINT32_MAX - 30, UINT32_MAX - 10, 12, 27, 91 }));
}

TEST(TouchSequence, EdgeTapKeepsTheGapEvenForAGame)
{
    for (bool game : { true, false }) {
        World w;
        w.edge = VELA_EDGE_LEFT;
        w.constrained = game;
        w.core.settings.hold = game;
        w.down(1, 2, 100, 1000);
        w.move(1, 5, 102, 1020);
        w.up(1, 1110);
        EXPECT_EQ(w.take(), (Log { "hide", "motion finger 2,100", "button finger left down", "arm 16" }));
        vela_touch_core_flush_release(&w.core, 1126);
        EXPECT_EQ(w.take(), (Log { "button finger left up" }));
    }
}

TEST(TouchSequence, EdgeWaitCountsTowardsTheHold)
{
    World w;
    w.edge = VELA_EDGE_TOP;
    w.down(1, 100, 1, 1000);
    w.tick(1199);
    EXPECT_EQ(w.take(), (Log { "hide" }));
    w.tick(1200);
    EXPECT_EQ(w.take(), (Log { "motion finger 100,1" }));
    uint32_t when = 0;
    ASSERT_TRUE(vela_touch_sequence_deadline(&w.screen, &when));
    EXPECT_EQ(when, 1500u);
    w.tick(1500);
    w.up(1, 1510);
    EXPECT_EQ(w.take(), (Log { "motion finger 100,1", "button finger right down", "arm 16" }));
}

TEST(TouchSequence, SecondFingerAndAFullQueueForceReplay)
{
    World w;
    w.edge = VELA_EDGE_LEFT;
    w.route = VELA_TOUCH_ROUTE_NATIVE;
    w.down(1, 2, 100, 1000);
    w.down(2, 82, 100, 1010);
    EXPECT_EQ(w.take(), (Log { "hide", "native-down 0", "frame", "native-down 1" }));
    w.up(1, 1030);
    w.up(2, 1050);
    w.times.clear();
    w.down(3, 5, 100, 2000);
    for (int i = 1; i < VELA_EDGE_SAMPLES; ++i) {
        w.move(3, 5, 100, 2000 + i);
    }
    EXPECT_TRUE(w.times.empty());
    w.move(3, 60, 100, 2100);
    ASSERT_EQ(w.times.size(), VELA_EDGE_SAMPLES + 1);
    EXPECT_EQ(w.times.front(), 2000u);
    EXPECT_EQ(w.times.back(), 2100u);
}

TEST(TouchSequence, NoReplayOnCancelLockRemapOrTargetChange)
{
    for (int why = 0; why < 4; ++why) {
        World w;
        w.edge = VELA_EDGE_LEFT;
        w.route = VELA_TOUCH_ROUTE_NATIVE;
        w.down(1, 2, 100, 1000);
        switch (why) {
        case 0: w.cancel(1, 1010); break;
        case 1: w.locked = true; break;
        case 2: vela_touch_sequence_take_back(&w.core, &w.screen, 1010); break;
        case 3: w.sameTarget = false; break;
        }
        w.tick(1200);
        w.move(1, 100, 100, 1220);
        w.up(1, 1240);
        EXPECT_EQ(w.take(), (Log { "hide" }));
        EXPECT_FALSE(w.screen.active);
    }
}

TEST(TouchSequence, ThreeFingersOnTheShellAreCancelledOnlyWhenTheyMoveTogether)
{
    World w;
    w.route = VELA_TOUCH_ROUTE_NATIVE;
    w.shell = true;
    for (int i = 1; i <= 3; ++i) {
        w.down(i, i * 50, 300, 1000 + i);
    }
    w.take();
    w.move(1, 50, 150, 1030);
    w.move(2, 100, 150, 1040);
    EXPECT_EQ(w.take(), (Log { "native-motion 0", "native-motion 1" }));
    w.move(3, 150, 150, 1050);
    EXPECT_EQ(w.take(), (Log { "native-cancel 0", "swipe 0,-150" }));
    EXPECT_EQ(w.screen.swipe.action, VELA_SWIPE_APP);
    EXPECT_EQ(w.core.swipe_sequence, &w.screen);
    w.up(1, 1080);
    w.move(2, 120, 300, 1090);
    w.up(2, 1100);
    w.up(3, 1110);
    EXPECT_EQ(w.take(), (Log { "swipe-finish" }));
    EXPECT_EQ(w.core.swipe_sequence, nullptr);
}

TEST(TouchSequence, AFourthFingerBeforeRecognitionResetsTheOrigin)
{
    World w;
    w.down(1, 100, 100, 1000);
    w.down(2, 120, 100, 1005);
    w.down(3, 140, 100, 1010);
    w.move(1, 120, 100, 1015);
    w.down(4, 160, 100, 1020);
    w.take();
    w.move(1, 240, 100, 1030);
    for (int i = 2; i <= 4; ++i) {
        w.move(i, 200 + 20 * i, 100, 1030 + i);
    }
    EXPECT_EQ(w.screen.swipe.action, VELA_SWIPE_DESKTOP);
    EXPECT_EQ(w.take(), (Log { "swipe 120,0" }));
    w.cancel(2, 1050);
    w.up(3, 1060);
    w.up(1, 1070);
    w.up(4, 1080);
    EXPECT_EQ(w.take(), (Log { "swipe-cancel" }));
    EXPECT_EQ(w.core.swipe_sequence, nullptr);
}

TEST(TouchSequence, OneNativeAppOrConstraintVetoesTheEntireGesture)
{
    for (int veto = 1; veto <= 3; ++veto) {
        for (bool constrained : { false, true }) {
            World w;
            w.route = VELA_TOUCH_ROUTE_NATIVE;
            for (int i = 1; i <= 3; ++i) {
                w.shell = constrained || i != veto;
                w.constrained = constrained && i == veto;
                w.down(i, 50 * i, 300, 1000 + i);
            }
            w.take();
            for (int i = 1; i <= 3; ++i) {
                w.move(i, 50 * i, 100, 1050 + i);
            }
            EXPECT_EQ(w.take(), (Log { "native-motion 0", "native-motion 1", "native-motion 2" }));
            EXPECT_EQ(w.core.swipe_sequence, nullptr);
        }
    }
}

TEST(TouchSequence, AnEmulatedPairCannotStealAScrollOrANativeContact)
{
    for (bool scrolling : { false, true }) {
        World w;
        w.down(1, 100, 300, 1000);
        w.down(2, 120, 300, 1010);
        if (scrolling) {
            w.move(1, 100, 240, 1020);
        } else {
            w.route = VELA_TOUCH_ROUTE_NATIVE;
        }
        w.down(3, 140, 300, 1030);
        w.take();
        w.move(1, 100, 100, 1060);
        w.move(2, 120, 100, 1070);
        w.move(3, 140, 100, 1080);
        EXPECT_EQ(w.core.swipe_sequence, nullptr);
        EXPECT_EQ(w.core.scroll_sequence, &w.screen);
    }
}

TEST(TouchSequence, AFailedSwipeDoesNotTurnIntoATwoFingerTap)
{
    World w;
    for (int i = 1; i <= 3; ++i) {
        w.down(i, 100 * i, 300, 1000 + i);
    }
    w.take();
    w.move(1, 100, 100, 1050);
    for (int i = 1; i <= 3; ++i) {
        w.up(i, 1080 + i);
    }
    EXPECT_EQ(w.take(), Log {});
}

TEST(TouchSequence, TheThirdFingerDoesNotResetTapTolerance)
{
    World w;
    w.down(1, 100, 100, 1000);
    w.down(2, 200, 100, 1010);
    w.move(1, 107, 100, 1020);
    w.down(3, 300, 100, 1030);
    w.move(1, 114, 100, 1040);
    w.take();
    for (int i = 1; i <= 3; ++i) {
        w.up(i, 1050 + i);
    }
    EXPECT_EQ(w.take(), Log {});
}

TEST(TouchSequence, ReplayingADownCannotHideTheCursorAgainAfterPenHover)
{
    World w;
    w.edge = VELA_EDGE_LEFT;
    w.route = VELA_TOUCH_ROUTE_NATIVE;
    w.down(1, 1, 100, 1000);
    vela_touch_pen_move(&w.core, &w.pen, 300, 300, 1100);
    w.take();
    w.tick(1200);
    EXPECT_EQ(w.take(), (Log { "native-down 0", "frame" }));
}

TEST(TouchSequence, InhibitionAndLockDuringRecognition)
{
    for (bool before : { false, true }) {
        World w;
        w.route = VELA_TOUCH_ROUTE_NATIVE;
        w.shell = true;
        w.allowSwipe = !before;
        for (int i = 1; i <= 3; ++i) {
            w.down(i, 100 * i, 300, 1000 + i);
        }
        w.take();
        for (int i = 1; i <= 3; ++i) {
            w.move(i, 100 * i, 100, 1050 + i);
        }
        if (before) {
            EXPECT_EQ(w.take(), (Log { "native-motion 0", "native-motion 1", "native-motion 2" }));
        } else {
            ASSERT_EQ(w.core.swipe_sequence, &w.screen);
            w.take();
            w.locked = true;
            vela_touch_sequence_take_back(&w.core, &w.screen, 1080);
            w.locked = false;
            w.up(1, 1090);
            EXPECT_EQ(w.take(), (Log { "swipe-cancel" }));
        }
        EXPECT_EQ(w.core.swipe_sequence, nullptr);
    }
}

// ------------------------------------------------------------------- taps --

TEST(TouchSequence, TapIsAClickAtTouchUpReleasedAfterTheGap)
{
    World w;
    w.down(1, 100, 100, 1000);
    EXPECT_EQ(w.take(), (Log { "hide", "motion finger 100,100" }));
    EXPECT_TRUE(vela_touch_sequence_ring_wanted(&w.screen, false));
    w.up(1, 1100);
    EXPECT_EQ(w.take(), (Log { "motion finger 100,100", "button finger left down", "arm 16" }));
    EXPECT_TRUE(w.core.release_pending);
    EXPECT_EQ(w.core.pointer_sequence, &w.screen);
    EXPECT_FALSE(w.screen.active);

    vela_touch_core_flush_release(&w.core, 1116);
    EXPECT_EQ(w.take(), (Log { "button finger left up" }));
    EXPECT_EQ(w.core.owner.count, 0);
    EXPECT_EQ(w.core.pointer_sequence, nullptr);
    vela_touch_core_flush_release(&w.core, 1200); // nothing left
    EXPECT_EQ(w.take(), Log {});
}

TEST(TouchSequence, ADelayedPressNeverChangesTarget)
{
    for (bool drag : { false, true }) {
        World w;
        w.down(1, 100, 100, 1000);
        w.take();
        w.sameTarget = false;
        if (drag) {
            w.move(1, 150, 100, 1120);
            w.sameTarget = true; // no retry on the next motion
            w.move(1, 160, 100, 1140);
        }
        w.up(1, 1200);
        EXPECT_EQ(w.take(), Log {});
        EXPECT_EQ(w.core.owner.count, 0);
        EXPECT_FALSE(w.core.release_pending);
    }
}

TEST(TouchSequence, AWaitingPairCannotScrollTheNextTarget)
{
    World w;
    w.down(1, 100, 100, 1000);
    w.down(2, 150, 100, 1010);
    w.take();
    w.sameTarget = false;
    w.move(1, 100, 140, 1100);
    w.sameTarget = true;
    w.move(2, 150, 140, 1110);
    w.up(1, 1200);
    w.up(2, 1210);
    EXPECT_EQ(w.take(), Log {});
    EXPECT_EQ(w.core.scroll_sequence, nullptr);
}

TEST(TouchSequence, TapWithoutATimerIsReleasedAtOnce)
{
    World w;
    w.timers = false;
    w.down(1, 100, 100, 1000);
    w.take();
    w.up(1, 1100);
    EXPECT_EQ(
        w.take(), (Log { "motion finger 100,100", "button finger left down", "arm 16", "button finger left up" }));
    EXPECT_FALSE(w.core.release_pending);
}

TEST(TouchSequence, NextTouchFlushesAWaitingRelease)
{
    World w;
    w.down(1, 100, 100, 1000);
    w.up(1, 1050);
    w.take();
    w.down(2, 300, 300, 1060); // before the gap is over
    EXPECT_EQ(w.take(), (Log { "button finger left up", "hide", "motion finger 300,300" }));
}

// ---------------------------------------------------------- press and hold --

TEST(TouchSequence, HoldIsARightClickWhereTheFingerLifts)
{
    World w;
    w.down(1, 100, 100, 1000);
    w.take();
    uint32_t when = 0;
    ASSERT_TRUE(vela_touch_sequence_deadline(&w.screen, &when));
    EXPECT_EQ(when, 1500u);
    w.tick(1499);
    w.tick(1500);
    EXPECT_EQ(w.take(), Log {}); // the ring is complete; the app has seen nothing
    EXPECT_EQ(w.screen.press.state, VELA_TOUCH_PRESS_HELD);
    EXPECT_TRUE(vela_touch_sequence_ring_wanted(&w.screen, false));
    EXPECT_FALSE(vela_touch_sequence_ring_wanted(&w.screen, true)); // never on the lock
    w.move(1, 130, 100, 1550); // moving after the hold changes nothing
    EXPECT_EQ(w.take(), Log {});
    w.up(1, 1600);
    EXPECT_EQ(w.take(), (Log { "motion finger 130,100", "button finger right down", "arm 16" }));
}

TEST(TouchSequence, MovingPastTheToleranceDragsFromTheFirstPoint)
{
    World w;
    w.down(1, 100, 100, 1000);
    w.take();
    w.move(1, 105, 100, 1010); // within the tolerance
    EXPECT_EQ(w.take(), Log {});
    w.move(1, 120, 100, 1020);
    EXPECT_EQ(w.take(), (Log { "motion finger 100,100", "button finger left down", "motion finger 120,100" }));
    EXPECT_FALSE(vela_touch_sequence_ring_wanted(&w.screen, false));
    w.move(1, 140, 110, 1030);
    EXPECT_EQ(w.take(), (Log { "motion finger 140,110" }));
    w.up(1, 1040);
    EXPECT_EQ(w.take(), (Log { "button finger left up" }));
    EXPECT_EQ(w.core.pointer_sequence, nullptr);
}

TEST(TouchSequence, MotionAndLiftRespectTheDeadlineBeforeTheTimerRuns)
{
    for (bool move : { false, true }) {
        World w;
        w.down(1, 100, 100, 1000);
        w.take();
        if (move) {
            w.move(1, 125, 100, 1500);
        }
        w.up(1, 1510);
        w.tick(1520);
        EXPECT_EQ(w.take(),
            (Log { move ? "motion finger 125,100" : "motion finger 100,100", "button finger right down", "arm 16" }));
    }

    World w;
    w.core.settings.hold = false;
    w.down(1, 100, 100, 1000);
    w.take();
    w.up(1, 1040);
    w.tick(1050);
    EXPECT_EQ(w.take(), (Log { "motion finger 100,100", "button finger left down", "button finger left up" }));
    EXPECT_FALSE(w.core.release_pending);
}

TEST(TouchSequence, WithoutHoldThePressComesAfterTheWait)
{
    World w;
    w.core.settings.hold = false;
    w.down(1, 100, 100, 1000);
    w.take();
    EXPECT_FALSE(vela_touch_sequence_ring_wanted(&w.screen, false));
    uint32_t when = 0;
    ASSERT_TRUE(vela_touch_sequence_deadline(&w.screen, &when));
    EXPECT_EQ(when, 1000u + VELA_TOUCH_WAIT_MS);
    w.tick(1000 + VELA_TOUCH_WAIT_MS);
    EXPECT_EQ(w.take(), (Log { "motion finger 100,100", "button finger left down" }));
    w.up(1, 1100);
    EXPECT_EQ(w.take(), (Log { "button finger left up" }));
}

TEST(TouchSequence, ConstrainedPointerPressesAtOnce)
{
    World w;
    w.constrained = true;
    w.down(1, 100, 100, 1000);
    EXPECT_EQ(w.take(), (Log { "hide", "motion finger 100,100", "button finger left down" }));
    w.down(2, 140, 100, 1010); // no two-finger tap here
    w.up(2, 1020);
    w.up(1, 1030);
    EXPECT_EQ(w.take(), (Log { "button finger left up" }));
}

TEST(TouchSequence, LockPressesAtOnceWithoutTwoFingers)
{
    World w;
    w.locked = true;
    w.down(1, 100, 100, 1000);
    EXPECT_EQ(w.take(), (Log { "hide", "motion finger 100,100", "button finger left down" }));
    EXPECT_FALSE(vela_touch_sequence_ring_wanted(&w.screen, true));
    w.down(2, 140, 100, 1010);
    EXPECT_FALSE(w.screen.pair);
}

TEST(TouchSequence, TickWithoutItsFingerDoesNothing)
{
    World w;
    w.tick(2000);
    w.down(1, 100, 100, 1000);
    w.up(1, 1010);
    w.take();
    w.tick(2000);
    EXPECT_EQ(w.take(), Log {});
}

// ----------------------------------------------------------- two fingers --

TEST(TouchSequence, TwoFingerTapWithFingersApart)
{
    World w;
    w.down(1, 100, 100, 1000);
    w.down(2, 140, 100, 1150); // well after the wait
    EXPECT_TRUE(w.screen.pair);
    EXPECT_FALSE(vela_touch_sequence_ring_wanted(&w.screen, false));
    uint32_t when = 0;
    EXPECT_FALSE(vela_touch_sequence_deadline(&w.screen, &when));
    w.take();
    w.up(1, 1200);
    EXPECT_EQ(w.take(), Log {});
    w.up(2, 1250);
    EXPECT_EQ(w.take(), (Log { "motion finger 100,100", "button finger right down", "arm 16" }));
}

TEST(TouchSequence, SecondFingerAfterACompleteHoldKeepsTheRightClick)
{
    World w;
    w.down(1, 100, 100, 1000);
    w.tick(1500); // the ring is complete
    w.take();
    w.down(2, 140, 100, 1600);
    EXPECT_FALSE(w.screen.pair);
    w.up(2, 1650);
    w.up(1, 1700);
    EXPECT_EQ(w.take(), (Log { "motion finger 100,100", "button finger right down", "arm 16" }));
}

TEST(TouchSequence, LateTimerPairsByTheEventsTime)
{
    // Press and hold off: the second finger 60 ms later, its press timer
    // not run yet, is not put down together with the first.
    World w;
    w.core.settings.hold = false;
    w.down(1, 100, 100, 1000);
    w.down(2, 140, 100, 1060);
    EXPECT_FALSE(w.screen.pair);
    w.take();
    w.tick(1060);
    EXPECT_EQ(w.take(), (Log { "motion finger 100,100", "button finger left down" }));
    // Within the wait it is.
    World t;
    t.core.settings.hold = false;
    t.down(1, 100, 100, 1000);
    t.down(2, 140, 100, 1030);
    EXPECT_TRUE(t.screen.pair);
    // With press and hold, by the hold time.
    World h;
    h.down(1, 100, 100, 1000);
    h.down(2, 140, 100, 1000 + VELA_TOUCH_HOLD_MS);
    EXPECT_FALSE(h.screen.pair);
}

TEST(TouchSequence, TwoFingersLiftedAfterTheHoldTimeAreNoTap)
{
    World w;
    w.down(1, 100, 100, 1000);
    w.down(2, 140, 100, 1100);
    w.take();
    w.up(1, 1450);
    w.up(2, 1500);
    EXPECT_EQ(w.take(), Log {});
}

TEST(TouchSequence, TwoFingersMovingTogetherScroll)
{
    World w;
    w.down(1, 100, 200, 1000);
    w.down(2, 140, 200, 1010);
    w.take();
    w.move(1, 100, 180, 1020);
    EXPECT_EQ(w.take(), (Log { "scroll 0,-10" })); // the midpoint moved up by 10
    w.move(2, 140, 180, 1030);
    EXPECT_EQ(w.take(), (Log { "scroll 0,-10" }));
    w.up(1, 1040);
    EXPECT_EQ(w.take(), (Log { "scroll-stop" }));
    w.up(2, 1050);
    EXPECT_EQ(w.take(), Log {});
}

TEST(TouchSequence, CancelWhileScrollingStopsTheScroll)
{
    World w;
    w.down(1, 100, 200, 1000);
    w.down(2, 140, 200, 1010);
    w.move(1, 100, 170, 1020);
    w.take();
    w.cancel(2, 1030);
    EXPECT_EQ(w.take(), (Log { "scroll-stop" }));
    w.cancel(1, 1040); // the pair is done: nothing more
    EXPECT_EQ(w.take(), Log {});
    EXPECT_FALSE(w.screen.active);
}

TEST(TouchSequence, ThirdFingerReachesNobody)
{
    World w;
    w.down(1, 100, 100, 1000);
    w.down(2, 140, 100, 1010);
    w.down(3, 180, 100, 1020);
    w.move(3, 300, 300, 1030);
    w.up(3, 1040);
    w.take();
    w.up(1, 1050);
    w.up(2, 1060);
    EXPECT_EQ(w.take(), (Log { "motion finger 100,100", "button finger right down", "arm 16" }));
}

TEST(TouchSequence, SecondFingerAfterThePressIsOnlyTracked)
{
    World w;
    w.down(1, 100, 100, 1000);
    w.move(1, 150, 100, 1010);
    w.take();
    w.down(2, 300, 300, 1020);
    w.move(2, 350, 300, 1030);
    EXPECT_EQ(w.take(), Log {});
    w.up(1, 1040);
    EXPECT_EQ(w.take(), (Log { "button finger left up" }));
    w.move(2, 400, 300, 1050); // still ignored after the first finger lifted
    w.up(2, 1060);
    EXPECT_EQ(w.take(), Log {});
    EXPECT_FALSE(w.screen.active);
    w.down(3, 500, 500, 1070); // the next first finger starts a new sequence
    EXPECT_EQ(w.take(), (Log { "hide", "motion finger 500,500" }));
}

// ---------------------------------------------------------- native touch --

TEST(TouchSequence, NativeFingersAreTheirOwnPoints)
{
    World w;
    w.route = VELA_TOUCH_ROUTE_NATIVE;
    w.down(1, 100, 100, 1000);
    w.down(2, 140, 100, 1010);
    w.move(1, 110, 100, 1020);
    w.up(1, 1030);
    w.up(2, 1040);
    EXPECT_EQ(
        w.take(), (Log { "hide", "native-down 0", "native-down 1", "native-motion 0", "native-up 0", "native-up 1" }));
    EXPECT_FALSE(w.screen.active);
    EXPECT_FALSE(vela_touch_sequence_ring_wanted(&w.screen, false));
}

TEST(TouchSequence, OnlyAPanelTapKeepsItsDownSerial)
{
    World w;
    w.route = VELA_TOUCH_ROUTE_NATIVE;
    w.shell = true;
    w.down(1, 100, 100, 1000);
    w.down(2, 140, 100, 1010);
    w.move(1, 108, 100, 1020);
    w.move(2, 134, 106, 1030);
    w.move(2, 140, 100, 1040);
    w.up(1, 1050);
    w.up(2, 1060);
    w.down(3, 100, 100, 2000);
    vela_touch_sequence_cancel(&w.core, &w.screen, 3, 2020);
    EXPECT_EQ(w.releasedSerials, (std::vector<uint32_t> { 1000, 0 }));
}

TEST(TouchSequence, NativeSecondFingerOffATouchSurfaceReachesNobody)
{
    World w;
    w.route = VELA_TOUCH_ROUTE_NATIVE;
    w.down(1, 100, 100, 1000);
    w.route = VELA_TOUCH_ROUTE_EMULATED; // under the second finger
    w.down(2, 600, 100, 1010);
    w.move(2, 610, 100, 1020);
    w.up(2, 1030);
    EXPECT_EQ(w.take(), (Log { "hide", "native-down 0" }));
}

TEST(TouchSequence, DeviceCancelEndsTheClientsTouches)
{
    World w;
    w.route = VELA_TOUCH_ROUTE_NATIVE;
    w.down(1, 100, 100, 1000);
    w.down(2, 140, 100, 1010);
    w.take();
    w.cancel(1, 1020);
    EXPECT_EQ(w.take(), (Log { "native-cancel 0" }));
    w.move(2, 150, 100, 1030);
    w.up(2, 1040);
    EXPECT_EQ(w.take(), Log {});
}

TEST(TouchSequence, SeatIdsAreUniqueAcrossDevicesAndWrap)
{
    World w;
    w.route = VELA_TOUCH_ROUTE_NATIVE;
    w.down(1, 100, 100, 1000);
    w.down(1, 100, 100, 1000, &w.other); // the same id on another device
    EXPECT_EQ(w.take(), (Log { "hide", "native-down 0", "hide", "native-down 1" }));
    w.core.next_seat_id = INT32_MAX;
    w.down(2, 140, 100, 1010);
    // Wrapped: 0 and 1 are still down, on either device.
    w.down(3, 180, 100, 1020);
    EXPECT_EQ(w.take(), (Log { "native-down " + std::to_string(INT32_MAX), "native-down 2" }));
    // Once its finger lifts, an id is free again.
    w.up(1, 1030);
    w.take();
    w.core.next_seat_id = 0;
    w.down(4, 220, 100, 1040);
    EXPECT_EQ(w.take(), (Log { "native-down 0" }));
}

TEST(TouchSequence, BrokenDevicesAreIgnored)
{
    World w;
    w.down(1, 100, 100, 1000);
    w.take();
    w.down(1, 300, 300, 1010); // the same id twice
    EXPECT_EQ(w.screen.down, 1);
    for (int id = 2; id <= VELA_TOUCH_FINGERS + 1; ++id) { // one finger too many
        w.down(id, 100, 100, 1010);
    }
    EXPECT_EQ(w.screen.down, VELA_TOUCH_FINGERS);
    // Fingers it never had.
    w.move(99, 0, 0, 1020);
    w.up(99, 1020);
    w.cancel(99, 1020);
    EXPECT_EQ(w.screen.down, VELA_TOUCH_FINGERS);
    EXPECT_NE(vela_touch_sequence_finger(&w.screen, 1), nullptr);
    EXPECT_EQ(vela_touch_sequence_finger(&w.screen, VELA_TOUCH_FINGERS + 1), nullptr);
}

// --------------------------------------------------- the pointer's owner --

TEST(TouchSequence, MouseButtonHeldRefusesTheSequence)
{
    World w;
    ASSERT_TRUE(vela_pointer_owner_press(&w.core.owner, VELA_POINTER_SOURCE_MOUSE, BTN_LEFT));
    w.down(1, 100, 100, 1000);
    w.down(2, 140, 100, 1010);
    w.move(1, 200, 100, 1020);
    w.up(1, 1030);
    w.up(2, 1040);
    EXPECT_EQ(w.take(), Log {});
    EXPECT_FALSE(w.screen.active);
    // Released, the next touch is routed normally.
    ASSERT_TRUE(vela_pointer_owner_release(&w.core.owner, VELA_POINTER_SOURCE_MOUSE, BTN_LEFT));
    w.down(3, 100, 100, 1050);
    EXPECT_EQ(w.take(), (Log { "hide", "motion finger 100,100" }));
}

TEST(TouchSequence, ClaimingAnEdgeCannotAbandonThePreviousTap)
{
    for (auto route : { VELA_TOUCH_ROUTE_EMULATED, VELA_TOUCH_ROUTE_NATIVE }) {
        World w;
        w.down(1, 100, 100, 1000);
        w.up(1, 1050);
        ASSERT_TRUE(w.core.release_pending);
        w.take();
        w.route = route;
        w.edge = VELA_EDGE_LEFT;
        w.down(2, 1, 100, 1051);
        w.move(2, 60, 100, 1060);
        EXPECT_EQ(w.take(), (Log { "button finger left up", "hide", "edge" }));
        EXPECT_FALSE(w.core.release_pending);
    }
}

TEST(TouchSequence, AnEdgeTapCannotWaitOutTheMouse)
{
    World w;
    w.edge = VELA_EDGE_LEFT;
    ASSERT_TRUE(vela_pointer_owner_press(&w.core.owner, VELA_POINTER_SOURCE_MOUSE, BTN_LEFT));
    w.down(1, 1, 100, 1000);
    ASSERT_TRUE(vela_pointer_owner_release(&w.core.owner, VELA_POINTER_SOURCE_MOUSE, BTN_LEFT));
    w.up(1, 1080);
    EXPECT_EQ(w.take(), Log {});
    EXPECT_FALSE(w.core.release_pending);
}

TEST(TouchSequence, MousePressDuringTheWaitTakesThePointer)
{
    World w;
    w.down(1, 100, 100, 1000);
    w.take();
    ASSERT_TRUE(vela_pointer_owner_press(&w.core.owner, VELA_POINTER_SOURCE_MOUSE, BTN_LEFT));
    w.move(1, 150, 100, 1010); // the press finds the pointer taken
    EXPECT_EQ(w.take(), Log {});
    EXPECT_TRUE(w.screen.pointer_refused);
    w.up(1, 1020);
    EXPECT_EQ(w.take(), Log {});
    EXPECT_EQ(w.core.owner.source, VELA_POINTER_SOURCE_MOUSE);
}

TEST(TouchSequence, MousePressBeforeATapsLiftSwallowsTheTap)
{
    World w;
    w.down(1, 100, 100, 1000);
    w.take();
    ASSERT_TRUE(vela_pointer_owner_press(&w.core.owner, VELA_POINTER_SOURCE_MOUSE, BTN_LEFT));
    w.up(1, 1010);
    EXPECT_EQ(w.take(), Log {});
}

// ------------------------------------------------------------ taking back --

TEST(TouchSequence, TakeBackWhilePressedAbandonsTheButton)
{
    World w;
    w.down(1, 100, 100, 1000);
    w.move(1, 150, 100, 1010);
    w.take();
    vela_touch_sequence_take_back(&w.core, &w.screen, 1020);
    EXPECT_EQ(w.take(), (Log { "abandon" }));
    EXPECT_EQ(w.core.owner.count, 0);
    EXPECT_EQ(w.core.pointer_sequence, nullptr);
    w.move(1, 200, 100, 1030);
    w.down(2, 300, 300, 1040);
    w.up(1, 1050);
    EXPECT_EQ(w.take(), Log {});
    EXPECT_TRUE(w.screen.active); // until the last finger lifts
    w.up(2, 1060);
    EXPECT_FALSE(w.screen.active);
    EXPECT_FALSE(w.screen.pointer_refused);
    vela_touch_sequence_take_back(&w.core, &w.screen, 1070); // nothing to take back
    EXPECT_EQ(w.take(), Log {});
}

TEST(TouchSequence, TakeBackDropsItsWaitingRelease)
{
    World w;
    w.down(1, 100, 100, 1000); // a sequence on the first touchscreen
    // A two-finger tap on the other, with a third finger still down: its
    // release waits while the sequence goes on.
    w.down(5, 400, 400, 1010, &w.other);
    w.down(6, 440, 400, 1020, &w.other);
    w.down(7, 480, 400, 1030, &w.other);
    w.up(5, 1040, &w.other);
    w.up(6, 1050, &w.other);
    EXPECT_TRUE(w.core.release_pending);
    EXPECT_TRUE(w.other.active);
    w.take();
    vela_touch_sequence_take_back(&w.core, &w.screen, 1055); // not the one waiting
    EXPECT_EQ(w.take(), Log {});
    EXPECT_TRUE(w.core.release_pending);
    vela_touch_sequence_take_back(&w.core, &w.other, 1060);
    EXPECT_EQ(w.take(), (Log { "abandon" }));
    EXPECT_FALSE(w.core.release_pending);
    EXPECT_EQ(w.core.owner.count, 0);
}

TEST(TouchSequence, TakeBackAfterTheLastLiftCancelsOnlyItsOwnTap)
{
    World w;
    w.down(1, 100, 100, 1000);
    w.up(1, 1010);
    ASSERT_FALSE(w.screen.active);
    ASSERT_TRUE(w.core.release_pending);
    w.take();
    vela_touch_sequence_take_back(&w.core, &w.other, 1011);
    EXPECT_TRUE(w.core.release_pending);
    EXPECT_EQ(w.take(), Log {});
    vela_touch_sequence_take_back(&w.core, &w.screen, 1012);
    EXPECT_FALSE(w.core.release_pending);
    EXPECT_EQ(w.core.pointer_sequence, nullptr);
    vela_touch_core_flush_release(&w.core, 1030);
    EXPECT_EQ(w.take(), (Log { "abandon" }));
}

TEST(TouchSequence, TakeBackCancelsEachNativeClientOnce)
{
    World w;
    w.route = VELA_TOUCH_ROUTE_NATIVE;
    w.down(1, 100, 100, 1000);
    w.down(2, 140, 100, 1010);
    w.take();
    vela_touch_sequence_take_back(&w.core, &w.screen, 1020);
    EXPECT_EQ(w.take(), (Log { "native-cancel 0" }));
    w.up(1, 1030);
    w.up(2, 1040);
    EXPECT_EQ(w.take(), Log {});
}

TEST(TouchSequence, TakeBackEndsATwoFingerScroll)
{
    World w;
    w.down(1, 100, 200, 1000);
    w.down(2, 140, 200, 1010);
    w.move(1, 100, 170, 1020);
    w.take();
    vela_touch_sequence_take_back(&w.core, &w.screen, 1030);
    // Its stop, as a cancel from the device sends it; then nothing more.
    EXPECT_EQ(w.take(), (Log { "scroll-stop" }));
    EXPECT_EQ(w.core.scroll_sequence, nullptr);
    EXPECT_FALSE(w.screen.pair);
    w.move(2, 140, 100, 1040);
    w.up(1, 1050);
    w.up(2, 1060);
    EXPECT_EQ(w.take(), Log {});
}

TEST(TouchSequence, DeviceCancelReleasesAPressedButton)
{
    World w;
    w.down(1, 100, 100, 1000);
    w.move(1, 150, 100, 1010);
    w.take();
    w.cancel(1, 1020);
    EXPECT_EQ(w.take(), (Log { "button finger left up" }));
    EXPECT_FALSE(w.screen.active);
}

TEST(TouchSequence, DeviceCancelBeforeThePressSendsNothing)
{
    World w;
    w.down(1, 100, 100, 1000);
    w.take();
    w.cancel(1, 1010);
    EXPECT_EQ(w.take(), Log {});
    EXPECT_EQ(w.screen.press.state, VELA_TOUCH_PRESS_CANCELLED);
    EXPECT_FALSE(w.screen.active);
}

TEST(TouchSequence, CancelFinishLetsGoOfTheFingerAndThePenButNotTheMouse)
{
    World w;
    vela_touch_pen_tip(&w.core, &w.pen, true, 1000);
    w.take();
    vela_touch_pen_forget(&w.pen);
    vela_touch_core_cancel_finish(&w.core, 1010);
    EXPECT_EQ(w.take(), (Log { "abandon" }));
    EXPECT_EQ(w.core.owner.count, 0);
    EXPECT_FALSE(w.pen.tip);

    ASSERT_TRUE(vela_pointer_owner_press(&w.core.owner, VELA_POINTER_SOURCE_MOUSE, BTN_LEFT));
    vela_touch_core_cancel_finish(&w.core, 1020);
    EXPECT_EQ(w.take(), Log {});
    EXPECT_EQ(w.core.owner.count, 1);
}

// ------------------------------------------------------- two touchscreens --

TEST(TouchSequence, SecondTouchscreenCannotTakeOverADrag)
{
    World w;
    w.down(1, 100, 100, 1000);
    w.move(1, 150, 100, 1010); // the first screen's finger drags
    w.take();
    EXPECT_FALSE(vela_touch_sequence_owns_pointer(&w.core, &w.other));
    w.down(1, 400, 400, 1020, &w.other);
    w.move(1, 500, 400, 1030, &w.other); // a drag of its own
    w.up(1, 1040, &w.other);
    EXPECT_EQ(w.take(), Log {});
    EXPECT_EQ(w.core.pointer_sequence, &w.screen);
    w.move(1, 200, 100, 1050);
    w.up(1, 1060);
    EXPECT_EQ(w.take(), (Log { "motion finger 200,100", "button finger left up" }));
    EXPECT_EQ(w.core.owner.count, 0);
}

TEST(TouchSequence, SecondTouchscreenStartedFirstLosesThePointerToADrag)
{
    World w;
    w.down(1, 400, 400, 1000, &w.other); // waiting for its press
    w.down(1, 100, 100, 1010);
    w.move(1, 150, 100, 1020); // the first screen presses first
    w.take();
    w.move(1, 500, 400, 1030, &w.other); // its own press: refused
    EXPECT_TRUE(w.other.pointer_refused);
    w.up(1, 1040, &w.other);
    EXPECT_EQ(w.take(), Log {});
    // A tap lifting meanwhile neither moves nor clicks.
    w.down(1, 400, 400, 1050, &w.other);
    w.up(1, 1060, &w.other);
    EXPECT_EQ(w.take(), Log {});
    w.up(1, 1070);
    EXPECT_EQ(w.take(), (Log { "button finger left up" }));
}

TEST(TouchSequence, SecondTouchscreenTapWhileTheFirstDragsDoesNothing)
{
    World w;
    w.down(1, 400, 400, 1000, &w.other);
    w.down(1, 100, 100, 1010);
    w.move(1, 150, 100, 1020);
    w.take();
    w.up(1, 1030, &w.other); // a tap, decided at its lift
    EXPECT_EQ(w.take(), Log {});
    EXPECT_FALSE(w.core.release_pending);
    EXPECT_EQ(w.core.pointer_sequence, &w.screen);
}

TEST(TouchSequence, SecondTouchscreenPairNeitherScrollsNorClicksDuringADrag)
{
    World w;
    w.down(1, 400, 400, 1000, &w.other);
    w.down(2, 440, 400, 1005, &w.other); // a pair, before anything pressed
    w.down(1, 100, 100, 1010);
    w.move(1, 150, 100, 1020);
    w.take();
    w.move(1, 400, 300, 1030, &w.other);
    w.move(2, 440, 300, 1040, &w.other);
    EXPECT_EQ(w.take(), Log {});
    // A two-finger tap's right click is refused too.
    World t;
    t.down(1, 400, 400, 1000, &t.other);
    t.down(2, 440, 400, 1005, &t.other);
    t.down(1, 100, 100, 1010);
    t.move(1, 150, 100, 1020);
    t.take();
    t.up(1, 1030, &t.other);
    t.up(2, 1040, &t.other);
    EXPECT_EQ(t.take(), Log {});
    EXPECT_EQ(t.core.owner.count, 1);
}

TEST(TouchSequence, PairStopsScrollingWhileTheMouseHoldsThePointer)
{
    World w;
    w.down(1, 100, 200, 1000);
    w.down(2, 140, 200, 1010);
    w.move(1, 100, 170, 1020);
    w.move(2, 140, 170, 1030);
    w.take();
    ASSERT_TRUE(vela_pointer_owner_press(&w.core.owner, VELA_POINTER_SOURCE_MOUSE, BTN_LEFT));
    w.move(1, 100, 100, 1040);
    w.move(2, 140, 100, 1050);
    EXPECT_EQ(w.take(), Log {});
}

TEST(TouchSequence, TapsReleaseFreesThePointerForTheOtherTouchscreen)
{
    World w;
    w.down(1, 100, 100, 1000);
    w.up(1, 1050); // its release waits for the gap
    w.take();
    EXPECT_TRUE(vela_touch_sequence_owns_pointer(&w.core, &w.screen));
    EXPECT_FALSE(vela_touch_sequence_owns_pointer(&w.core, &w.other));
    w.down(1, 300, 300, 1060, &w.other);
    EXPECT_EQ(w.take(), (Log { "button finger left up", "hide", "motion finger 300,300" }));
    EXPECT_TRUE(vela_touch_sequence_owns_pointer(&w.core, &w.other));
}

TEST(TouchSequence, OverlappingTapsRestoreTheirOwnCoordinatesAfterThePreviousRelease)
{
    for (int fingers : { 1, 2 }) {
        World w;
        w.down(1, 100, 100, 1000);
        if (fingers == 2) {
            w.down(2, 120, 100, 1010);
        }
        w.down(1, 400, 400, 1020, &w.other);
        w.up(1, 1030, &w.other);
        w.take();
        w.up(1, 1031);
        if (fingers == 2) {
            w.up(2, 1032);
        }
        EXPECT_EQ(w.take(),
            (Log { "button finger left up", "motion finger 100,100",
                fingers == 2 ? "button finger right down" : "button finger left down", "arm 16" }));
    }
}

// ------------------------------------------- a scroll and the other inputs --

// Two fingers scrolling on the first touchscreen.
static void scrolling(World &w)
{
    w.down(1, 100, 200, 1000);
    w.down(2, 140, 200, 1010);
    w.move(1, 100, 180, 1020);
    w.move(2, 140, 180, 1030);
    w.take();
    ASSERT_EQ(w.core.scroll_sequence, &w.screen);
}

TEST(TouchSequence, MouseEndsATwoFingerScroll)
{
    World w;
    scrolling(w);
    vela_touch_core_end_scroll(&w.core, 1040); // before the mouse moves the pointer
    EXPECT_EQ(w.take(), (Log { "scroll-stop" }));
    EXPECT_EQ(w.core.scroll_sequence, nullptr);
    w.move(1, 100, 100, 1050);
    w.move(2, 140, 100, 1060);
    w.up(1, 1070);
    w.up(2, 1080);
    EXPECT_EQ(w.take(), Log {});
    vela_touch_core_end_scroll(&w.core, 1090); // nothing left to end
    EXPECT_EQ(w.take(), Log {});
}

TEST(TouchSequence, PenEndsATwoFingerScroll)
{
    World w;
    scrolling(w);
    vela_touch_pen_move(&w.core, &w.pen, 300, 300, 1040);
    EXPECT_EQ(w.take(), (Log { "show", "scroll-stop", "motion pen 300,300" }));
    w.move(1, 100, 100, 1050);
    EXPECT_EQ(w.take(), Log {});
}

TEST(TouchSequence, AnotherTouchscreenEndsATwoFingerScroll)
{
    World w;
    scrolling(w);
    w.down(1, 400, 400, 1040, &w.other);
    EXPECT_EQ(w.take(), (Log { "hide", "scroll-stop", "motion finger 400,400" }));
    w.move(1, 100, 100, 1050);
    EXPECT_EQ(w.take(), Log {});
}

TEST(TouchSequence, AnotherTouchscreensScrollEndsTheFirst)
{
    World w;
    scrolling(w);
    w.down(1, 400, 400, 1040, &w.other);
    w.down(2, 440, 400, 1045, &w.other);
    w.take(); // the first scroll ended at the first finger's hover
    w.move(1, 400, 380, 1050, &w.other);
    EXPECT_EQ(w.take(), (Log { "scroll 0,-10" }));
    EXPECT_EQ(w.core.scroll_sequence, &w.other);
    w.up(1, 1060, &w.other);
    EXPECT_EQ(w.take(), (Log { "scroll-stop" }));
    EXPECT_EQ(w.core.scroll_sequence, nullptr);
}

TEST(TouchSequence, OnlyThePairDeliveringDeltasCanStopScrolling)
{
    for (bool cancel : { false, true }) {
        World w;
        w.down(1, 100, 200, 1000);
        w.down(2, 140, 200, 1010);
        ASSERT_TRUE(vela_pointer_owner_press(&w.core.owner, VELA_POINTER_SOURCE_MOUSE, BTN_LEFT));
        w.take();
        w.move(1, 100, 170, 1020);
        if (cancel) {
            w.cancel(1, 1030);
        } else {
            w.up(1, 1030);
        }
        w.up(2, 1040);
        EXPECT_EQ(w.take(), Log {});
    }
}

TEST(TouchSequence, WaitingPairsCannotInterleaveTheirScrolls)
{
    World w;
    w.down(1, 100, 200, 1000);
    w.down(2, 140, 200, 1010);
    w.down(1, 400, 400, 1020, &w.other);
    w.down(2, 440, 400, 1030, &w.other);
    w.take();
    w.move(1, 100, 180, 1040);
    w.move(1, 400, 370, 1050, &w.other);
    EXPECT_EQ(w.take(), (Log { "scroll 0,-10", "scroll-stop", "scroll 0,-15" }));
    w.move(2, 140, 180, 1060);
    w.up(1, 1070);
    EXPECT_EQ(w.take(), Log {});
    EXPECT_EQ(w.core.scroll_sequence, &w.other);
    w.move(2, 440, 370, 1080, &w.other);
    w.up(2, 1090, &w.other);
    EXPECT_EQ(w.take(), (Log { "scroll 0,-15", "scroll-stop" }));
}

TEST(TouchSequence, StationaryPenPressFinishesScrollingBeforeTheButton)
{
    World w;
    scrolling(w);
    vela_touch_pen_button(&w.core, &w.pen, BTN_STYLUS, true, 1040);
    EXPECT_EQ(w.take(), (Log { "scroll-stop", "button pen right down" }));
    vela_touch_pen_button(&w.core, &w.pen, BTN_STYLUS, false, 1050);
    w.move(1, 100, 150, 1060);
    w.up(2, 1070);
    EXPECT_EQ(w.take(), (Log { "button pen right up" }));
}

// ----------------------------------------------- moving a window by its app --

TEST(TouchSequence, AdoptedFingerDrivesThePressedPointer)
{
    World w;
    w.route = VELA_TOUCH_ROUTE_NATIVE;
    w.down(1, 100, 100, 1000);
    w.take();
    vela_touch_finger *finger = vela_touch_sequence_finger(&w.screen, 1);
    ASSERT_NE(finger, nullptr);
    finger->ignored = true; // its client's touches were cancelled
    vela_touch_sequence_adopt(&w.core, &w.screen, finger, 1010);
    EXPECT_EQ(w.screen.route, VELA_TOUCH_ROUTE_VELA);
    EXPECT_EQ(w.core.owner.source, VELA_POINTER_SOURCE_FINGER);
    EXPECT_EQ(w.core.owner.count, 1);
    EXPECT_FALSE(vela_touch_sequence_ring_wanted(&w.screen, false));
    w.down(2, 300, 300, 1015); // more fingers reach nobody
    w.move(1, 200, 100, 1020);
    EXPECT_EQ(w.take(), (Log { "motion finger 200,100" }));
    w.up(2, 1025);
    w.up(1, 1030);
    EXPECT_EQ(w.take(), (Log { "button finger left up" }));
    EXPECT_EQ(w.core.owner.count, 0);
}

// ------------------------------------------------------------------ the pen --

TEST(TouchSequence, PenHoverTipAndButtons)
{
    World w;
    vela_touch_pen_move(&w.core, &w.pen, 100, 100, 1000);
    EXPECT_EQ(w.take(), (Log { "show", "motion pen 100,100" }));
    vela_touch_pen_tip(&w.core, &w.pen, true, 1010);
    vela_touch_pen_tip(&w.core, &w.pen, true, 1015); // already down
    vela_touch_pen_move(&w.core, &w.pen, 120, 100, 1020); // the tip down keeps the cursor hidden
    vela_touch_pen_tip(&w.core, &w.pen, false, 1030);
    vela_touch_pen_tip(&w.core, &w.pen, false, 1035); // already up
    EXPECT_EQ(w.take(), (Log { "hide", "button pen left down", "motion pen 120,100", "button pen left up" }));
    vela_touch_pen_button(&w.core, &w.pen, BTN_STYLUS, true, 1040);
    vela_touch_pen_button(&w.core, &w.pen, BTN_STYLUS2, true, 1050);
    vela_touch_pen_button(&w.core, &w.pen, BTN_STYLUS, true, 1055); // already down
    vela_touch_pen_button(&w.core, &w.pen, BTN_STYLUS3, true, 1060); // not mapped
    vela_touch_pen_button(&w.core, &w.pen, BTN_STYLUS, false, 1070);
    vela_touch_pen_button(&w.core, &w.pen, BTN_STYLUS2, false, 1080);
    vela_touch_pen_button(&w.core, &w.pen, BTN_STYLUS2, false, 1085); // already up
    EXPECT_EQ(w.take(),
        (Log { "button pen right down", "button pen middle down", "button pen right up", "button pen middle up" }));
}

TEST(TouchSequence, PenReleasesAllWhenItLeaves)
{
    World w;
    vela_touch_pen_tip(&w.core, &w.pen, true, 1000);
    vela_touch_pen_button(&w.core, &w.pen, BTN_STYLUS, true, 1010);
    w.take();
    vela_touch_pen_release_all(&w.core, &w.pen, 1020);
    EXPECT_EQ(w.take(), (Log { "button pen left up", "button pen right up" }));
    EXPECT_EQ(w.core.owner.count, 0);
    vela_touch_pen_release_all(&w.core, &w.pen, 1030);
    EXPECT_EQ(w.take(), Log {});
}

TEST(TouchSequence, PenTurnedOffWithTheTouchscreen)
{
    World w;
    w.core.settings.enabled = false;
    vela_touch_pen_tip(&w.core, &w.pen, true, 1000);
    vela_touch_pen_button(&w.core, &w.pen, BTN_STYLUS, true, 1010);
    EXPECT_EQ(w.take(), Log {});
}

TEST(TouchSequence, PenTurnedOffNeitherShowsNorMoves)
{
    World w;
    w.core.settings.enabled = false;
    vela_touch_pen_move(&w.core, &w.pen, 300, 300, 1000);
    EXPECT_EQ(w.take(), Log {});
}

TEST(TouchSequence, SecondPenCannotReleaseTheFirstsButtons)
{
    World w;
    vela_touch_pen second {};
    vela_touch_pen_move(&w.core, &w.pen, 100, 100, 1000);
    vela_touch_pen_tip(&w.core, &w.pen, true, 1010);
    vela_touch_pen_button(&w.core, &w.pen, BTN_STYLUS, true, 1015);
    w.take();
    vela_touch_pen_move(&w.core, &second, 300, 300, 1020);
    vela_touch_pen_tip(&w.core, &second, true, 1030);
    vela_touch_pen_button(&w.core, &second, BTN_STYLUS, true, 1035);
    EXPECT_FALSE(second.tip);
    EXPECT_EQ(second.buttons[0], 0u);
    vela_touch_pen_tip(&w.core, &second, false, 1040);
    vela_touch_pen_button(&w.core, &second, BTN_STYLUS, false, 1045);
    vela_touch_pen_release_all(&w.core, &second, 1050); // out of proximity
    EXPECT_EQ(w.take(), Log {});
    EXPECT_EQ(w.core.owner.count, 2);
    vela_touch_pen_button(&w.core, &w.pen, BTN_STYLUS, false, 1060);
    vela_touch_pen_tip(&w.core, &w.pen, false, 1070);
    EXPECT_EQ(w.take(), (Log { "button pen right up", "button pen left up" }));
    EXPECT_EQ(w.core.pointer_pen, nullptr);
    // Now free for the second one.
    vela_touch_pen_tip(&w.core, &second, true, 1080);
    EXPECT_EQ(w.take(), (Log { "hide", "button pen left down" }));
}

TEST(TouchSequence, PenCancelledLeavesWithoutARelease)
{
    World w;
    vela_touch_pen second {};
    vela_touch_pen_tip(&w.core, &w.pen, true, 1000);
    w.take();
    vela_touch_pen_cancel(&w.core, &second, 1005); // holds nothing: changes nothing
    EXPECT_EQ(w.take(), Log {});
    EXPECT_EQ(w.core.owner.count, 1);
    vela_touch_pen_cancel(&w.core, &w.pen, 1010);
    EXPECT_EQ(w.take(), (Log { "abandon" }));
    EXPECT_EQ(w.core.owner.count, 0);
    EXPECT_EQ(w.core.pointer_pen, nullptr);
    EXPECT_FALSE(w.pen.tip);
    vela_touch_pen_tip(&w.core, &w.pen, false, 1020); // the tip lifting later
    EXPECT_EQ(w.take(), Log {});
}

TEST(TouchSequence, PenAndFingerShareOneOwner)
{
    World w;
    w.down(1, 100, 100, 1000);
    w.move(1, 150, 100, 1010); // the finger holds the pointer
    w.take();
    vela_touch_pen_move(&w.core, &w.pen, 300, 300, 1020);
    vela_touch_pen_tip(&w.core, &w.pen, true, 1030);
    vela_touch_pen_button(&w.core, &w.pen, BTN_STYLUS, true, 1040);
    EXPECT_EQ(w.take(), Log {});
    w.up(1, 1050);
    w.take();
    // The pen tip down: a touch that needs emulation is ignored.
    vela_touch_pen_tip(&w.core, &w.pen, true, 1060);
    w.take();
    w.down(2, 100, 100, 1070);
    w.move(2, 200, 100, 1080);
    w.up(2, 1090);
    EXPECT_EQ(w.take(), Log {});
}

} // namespace
