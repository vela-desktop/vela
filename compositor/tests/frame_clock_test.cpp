// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The frame clock (frame_clock.h, docs/renderer.md §4): the vblank grid, the
// late latching plan, the cost, the margin growing and shrinking, the learned
// output latency.

extern "C" {
#include "frame_clock.h"
}

#include <gtest/gtest.h>

#include <algorithm>

namespace {

constexpr int64_t ms = 1'000'000;
constexpr int64_t second = 1'000'000'000;

int64_t periodFor(int hz)
{
    return int64_t(1e12 / (hz * 1000));
}

// A simulated frame cycle: plan, deliver, the output shows the frame at the
// predicted vblank plus `hostDelay` vblanks (like a host compositor).
struct Simulation {
    vela_frame_clock clock;
    int64_t period;
    int64_t now;
    uint32_t seq = 1;
    int hostDelay = 0;

    explicit Simulation(int hz)
        : period(periodFor(hz))
        , now(10 * second)
    {
        vela_frame_clock_init(&clock);
        vela_frame_clock_set_mode_refresh(&clock, hz * 1000);
        vela_frame_clock_presented(&clock, 0, now, period, 0); // the first presentation: there is a grid
    }

    // One frame; `late`: it arrives one vblank after the predicted one (a slow
    // frame).
    vela_frame_plan frame(int64_t cost = 1 * ms, bool late = false, bool calibrated = true, int64_t phase = 0)
    {
        const vela_frame_plan plan = vela_frame_clock_plan(&clock, now, true);
        vela_frame_clock_committed(&clock, seq, plan.start, plan.present);
        const int64_t shown = plan.deadline + (hostDelay + (late ? 1 : 0)) * period + phase;
        vela_frame_clock_presented(&clock, seq, shown, period, calibrated ? plan.reference_budget - cost : 0);
        vela_frame_clock_add_cost(&clock, shown, cost);
        ++seq;
        now = shown + period / 10; // the next frame is asked for shortly after
        return plan;
    }

    void settle(int64_t cost = 1 * ms)
    {
        for (int i = 0; i < 600; ++i) {
            frame(cost);
        }
    }

    int64_t margin() const { return vela_frame_clock_margin(&clock, now); }
};

} // namespace

TEST(FrameClock, UnknownRefreshIs60Hz)
{
    vela_frame_clock clock;
    vela_frame_clock_init(&clock);
    EXPECT_EQ(vela_frame_clock_period(&clock), 16'666'667);
    vela_frame_clock_set_mode_refresh(&clock, 180'000);
    EXPECT_EQ(vela_frame_clock_period(&clock), periodFor(180));
}

TEST(FrameClock, PresentedPeriodWinsOverMode)
{
    vela_frame_clock clock;
    vela_frame_clock_init(&clock);
    vela_frame_clock_set_mode_refresh(&clock, 60'000);
    vela_frame_clock_presented(&clock, 0, 1 * second, 6'944'444, 0); // 144 Hz from real feedback
    EXPECT_EQ(vela_frame_clock_period(&clock), 6'944'444);
}

TEST(FrameClock, VblankGrid)
{
    vela_frame_clock clock;
    vela_frame_clock_init(&clock);
    const int64_t period = periodFor(60);
    const int64_t t0 = 5 * second;
    EXPECT_EQ(vela_frame_clock_vblank_after(&clock, t0 + 123), t0 + 123); // no grid yet
    vela_frame_clock_presented(&clock, 0, t0, period, 0);
    EXPECT_EQ(vela_frame_clock_vblank_after(&clock, t0 + period / 3), t0 + period);
    EXPECT_EQ(vela_frame_clock_vblank_after(&clock, t0 + period), t0 + 2 * period); // always the next one
    EXPECT_EQ(vela_frame_clock_vblank_after(&clock, t0 + 10 * period + 1), t0 + 11 * period);
}

TEST(FrameClock, PlanWithoutGridDrawsNow)
{
    vela_frame_clock clock;
    vela_frame_clock_init(&clock);
    vela_frame_clock_set_mode_refresh(&clock, 60'000);
    const vela_frame_plan plan = vela_frame_clock_plan(&clock, 2 * second, true);
    EXPECT_EQ(plan.start, 2 * second);
    EXPECT_EQ(plan.deadline, 2 * second + vela_frame_clock_period(&clock));
    EXPECT_EQ(plan.present, plan.deadline);
}

TEST(FrameClock, LateLatchingStartsCostPlusMarginBeforeVblank)
{
    vela_frame_clock clock;
    vela_frame_clock_init(&clock);
    const int64_t period = periodFor(60);
    const int64_t t0 = 5 * second;
    vela_frame_clock_presented(&clock, 0, t0, period, 0);
    vela_frame_clock_add_cost(&clock, t0, 2 * ms);
    const int64_t now = t0 + period / 10;
    const vela_frame_plan plan = vela_frame_clock_plan(&clock, now, true);
    EXPECT_EQ(plan.deadline, t0 + period);
    EXPECT_EQ(plan.start, t0 + period - (2 * ms + 1 * ms)); // cost + base margin
    EXPECT_EQ(plan.present, plan.deadline);
    // Without late latching drawing starts at once, for the same vblank.
    const vela_frame_plan eager = vela_frame_clock_plan(&clock, now, false);
    EXPECT_EQ(eager.start, now);
    EXPECT_EQ(eager.deadline, t0 + period);
}

TEST(FrameClock, CostIsWorstOfLastSecondButAtLeastEightFrames)
{
    vela_frame_clock clock;
    vela_frame_clock_init(&clock);
    vela_frame_clock_add_cost(&clock, 1 * second, 9 * ms); // old and slow
    for (int i = 0; i < 10; ++i) {
        vela_frame_clock_add_cost(&clock, 3 * second + i * ms, 1 * ms);
    }
    EXPECT_EQ(vela_frame_clock_cost(&clock, 3 * second + 20 * ms), 1 * ms); // outside the last second
    vela_frame_clock few;
    vela_frame_clock_init(&few);
    vela_frame_clock_add_cost(&few, 1 * second, 9 * ms);
    for (int i = 0; i < 5; ++i) {
        vela_frame_clock_add_cost(&few, 3 * second + i * ms, 1 * ms);
    }
    EXPECT_EQ(vela_frame_clock_cost(&few, 3 * second + 20 * ms), 9 * ms); // among the last 8: it counts
}

TEST(FrameClock, SoftwareForgetsAnIsolatedStallAfterFourDeliveredFrames)
{
    for (int hz : { 60, 75, 120, 144, 180, 240, 360 }) {
        SCOPED_TRACE(hz);
        for (bool software : { false, true }) {
            Simulation sim(hz);
            sim.clock.software = software;
            const int64_t fast = 625'000;
            const int64_t stall = 39 * ms;
            const int64_t now = sim.now + sim.period / 4;
            vela_frame_clock_add_cost(&sim.clock, now - 4 * sim.period, stall);
            for (int i = 3; i > 0; --i) {
                vela_frame_clock_add_cost(&sim.clock, now - i * sim.period, fast);
            }
            EXPECT_EQ(vela_frame_clock_cost(&sim.clock, now), stall);
            vela_frame_clock_add_cost(&sim.clock, now, fast);
            EXPECT_EQ(vela_frame_clock_cost(&sim.clock, now), software ? fast : stall);
            for (bool latch : { false, true }) {
                const auto plan = vela_frame_clock_plan(&sim.clock, now, latch);
                EXPECT_EQ(plan.deadline, sim.now + (software ? 1 : 2) * sim.period);
            }
            vela_frame_clock_add_cost(&sim.clock, now + sim.period, stall);
            EXPECT_EQ(vela_frame_clock_cost(&sim.clock, now + sim.period), stall);
        }
    }
}

// The budget never exceeds "period − min(0.5 ms, period/4)": right after a
// vblank there is always time for the next one, the rate never halves, at any
// refresh rate and any cost.
TEST(FrameClock, BudgetNeverHalvesTheRefreshRate)
{
    for (int hz : { 60, 75, 120, 144, 165, 180, 240, 360 }) {
        vela_frame_clock clock;
        vela_frame_clock_init(&clock);
        const int64_t period = periodFor(hz);
        const int64_t t0 = 5 * second;
        vela_frame_clock_presented(&clock, 0, t0, period, 0);
        vela_frame_clock_add_cost(&clock, t0, 100 * ms); // a very slow frame
        EXPECT_EQ(vela_frame_clock_budget(&clock, t0), period - std::min<int64_t>(500'000, period / 4)) << hz << " Hz";
        const vela_frame_plan plan = vela_frame_clock_plan(&clock, t0 + 1000, true); // right after the vblank
        EXPECT_EQ(plan.deadline, t0 + period) << hz << " Hz";
        EXPECT_GE(plan.start, t0 + 1000) << hz << " Hz";
    }
}

TEST(FrameClock, OnTimeFramesPredictExactly)
{
    Simulation sim(180);
    for (int i = 0; i < 400; ++i) {
        const vela_frame_plan plan = sim.frame();
        EXPECT_EQ(plan.present, plan.deadline);
    }
    EXPECT_EQ(sim.clock.latency_frames, 0);
    EXPECT_EQ(sim.margin(), ms - sim.period / 25);
}

TEST(FrameClock, WarmupDoesNotGrowTheMargin)
{
    Simulation sim(60);
    sim.frame(1 * ms, true); // late in the first second (allocations, modeset)
    EXPECT_EQ(sim.margin(), 1 * ms);
}

TEST(FrameClock, WarmupDoesNotEarnAReduction)
{
    Simulation sim(360);
    for (int i = 0; i < 360; ++i) {
        EXPECT_EQ(sim.frame().margin, ms);
    }
    sim.settle();
    EXPECT_LT(sim.frame().margin, ms);
    vela_frame_clock_set_base_margin(&sim.clock, 0);
    sim.settle();
    EXPECT_EQ(sim.frame().margin, 0);
}

TEST(FrameClock, StableOutputSamplesLaterForTheSameVblank)
{
    for (int hz : { 60, 75, 120, 144, 165, 180, 240, 360 }) {
        SCOPED_TRACE(hz);
        Simulation adaptive(hz);
        Simulation fixed(hz);
        vela_frame_clock_set_base_margin(&fixed.clock, ms);
        adaptive.settle();
        fixed.settle();
        const auto plan = adaptive.frame();
        const auto reference = fixed.frame();
        EXPECT_EQ(reference.deadline, plan.deadline);
        EXPECT_EQ(reference.present, plan.present);
        EXPECT_EQ(plan.start - reference.start, std::min<int64_t>(250'000, adaptive.period / 25));
        EXPECT_EQ(plan.reference_budget, 2 * ms);
        EXPECT_EQ(fixed.margin(), ms);
        EXPECT_EQ(adaptive.clock.missed_total, 0u);
        // Too late for the original target even if the reduced budget fits.
        int64_t now = plan.deadline + adaptive.period - 1'900'000;
        const auto tight = vela_frame_clock_plan(&adaptive.clock, now, true);
        EXPECT_EQ(tight.deadline, vela_frame_clock_plan(&fixed.clock, now, true).deadline);
        EXPECT_EQ(tight.deadline - tight.start, 2 * ms);
        const auto eager = vela_frame_clock_plan(&adaptive.clock, now, false);
        EXPECT_EQ(eager.start, now);
        EXPECT_EQ(eager.reference_budget, 0);
    }
}

TEST(FrameClock, RequiresFreshCalibratedFramesAndRecoversGradually)
{
    Simulation sim(180);
    sim.settle();
    ASSERT_EQ(sim.margin(), ms - sim.period / 25);
    sim.frame(ms, false, false);
    EXPECT_EQ(sim.margin(), ms);
    for (int i = 0; i < VELA_FRAME_COST_SLOTS - 1; ++i) {
        sim.frame();
    }
    EXPECT_EQ(sim.margin(), ms);
    sim.frame();
    EXPECT_EQ(sim.margin(), 990'000);
    sim.settle();
    // The full 2 ms budget would have left 850 us. Only 100 us is available.
    sim.frame(1'150'000);
    EXPECT_EQ(sim.margin(), 900'000);
    for (int i = 0; i < VELA_FRAME_COST_SLOTS - 1; ++i) {
        sim.frame();
    }
    EXPECT_EQ(sim.margin(), 900'000);
    sim.frame();
    EXPECT_EQ(sim.margin(), 890'000);
}

TEST(FrameClock, StaleAndUnmatchedFeedbackRestoreTheFullMargin)
{
    Simulation sim(180);
    sim.settle();
    ASSERT_EQ(sim.margin(), ms - sim.period / 25);
    EXPECT_EQ(vela_frame_clock_margin(&sim.clock, sim.clock.last_present - 1), ms);
    sim.now += second;
    EXPECT_EQ(sim.margin(), ms);
    auto plan = sim.frame();
    EXPECT_EQ(plan.deadline - plan.start, 2 * ms);
    EXPECT_EQ(plan.margin, ms);
    EXPECT_EQ(sim.margin(), ms);
    sim.settle();
    plan = vela_frame_clock_plan(&sim.clock, sim.now, true);
    vela_frame_clock_committed(&sim.clock, sim.seq, plan.start, plan.present);
    EXPECT_EQ(vela_frame_clock_budget(&sim.clock, sim.now), 2 * ms);
    vela_frame_clock_presented(&sim.clock, sim.seq + VELA_FRAME_PENDING_SLOTS, plan.present, sim.period, ms);
    EXPECT_EQ(vela_frame_clock_margin(&sim.clock, plan.present), ms);
}

TEST(FrameClock, ModeChangesAndDiscardsRequireNewEvidence)
{
    Simulation sim(180);
    sim.settle();
    vela_frame_clock_reset_reduction(&sim.clock);
    sim.frame();
    EXPECT_EQ(sim.margin(), ms);
    sim.settle();
    vela_frame_clock_set_mode_refresh(&sim.clock, 180'000); // same refresh, new mode
    EXPECT_EQ(sim.margin(), ms);
    sim.settle();
    sim.period = periodFor(165); // change in presentation feedback alone
    sim.frame();
    EXPECT_EQ(sim.margin(), ms);
    sim.settle();
    ASSERT_EQ(sim.margin(), ms - sim.period / 25);
    vela_frame_clock_set_mode_refresh(&sim.clock, 60'000);
    EXPECT_EQ(sim.margin(), ms);
}

TEST(FrameClock, ReachingBudgetCapSuppressesReduction)
{
    Simulation sim(360);
    sim.settle(1'250'000);
    ASSERT_EQ(sim.margin(), ms - sim.period / 25);
    sim.frame(1'280'000);
    EXPECT_EQ(sim.margin(), ms);
    int64_t cap = sim.period - 500'000;
    EXPECT_EQ(vela_frame_clock_budget(&sim.clock, sim.now), cap);
    const auto plan = sim.frame();
    EXPECT_EQ(plan.deadline - plan.start, cap);
    EXPECT_EQ(plan.reference_budget, 0);
}

TEST(FrameClock, EarlierPresentationReducesAvailableTime)
{
    Simulation sim(180);
    sim.settle();
    ASSERT_LT(sim.margin(), ms);
    sim.frame(ms, false, true, -400'000);
    EXPECT_EQ(sim.margin(), ms);
}

TEST(FrameClock, OverrunHittingCapStillWidensMargin)
{
    for (bool fixed : { false, true }) {
        Simulation sim(360);
        if (fixed) {
            vela_frame_clock_set_base_margin(&sim.clock, ms);
        }
        sim.settle();
        sim.frame(2'100'000, true);
        EXPECT_EQ(sim.margin(), ms + sim.period / 10);
        EXPECT_EQ(sim.clock.missed_total, 1u);
        for (int i = 0; i < VELA_FRAME_COST_SLOTS; ++i) {
            sim.frame();
        }
        EXPECT_GT(sim.margin(), ms);
        EXPECT_EQ(sim.clock.latency_frames, 0);
    }
}

TEST(FrameClock, MissedVblankGrowsTheMarginThenItDecays)
{
    Simulation sim(60);
    while (sim.now < 12 * second) {
        sim.frame(); // past the warmup second
    }
    sim.frame(1 * ms, true);
    const int64_t grown = sim.margin();
    EXPECT_EQ(grown, 1 * ms + std::max<int64_t>(250'000, sim.period / 10));
    // On time: it goes down by about 0.25 ms per second, to the minimum.
    for (int i = 0; i < 60; ++i) {
        sim.frame();
    }
    EXPECT_LT(sim.margin(), grown);
    EXPECT_NEAR(double(grown - sim.margin()), 250'000.0, 2'000.0);
    while (sim.margin() > 1 * ms) {
        sim.frame();
    }
    EXPECT_EQ(sim.margin(), 1 * ms);
}

// Nested in a compositor adding one vblank (KWin): the margin rises to the
// maximum, then the latency is learned, the margin returns to the minimum and
// predictions become exact again (§4.2, found in S0).
TEST(FrameClock, LearnsTheLatencyOfAHostCompositor)
{
    Simulation sim(60);
    sim.hostDelay = 1;
    for (int i = 0; i < 300; ++i) {
        sim.frame();
    }
    EXPECT_EQ(sim.clock.latency_frames, 1);
    EXPECT_EQ(sim.margin(), 1 * ms);
    const vela_frame_plan plan = sim.frame();
    EXPECT_EQ(plan.present, plan.deadline + sim.period);
}

TEST(FrameClock, StatsAfterTwoSeconds)
{
    Simulation sim(120);
    vela_frame_stats stats {};
    EXPECT_FALSE(vela_frame_clock_take_stats(&sim.clock, sim.now, &stats)); // the start
    const int64_t start = sim.now;
    while (sim.now < start + 2 * second + sim.period) {
        sim.frame();
    }
    ASSERT_TRUE(vela_frame_clock_take_stats(&sim.clock, sim.now, &stats));
    EXPECT_NEAR(stats.fps, 120.0, 2.0);
    EXPECT_EQ(stats.missed, 0);
    EXPECT_NEAR(stats.error_mean_ms, 0.0, 1e-9);
}
