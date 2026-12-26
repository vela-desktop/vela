// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The decisions behind touch and the pen (touch_policy.c, docs/touch.md):
// output mapping, routing, the pointer's owner, the emulated press, two
// fingers and the settings.

extern "C" {
#include "config.h"
#include "touch_gesture.h"
#include "touch_policy.h"
}

#include <cstdlib>
#include <cstring>
#include <gtest/gtest.h>
#include <linux/input-event-codes.h>
#include <string>
#include <utility>
#include <vector>

namespace {

// A vela.conf in memory.
struct Config {
    vela_config config {};
    explicit Config(std::vector<std::pair<std::string, std::string>> lines)
    {
        config.capacity = (int)lines.size();
        config.entries = (vela_config_entry *)calloc(lines.size() + 1, sizeof(vela_config_entry));
        if (!config.entries) {
            abort();
        }
        for (const auto &[key, value] : lines) {
            char *block = (char *)malloc(key.size() + value.size() + 2);
            if (!block) {
                abort();
            }
            memcpy(block, key.c_str(), key.size() + 1);
            memcpy(block + key.size() + 1, value.c_str(), value.size() + 1);
            config.entries[config.count].key = block;
            config.entries[config.count].value = block + key.size() + 1;
            ++config.count;
        }
    }
    ~Config() { vela_config_finish(&config); }
};

vela_touch_settings settings(bool hold = true)
{
    vela_touch_settings s;
    vela_touch_settings_default(&s);
    s.hold = hold;
    return s;
}

} // namespace

// ------------------------------------------------------------- settings --

TEST(TouchSettings, Defaults)
{
    Config empty({});
    vela_touch_settings s;
    vela_touch_settings_read(&s, &empty.config);
    EXPECT_TRUE(s.enabled);
    EXPECT_STREQ(s.output, "");
    EXPECT_TRUE(s.hold);
    EXPECT_EQ(s.hold_ms, 500u);
    EXPECT_EQ(s.double_tap_ms, 500u);
    EXPECT_EQ(s.tolerance, 8.0);
    EXPECT_FALSE(s.indicator);
    EXPECT_EQ(s.edges[VELA_EDGE_RIGHT], VELA_EDGE_NOTIFICATIONS);
    EXPECT_EQ(s.edges[VELA_EDGE_LEFT], VELA_EDGE_TASK_VIEW);
    EXPECT_EQ(s.edges[VELA_EDGE_BOTTOM], VELA_EDGE_START);
    EXPECT_EQ(s.edges[VELA_EDGE_TOP], VELA_EDGE_OFF);
    EXPECT_EQ(s.fullscreen, VELA_FULLSCREEN_TAB);
    EXPECT_EQ(s.three_fingers, VELA_SWIPE_APP);
    EXPECT_EQ(s.four_fingers, VELA_SWIPE_DESKTOP);
}

TEST(TouchSettings, GesturesAreIndependentOfTheTouchpad)
{
    Config config({ { "touch-indicator", "yes" }, { "touchscreen-edge-right", "quick-settings" },
        { "touchscreen-edge-bottom", "no" }, { "touchscreen-edge-top", "keyboard" },
        { "touchscreen-edge-left", "desktop" }, { "touchscreen-edge-fullscreen", "yes" },
        { "touchscreen-three-fingers", "desktop" }, { "touchscreen-four-fingers", "no" },
        { "touchpad-three-fingers", "app" } });
    vela_touch_settings s;
    vela_touch_settings_read(&s, &config.config);
    EXPECT_TRUE(s.indicator);
    EXPECT_EQ(s.edges[VELA_EDGE_RIGHT], VELA_EDGE_QUICK_SETTINGS);
    EXPECT_EQ(s.edges[VELA_EDGE_LEFT], VELA_EDGE_DESKTOP);
    EXPECT_EQ(s.edges[VELA_EDGE_BOTTOM], VELA_EDGE_OFF);
    EXPECT_EQ(s.edges[VELA_EDGE_TOP], VELA_EDGE_KEYBOARD);
    EXPECT_EQ(s.fullscreen, VELA_FULLSCREEN_DIRECT);
    EXPECT_EQ(s.three_fingers, VELA_SWIPE_DESKTOP);
    EXPECT_EQ(s.four_fingers, VELA_SWIPE_NONE);
}

TEST(TouchSettings, UnknownGestureNamesUseTheirOwnDefaults)
{
    Config config({ { "touchscreen-edge-right", "center" }, { "touchscreen-edge-fullscreen", "always" },
        { "touchscreen-four-fingers", "other" }, { "touchscreen-three-fingers", "maybe" } });
    vela_touch_settings s;
    vela_touch_settings_read(&s, &config.config);
    EXPECT_EQ(s.edges[VELA_EDGE_RIGHT], VELA_EDGE_NOTIFICATIONS);
    EXPECT_EQ(s.fullscreen, VELA_FULLSCREEN_TAB);
    EXPECT_EQ(s.three_fingers, VELA_SWIPE_APP);
    EXPECT_EQ(s.four_fingers, VELA_SWIPE_DESKTOP);
}

TEST(TouchSettings, ValuesAndRanges)
{
    Config config({ { "touchscreen", "no" }, { "touchscreen-output", "HDMI-A-1" }, { "touch-hold", "no" },
        { "touch-hold-time", "5000" }, { "touch-double-tap-time", "100" }, { "touch-tolerance", "20" } });
    vela_touch_settings s;
    vela_touch_settings_read(&s, &config.config);
    EXPECT_FALSE(s.enabled);
    EXPECT_STREQ(s.output, "HDMI-A-1");
    EXPECT_FALSE(s.hold);
    EXPECT_EQ(s.hold_ms, 2000u); // brought into 300-2000
    EXPECT_EQ(s.double_tap_ms, 200u); // brought into 200-1500
    EXPECT_EQ(s.tolerance, 20.0);
}

TEST(TouchSettings, NotANumberIsTheDefault)
{
    Config config({ { "touch-hold-time", "long" }, { "touch-tolerance", "8px" }, { "touch-double-tap-time", "" } });
    vela_touch_settings s;
    vela_touch_settings_read(&s, &config.config);
    EXPECT_EQ(s.hold_ms, 500u);
    EXPECT_EQ(s.tolerance, 8.0);
    EXPECT_EQ(s.double_tap_ms, 500u);
}

TEST(TouchSettings, ClampOverflowOnlyForWholeNumbers)
{
    const std::string huge(80, '9');
    Config config(
        { { "touch-hold-time", huge }, { "touch-double-tap-time", "-" + huge }, { "touch-tolerance", huge + "px" } });
    vela_touch_settings s;
    vela_touch_settings_read(&s, &config.config);
    EXPECT_EQ(s.hold_ms, 2000u);
    EXPECT_EQ(s.double_tap_ms, 200u);
    EXPECT_EQ(s.tolerance, 8.0);
}

TEST(TouchSettings, OutputNameTooLongIsIgnored)
{
    Config config({ { "touchscreen-output", std::string(200, 'x') } });
    vela_touch_settings s;
    vela_touch_settings_read(&s, &config.config);
    EXPECT_STREQ(s.output, "");
}

// ------------------------------------------------------- output mapping --

TEST(TouchMapping, BuiltInGoesToTheBuiltInPanel)
{
    vela_touch_output outputs[] = { { "DP-1", true, false }, { "eDP-1", true, true } };
    EXPECT_EQ(vela_touch_map_output(true, outputs, 2, "DP-1"), 1); // the setting is for external devices
}

TEST(TouchMapping, OneOutputTakesAnyDevice)
{
    vela_touch_output outputs[] = { { "eDP-1", false, true }, { "HDMI-A-1", true, false } };
    EXPECT_EQ(vela_touch_map_output(false, outputs, 2, ""), 1);
    // A laptop with its lid closed and one monitor: the built-in touchscreen
    // goes to the only output.
    EXPECT_EQ(vela_touch_map_output(true, outputs, 2, ""), 1);
}

TEST(TouchMapping, ExternalDeviceFollowsTheSetting)
{
    vela_touch_output outputs[] = { { "DP-3", true, false }, { "HDMI-A-1", true, false } };
    EXPECT_EQ(vela_touch_map_output(false, outputs, 2, "HDMI-A-1"), 1);
    EXPECT_EQ(vela_touch_map_output(false, outputs, 2, ""), -1);
    EXPECT_EQ(vela_touch_map_output(false, outputs, 2, "DP-9"), -1);
}

TEST(TouchMapping, DisabledConfiguredOutputLeavesTheDeviceUnmapped)
{
    vela_touch_output outputs[] = { { "DP-3", true, false }, { "HDMI-A-1", false, false }, { "DP-2", true, false } };
    EXPECT_EQ(vela_touch_map_output(false, outputs, 3, "HDMI-A-1"), -1);
}

TEST(TouchMapping, BuiltInWithoutItsPanelAndSeveralOutputs)
{
    vela_touch_output outputs[] = { { "eDP-1", false, true }, { "DP-1", true, false }, { "DP-2", true, false } };
    EXPECT_EQ(vela_touch_map_output(true, outputs, 3, "DP-1"), -1);
}

TEST(TouchMapping, NoOutputs)
{
    EXPECT_EQ(vela_touch_map_output(true, nullptr, 0, ""), -1);
}

// --------------------------------------------------------------- routing --

TEST(TouchRoute, Table)
{
    vela_touch_target decoration { false, true, false, false };
    EXPECT_EQ(vela_touch_route(&decoration), VELA_TOUCH_ROUTE_VELA);
    vela_touch_target x11 { true, false, true, true }; // Xwayland listens to wl_touch: still emulated
    EXPECT_EQ(vela_touch_route(&x11), VELA_TOUCH_ROUTE_EMULATED);
    vela_touch_target native { true, false, false, true };
    EXPECT_EQ(vela_touch_route(&native), VELA_TOUCH_ROUTE_NATIVE);
    vela_touch_target other { true, false, false, false };
    EXPECT_EQ(vela_touch_route(&other), VELA_TOUCH_ROUTE_EMULATED);
    vela_touch_target nothing { false, false, false, false };
    EXPECT_EQ(vela_touch_route(&nothing), VELA_TOUCH_ROUTE_EMULATED);
}

// ---------------------------------------------------- the pointer's owner --

TEST(PointerOwner, MouseButtonHeldIgnoresTouchAndPen)
{
    vela_pointer_owner owner {};
    EXPECT_TRUE(vela_pointer_owner_press(&owner, VELA_POINTER_SOURCE_MOUSE, BTN_LEFT));
    EXPECT_FALSE(vela_pointer_owner_press(&owner, VELA_POINTER_SOURCE_FINGER, BTN_LEFT));
    EXPECT_FALSE(vela_pointer_owner_press(&owner, VELA_POINTER_SOURCE_PEN, BTN_LEFT));
    EXPECT_FALSE(vela_pointer_owner_motion(&owner, VELA_POINTER_SOURCE_FINGER));
    EXPECT_FALSE(vela_pointer_owner_release(&owner, VELA_POINTER_SOURCE_FINGER, BTN_LEFT));
    EXPECT_TRUE(vela_pointer_owner_release(&owner, VELA_POINTER_SOURCE_MOUSE, BTN_LEFT));
    EXPECT_TRUE(vela_pointer_owner_press(&owner, VELA_POINTER_SOURCE_FINGER, BTN_LEFT));
}

TEST(PointerOwner, FingerIgnoresMouseMotionAndButtons)
{
    vela_pointer_owner owner {};
    EXPECT_TRUE(vela_pointer_owner_press(&owner, VELA_POINTER_SOURCE_FINGER, BTN_LEFT));
    EXPECT_FALSE(vela_pointer_owner_motion(&owner, VELA_POINTER_SOURCE_MOUSE));
    EXPECT_TRUE(vela_pointer_owner_motion(&owner, VELA_POINTER_SOURCE_FINGER));
    EXPECT_FALSE(vela_pointer_owner_press(&owner, VELA_POINTER_SOURCE_MOUSE, BTN_RIGHT));
    EXPECT_FALSE(vela_pointer_owner_press(&owner, VELA_POINTER_SOURCE_PEN, BTN_LEFT));
    EXPECT_TRUE(vela_pointer_owner_release(&owner, VELA_POINTER_SOURCE_FINGER, BTN_LEFT));
    // The mouse button pressed meanwhile was never seen: nor is its release.
    EXPECT_FALSE(vela_pointer_owner_release(&owner, VELA_POINTER_SOURCE_MOUSE, BTN_RIGHT));
    EXPECT_TRUE(vela_pointer_owner_motion(&owner, VELA_POINTER_SOURCE_MOUSE));
}

TEST(PointerOwner, PenTipIgnoresTouch)
{
    vela_pointer_owner owner {};
    EXPECT_TRUE(vela_pointer_owner_press(&owner, VELA_POINTER_SOURCE_PEN, BTN_LEFT));
    EXPECT_FALSE(vela_pointer_owner_press(&owner, VELA_POINTER_SOURCE_FINGER, BTN_LEFT));
    EXPECT_TRUE(vela_pointer_owner_press(&owner, VELA_POINTER_SOURCE_PEN, BTN_RIGHT)); // a barrel button
    EXPECT_TRUE(vela_pointer_owner_release(&owner, VELA_POINTER_SOURCE_PEN, BTN_LEFT));
    EXPECT_FALSE(vela_pointer_owner_press(&owner, VELA_POINTER_SOURCE_FINGER, BTN_LEFT)); // still the pen's
    EXPECT_TRUE(vela_pointer_owner_release(&owner, VELA_POINTER_SOURCE_PEN, BTN_RIGHT));
    EXPECT_TRUE(vela_pointer_owner_press(&owner, VELA_POINTER_SOURCE_FINGER, BTN_LEFT));
}

TEST(PointerOwner, IgnoredButtonReleasedAfterTheOwnerChanged)
{
    vela_pointer_owner owner {};
    ASSERT_TRUE(vela_pointer_owner_press(&owner, VELA_POINTER_SOURCE_FINGER, BTN_LEFT));
    ASSERT_FALSE(vela_pointer_owner_press(&owner, VELA_POINTER_SOURCE_MOUSE, BTN_LEFT));
    ASSERT_TRUE(vela_pointer_owner_release(&owner, VELA_POINTER_SOURCE_FINGER, BTN_LEFT));
    ASSERT_TRUE(vela_pointer_owner_press(&owner, VELA_POINTER_SOURCE_MOUSE, BTN_RIGHT));
    // BTN_LEFT was pressed while the finger owned the pointer: its release
    // doesn't end the right button's ownership.
    EXPECT_FALSE(vela_pointer_owner_release(&owner, VELA_POINTER_SOURCE_MOUSE, BTN_LEFT));
    EXPECT_FALSE(vela_pointer_owner_press(&owner, VELA_POINTER_SOURCE_FINGER, BTN_LEFT));
}

TEST(PointerOwner, ResetForgetsTheButtons)
{
    vela_pointer_owner owner {};
    ASSERT_TRUE(vela_pointer_owner_press(&owner, VELA_POINTER_SOURCE_FINGER, BTN_LEFT));
    vela_pointer_owner_reset(&owner);
    EXPECT_TRUE(vela_pointer_owner_press(&owner, VELA_POINTER_SOURCE_MOUSE, BTN_LEFT));
}

TEST(PointerOwner, RepeatedPressChangesNothing)
{
    vela_pointer_owner owner {};
    ASSERT_TRUE(vela_pointer_owner_press(&owner, VELA_POINTER_SOURCE_PEN, BTN_RIGHT));
    EXPECT_TRUE(vela_pointer_owner_press(&owner, VELA_POINTER_SOURCE_PEN, BTN_RIGHT));
    EXPECT_EQ(owner.count, 1);
    EXPECT_TRUE(vela_pointer_owner_release(&owner, VELA_POINTER_SOURCE_PEN, BTN_RIGHT));
    EXPECT_EQ(owner.count, 0);
}

TEST(PointerOwner, NoMoreButtonsThanItTracks)
{
    vela_pointer_owner owner {};
    for (uint32_t i = 0; i < VELA_POINTER_OWNER_BUTTONS; ++i) {
        ASSERT_TRUE(vela_pointer_owner_press(&owner, VELA_POINTER_SOURCE_MOUSE, BTN_MOUSE + i));
    }
    EXPECT_FALSE(vela_pointer_owner_press(&owner, VELA_POINTER_SOURCE_MOUSE, BTN_MOUSE + VELA_POINTER_OWNER_BUTTONS));
    EXPECT_FALSE(vela_pointer_owner_release(&owner, VELA_POINTER_SOURCE_MOUSE, BTN_MOUSE + VELA_POINTER_OWNER_BUTTONS));
    EXPECT_EQ(owner.count, VELA_POINTER_OWNER_BUTTONS);
}

// ---------------------------------------------------- the emulated press --

TEST(EmulatedPress, TapIsDecidedAtTouchUp)
{
    auto s = settings();
    vela_touch_press press;
    EXPECT_EQ(vela_touch_press_begin(&press, 100, 100, 1000, false), VELA_TOUCH_PRESS_ACTION_NONE);
    EXPECT_EQ(vela_touch_press_move(&press, 104, 103, &s), VELA_TOUCH_PRESS_ACTION_NONE); // within the tolerance
    EXPECT_EQ(vela_touch_press_tick(&press, 1200, &s), VELA_TOUCH_PRESS_ACTION_NONE);
    EXPECT_EQ(vela_touch_press_end(&press), VELA_TOUCH_PRESS_ACTION_TAP);
    EXPECT_EQ(press.state, VELA_TOUCH_PRESS_TAP);
    EXPECT_TRUE(vela_touch_press_finished(&press));
}

TEST(EmulatedPress, MovingPastTheToleranceIsADrag)
{
    auto s = settings();
    vela_touch_press press;
    vela_touch_press_begin(&press, 100, 100, 1000, false);
    EXPECT_EQ(vela_touch_press_move(&press, 109, 100, &s), VELA_TOUCH_PRESS_ACTION_PRESS);
    EXPECT_EQ(press.state, VELA_TOUCH_PRESS_PRESSED);
    EXPECT_EQ(vela_touch_press_tick(&press, 2000, &s), VELA_TOUCH_PRESS_ACTION_NONE); // no hold once dragging
    EXPECT_EQ(vela_touch_press_end(&press), VELA_TOUCH_PRESS_ACTION_RELEASE);
    EXPECT_EQ(press.state, VELA_TOUCH_PRESS_RELEASED);
}

TEST(EmulatedPress, HoldThenLiftIsARightClick)
{
    auto s = settings();
    vela_touch_press press;
    vela_touch_press_begin(&press, 100, 100, 1000, false);
    uint32_t when = 0;
    ASSERT_TRUE(vela_touch_press_deadline(&press, &s, &when));
    EXPECT_EQ(when, 1500u);
    EXPECT_EQ(vela_touch_press_tick(&press, 1499, &s), VELA_TOUCH_PRESS_ACTION_NONE);
    EXPECT_EQ(vela_touch_press_tick(&press, 1500, &s), VELA_TOUCH_PRESS_ACTION_HELD);
    EXPECT_FALSE(vela_touch_press_deadline(&press, &s, &when));
    // Once held, moving changes nothing: nothing is sent until the lift.
    EXPECT_EQ(vela_touch_press_move(&press, 160, 100, &s), VELA_TOUCH_PRESS_ACTION_NONE);
    EXPECT_EQ(press.state, VELA_TOUCH_PRESS_HELD);
    EXPECT_EQ(vela_touch_press_end(&press), VELA_TOUCH_PRESS_ACTION_RIGHT_CLICK);
    EXPECT_EQ(press.state, VELA_TOUCH_PRESS_RIGHT_CLICK);
}

TEST(EmulatedPress, LongerHoldTimeFromTheSettings)
{
    auto s = settings();
    s.hold_ms = 1200;
    vela_touch_press press;
    vela_touch_press_begin(&press, 0, 0, 0, false);
    EXPECT_EQ(vela_touch_press_tick(&press, 600, &s), VELA_TOUCH_PRESS_ACTION_NONE);
    EXPECT_EQ(vela_touch_press_tick(&press, 1200, &s), VELA_TOUCH_PRESS_ACTION_HELD);
}

TEST(EmulatedPress, WithoutHoldThePressComesAfterTheWait)
{
    auto s = settings(false);
    vela_touch_press press;
    vela_touch_press_begin(&press, 100, 100, 1000, false);
    uint32_t when = 0;
    ASSERT_TRUE(vela_touch_press_deadline(&press, &s, &when));
    EXPECT_EQ(when, 1000u + VELA_TOUCH_WAIT_MS);
    EXPECT_EQ(vela_touch_press_tick(&press, 1039, &s), VELA_TOUCH_PRESS_ACTION_NONE);
    EXPECT_EQ(vela_touch_press_tick(&press, 1040, &s), VELA_TOUCH_PRESS_ACTION_PRESS);
    EXPECT_EQ(vela_touch_press_end(&press), VELA_TOUCH_PRESS_ACTION_RELEASE);
}

TEST(EmulatedPress, WithoutHoldAQuickTapIsStillATap)
{
    auto s = settings(false);
    vela_touch_press press;
    vela_touch_press_begin(&press, 100, 100, 1000, false);
    EXPECT_EQ(vela_touch_press_tick(&press, 1020, &s), VELA_TOUCH_PRESS_ACTION_NONE); // lifted within the wait
    EXPECT_EQ(vela_touch_press_end(&press), VELA_TOUCH_PRESS_ACTION_TAP);
}

TEST(EmulatedPress, ConstraintPressesAtOnce)
{
    vela_touch_press press;
    EXPECT_EQ(vela_touch_press_begin(&press, 10, 10, 5, true), VELA_TOUCH_PRESS_ACTION_PRESS);
    EXPECT_EQ(press.state, VELA_TOUCH_PRESS_PRESSED);
}

TEST(EmulatedPress, ClockWrapping)
{
    auto s = settings();
    vela_touch_press press;
    vela_touch_press_begin(&press, 0, 0, UINT32_MAX - 100, false);
    EXPECT_EQ(vela_touch_press_tick(&press, 200, &s), VELA_TOUCH_PRESS_ACTION_NONE);
    EXPECT_EQ(vela_touch_press_tick(&press, 399, &s), VELA_TOUCH_PRESS_ACTION_HELD);
    // An event stamped before the press doesn't complete the hold.
    vela_touch_press_begin(&press, 0, 0, 1000, false);
    EXPECT_EQ(vela_touch_press_tick(&press, 999, &s), VELA_TOUCH_PRESS_ACTION_NONE);
}

TEST(EmulatedPress, DeviceCancel)
{
    vela_touch_press press;
    vela_touch_press_begin(&press, 0, 0, 0, false);
    EXPECT_EQ(vela_touch_press_device_cancel(&press), VELA_TOUCH_PRESS_ACTION_NONE);
    EXPECT_EQ(press.state, VELA_TOUCH_PRESS_CANCELLED);
    vela_touch_press_begin(&press, 0, 0, 0, true);
    // Palm rejection after the button is down can only release it.
    EXPECT_EQ(vela_touch_press_device_cancel(&press), VELA_TOUCH_PRESS_ACTION_RELEASE);
    EXPECT_EQ(press.state, VELA_TOUCH_PRESS_RELEASED);
    // Decided already: nothing more.
    EXPECT_EQ(vela_touch_press_device_cancel(&press), VELA_TOUCH_PRESS_ACTION_NONE);
    EXPECT_EQ(press.state, VELA_TOUCH_PRESS_RELEASED);
}

TEST(EmulatedPress, TakeBackLeavesWithoutARelease)
{
    auto s = settings();
    vela_touch_press press;
    vela_touch_press_begin(&press, 0, 0, 0, false);
    EXPECT_EQ(vela_touch_press_take_back(&press), VELA_TOUCH_PRESS_ACTION_NONE);
    EXPECT_EQ(press.state, VELA_TOUCH_PRESS_CANCELLED);
    vela_touch_press_begin(&press, 0, 0, 0, false);
    vela_touch_press_tick(&press, 600, &s);
    ASSERT_EQ(press.state, VELA_TOUCH_PRESS_HELD);
    EXPECT_EQ(vela_touch_press_take_back(&press), VELA_TOUCH_PRESS_ACTION_NONE);
    vela_touch_press_begin(&press, 0, 0, 0, true);
    EXPECT_EQ(vela_touch_press_take_back(&press), VELA_TOUCH_PRESS_ACTION_LEAVE);
    EXPECT_TRUE(vela_touch_press_finished(&press));
    // Nothing more after the end.
    EXPECT_EQ(vela_touch_press_end(&press), VELA_TOUCH_PRESS_ACTION_NONE);
    EXPECT_EQ(vela_touch_press_move(&press, 100, 100, &s), VELA_TOUCH_PRESS_ACTION_NONE);
}

TEST(EmulatedPress, PairableUntilDecidedByItsTime)
{
    vela_touch_settings s = settings();
    vela_touch_press press;
    vela_touch_press_begin(&press, 100, 100, 1000, false);
    EXPECT_TRUE(vela_touch_press_pairable(&press, 1000 + VELA_TOUCH_HOLD_MS - 1, &s));
    // The timer late: the time says the hold is complete.
    EXPECT_FALSE(vela_touch_press_pairable(&press, 1000 + VELA_TOUCH_HOLD_MS, &s));
    EXPECT_TRUE(vela_touch_press_pairable(&press, 990, &s)); // a time before the press
    // Without hold: within the short wait only.
    vela_touch_settings off = settings(false);
    EXPECT_TRUE(vela_touch_press_pairable(&press, 1000 + VELA_TOUCH_WAIT_MS - 1, &off));
    EXPECT_FALSE(vela_touch_press_pairable(&press, 1000 + VELA_TOUCH_WAIT_MS, &off));
    // Once decided, never.
    vela_touch_press_tick(&press, 1000 + VELA_TOUCH_HOLD_MS, &s);
    ASSERT_EQ(press.state, VELA_TOUCH_PRESS_HELD);
    EXPECT_FALSE(vela_touch_press_pairable(&press, 1001, &s));
}

// ------------------------------------------------- two fingers at once --

TEST(TwoFingers, TapIsARightClick)
{
    auto s = settings();
    vela_pair pair;
    vela_pair_begin(&pair, 1000, 100, 100, 140, 100);
    EXPECT_FALSE(vela_pair_end(&pair, 1150, &s));
    EXPECT_TRUE(vela_pair_end(&pair, 1160, &s));
    EXPECT_EQ(pair.state, VELA_PAIR_DONE);
}

// Only the hold time counts, from the first finger down to the last finger
// up: the second finger is not timed against the first (the tester's 2-in-1).
TEST(TwoFingers, LiftedJustBeforeTheHoldTimeIsATap)
{
    auto s = settings();
    vela_pair pair;
    vela_pair_begin(&pair, 1000, 100, 100, 140, 100);
    EXPECT_FALSE(vela_pair_end(&pair, 1450, &s));
    EXPECT_TRUE(vela_pair_end(&pair, 1000 + s.hold_ms - 1, &s));
}

TEST(TwoFingers, LiftedAtTheHoldTimeNoTap)
{
    auto s = settings();
    vela_pair pair;
    vela_pair_begin(&pair, 1000, 100, 100, 140, 100);
    EXPECT_FALSE(vela_pair_end(&pair, 1450, &s));
    EXPECT_FALSE(vela_pair_end(&pair, 1000 + s.hold_ms, &s));
}

TEST(TwoFingers, MovingTogetherScrolls)
{
    auto s = settings();
    vela_pair pair;
    vela_pair_begin(&pair, 1000, 100, 100, 140, 100);
    double dx = 0, dy = 0;
    EXPECT_FALSE(vela_pair_move(&pair, 0, 100, 105, 140, 100, &s, &dx, &dy)); // within the tolerance
    EXPECT_TRUE(vela_pair_move(&pair, 0, 100, 120, 140, 100, &s, &dx, &dy));
    EXPECT_EQ(pair.state, VELA_PAIR_SCROLLING);
    EXPECT_DOUBLE_EQ(dy, 10.0); // the midpoint moved from 100 to 110
    EXPECT_TRUE(vela_pair_move(&pair, 1, 140, 120, 100, 120, &s, &dx, &dy));
    EXPECT_DOUBLE_EQ(dy, 10.0);
    EXPECT_DOUBLE_EQ(dx, 0.0);
    EXPECT_FALSE(vela_pair_end(&pair, 1300, &s)); // a scroll is not a tap
    EXPECT_EQ(pair.state, VELA_PAIR_DONE);
    EXPECT_FALSE(vela_pair_move(&pair, 1, 140, 200, 100, 120, &s, &dx, &dy));
}

TEST(TwoFingers, OneFingerLeftMovingIsNoTap)
{
    auto s = settings();
    vela_pair pair;
    vela_pair_begin(&pair, 1000, 100, 100, 140, 100);
    vela_pair_end(&pair, 1100, &s);
    double dx = 0, dy = 0;
    EXPECT_FALSE(vela_pair_move(&pair, 1, 140, 150, 0, 0, &s, &dx, &dy));
    EXPECT_FALSE(vela_pair_end(&pair, 1150, &s));
}

TEST(TwoFingers, Cancel)
{
    auto s = settings();
    vela_pair pair;
    vela_pair_begin(&pair, 1000, 100, 100, 140, 100);
    double dx = 0, dy = 0;
    vela_pair_move(&pair, 0, 100, 140, 140, 140, &s, &dx, &dy);
    EXPECT_TRUE(vela_pair_cancel(&pair));
    EXPECT_FALSE(vela_pair_cancel(&pair));
}

// ------------------------------------------------------------ double tap --

TEST(DoubleTap, TimeAndDistance)
{
    auto s = settings();
    EXPECT_TRUE(vela_touch_double_tap(1000, 100, 100, 1400, 110, 105, &s));
    EXPECT_FALSE(vela_touch_double_tap(1000, 100, 100, 1600, 100, 100, &s));
    EXPECT_FALSE(vela_touch_double_tap(1000, 100, 100, 1200, 120, 100, &s)); // 20 > 16
}

// ------------------------------------------------------------------ ring --

TEST(Ring, HiddenDuringATapThenGrowsToTheHold)
{
    EXPECT_LT(vela_touch_ring_progress(0, 500), 0);
    EXPECT_LT(vela_touch_ring_progress(149, 500), 0);
    EXPECT_DOUBLE_EQ(vela_touch_ring_progress(150, 500), 0.0);
    EXPECT_DOUBLE_EQ(vela_touch_ring_progress(325, 500), 0.5);
    EXPECT_DOUBLE_EQ(vela_touch_ring_progress(500, 500), 1.0);
    EXPECT_DOUBLE_EQ(vela_touch_ring_progress(2000, 500), 1.0);
}

TEST(Ring, AShortHoldWaitsAThird)
{
    EXPECT_LT(vela_touch_ring_progress(99, 300), 0);
    EXPECT_DOUBLE_EQ(vela_touch_ring_progress(100, 300), 0.0);
    EXPECT_DOUBLE_EQ(vela_touch_ring_progress(200, 300), 0.5);
}
