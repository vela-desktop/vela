// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

extern "C" {
#include "supervisor_monitor.h"
}

#include <gtest/gtest.h>

#include <cstring>

namespace {

constexpr int64_t kSec = VELA_MONITOR_NS_PER_SEC;

struct vela_process_resources steady_resources()
{
    struct vela_process_resources r { };
    r.fds = 40;
    r.sync_file = 4;
    r.dmabuf = 8;
    r.eventfd = 4;
    r.sockets = 12;
    r.nofile = 1024;
    r.rss_kib = 80000;
    r.state = 'S';
    return r;
}

} // namespace

TEST(SupervisorMonitor, EmitsBaselineAndBacksOffWhenSteady)
{
    const int64_t t0 = 100 * kSec;
    struct vela_supervisor_monitor monitor { };
    vela_supervisor_monitor_init(&monitor, t0);

    const auto r = steady_resources();
    struct vela_resource_sample sample { };

    // First sample at startup is always emitted immediately; stays fast during warmup.
    EXPECT_TRUE(vela_supervisor_monitor_record(&monitor, t0, &r, &sample));
    EXPECT_EQ(sample.elapsed_s, 0u);
    EXPECT_TRUE(sample.emitted);
    EXPECT_EQ(vela_supervisor_monitor_next_delay_ns(&monitor), 2 * kSec);

    // Steady samples within the 15 s warmup stay at 2 s cadence without emitting.
    for (int64_t s = 2; s < 15; s += 2) {
        EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, t0 + s * kSec, &r, &sample));
        EXPECT_FALSE(sample.emitted);
        EXPECT_EQ(vela_supervisor_monitor_next_delay_ns(&monitor), 2 * kSec);
    }

    // Past warmup, sampling backs off 2 s -> 5 s -> 10 s -> 30 s and stays capped at 30 s.
    int64_t t = t0 + 16 * kSec;
    EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, t, &r, nullptr));
    EXPECT_EQ(vela_supervisor_monitor_next_delay_ns(&monitor), 5 * kSec);

    t += 5 * kSec;
    EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, t, &r, nullptr));
    EXPECT_EQ(vela_supervisor_monitor_next_delay_ns(&monitor), 10 * kSec);

    t += 10 * kSec;
    EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, t, &r, nullptr));
    EXPECT_EQ(vela_supervisor_monitor_next_delay_ns(&monitor), 30 * kSec);

    t += 30 * kSec;
    EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, t, &r, nullptr));
    EXPECT_EQ(vela_supervisor_monitor_next_delay_ns(&monitor), 30 * kSec);
}

TEST(SupervisorMonitor, EmitsHeartbeatWithoutResettingSteadyCadence)
{
    const int64_t t0 = 10 * kSec;
    struct vela_supervisor_monitor monitor { };
    vela_supervisor_monitor_init(&monitor, t0);
    const auto r = steady_resources();

    EXPECT_TRUE(vela_supervisor_monitor_record(&monitor, t0, &r, nullptr));

    // Step through backoff to reach 30 s steady cadence.
    int64_t t = t0 + 16 * kSec;
    EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, t, &r, nullptr));
    t += 5 * kSec;
    EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, t, &r, nullptr));
    t += 10 * kSec;
    EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, t, &r, nullptr));
    ASSERT_EQ(vela_supervisor_monitor_next_delay_ns(&monitor), 30 * kSec);

    // Still quiet before the 300 s heartbeat.
    EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, t0 + 299 * kSec, &r, nullptr));
    EXPECT_EQ(vela_supervisor_monitor_next_delay_ns(&monitor), 30 * kSec);

    // At 300 s since last emit, emit heartbeat while keeping 30 s steady cadence.
    struct vela_resource_sample heartbeat { };
    EXPECT_TRUE(vela_supervisor_monitor_record(&monitor, t0 + 300 * kSec, &r, &heartbeat));
    EXPECT_EQ(heartbeat.elapsed_s, 300u);
    EXPECT_EQ(vela_supervisor_monitor_next_delay_ns(&monitor), 30 * kSec);

    // Quiet again until the next 300 s heartbeat.
    EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, t0 + 330 * kSec, &r, nullptr));
    EXPECT_TRUE(vela_supervisor_monitor_record(&monitor, t0 + 600 * kSec, &r, nullptr));
}

TEST(SupervisorMonitor, DetectsCumulativeSlowDriftAndDropsToFastCadence)
{
    const int64_t t0 = 0;
    struct vela_supervisor_monitor monitor { };
    vela_supervisor_monitor_init(&monitor, t0);
    auto r = steady_resources();

    EXPECT_TRUE(vela_supervisor_monitor_record(&monitor, t0, &r, nullptr));

    // Reach 30 s cadence first.
    EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, 20 * kSec, &r, nullptr));
    EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, 25 * kSec, &r, nullptr));
    EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, 35 * kSec, &r, nullptr));
    ASSERT_EQ(vela_supervisor_monitor_next_delay_ns(&monitor), 30 * kSec);

    // Add 1 FD per sample: cumulative drift below 32 stays silent; at +32 it
    // emits immediately and drops cadence back to 2 s.
    int64_t t = 65 * kSec;
    for (unsigned i = 1; i < VELA_MONITOR_DELTA_FDS; ++i) {
        r.fds = 40 + i;
        EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, t, &r, nullptr)) << "i=" << i;
        t += 5 * kSec;
    }
    r.fds = 40 + VELA_MONITOR_DELTA_FDS;
    EXPECT_TRUE(vela_supervisor_monitor_record(&monitor, t, &r, nullptr));
    EXPECT_EQ(vela_supervisor_monitor_next_delay_ns(&monitor), 2 * kSec);
}

TEST(SupervisorMonitor, DetectsIndividualMetricDriftsAndNofileChanges)
{
    const auto check_drift = [](auto mutate) {
        struct vela_supervisor_monitor monitor { };
        vela_supervisor_monitor_init(&monitor, 0);
        auto r = steady_resources();
        EXPECT_TRUE(vela_supervisor_monitor_record(&monitor, 0, &r, nullptr));
        // Reach steady backoff.
        EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, 20 * kSec, &r, nullptr));
        EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, 25 * kSec, &r, nullptr));
        EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, 35 * kSec, &r, nullptr));
        ASSERT_EQ(vela_supervisor_monitor_next_delay_ns(&monitor), 30 * kSec);

        mutate(r);
        EXPECT_TRUE(vela_supervisor_monitor_record(&monitor, 65 * kSec, &r, nullptr));
        EXPECT_EQ(vela_supervisor_monitor_next_delay_ns(&monitor), 2 * kSec);
    };

    check_drift([](auto &r) { r.sync_file += VELA_MONITOR_DELTA_SYNC_FILE; });
    check_drift([](auto &r) { r.dmabuf += VELA_MONITOR_DELTA_DMABUF; });
    check_drift([](auto &r) { r.eventfd += VELA_MONITOR_DELTA_EVENTFD; });
    check_drift([](auto &r) { r.sockets += VELA_MONITOR_DELTA_SOCKETS; });
    check_drift([](auto &r) { r.rss_kib += VELA_MONITOR_DELTA_RSS_KIB; });
    check_drift([](auto &r) { r.nofile = 4096; });
}

TEST(SupervisorMonitor, FdPressureTightensThresholdsAndStaysFast)
{
    struct vela_supervisor_monitor monitor { };
    vela_supervisor_monitor_init(&monitor, 0);
    auto r = steady_resources();
    r.nofile = 1024;
    r.fds = 500; // below half

    EXPECT_TRUE(vela_supervisor_monitor_record(&monitor, 0, &r, nullptr));
    EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, 20 * kSec, &r, nullptr));
    EXPECT_EQ(vela_supervisor_monitor_next_delay_ns(&monitor), 5 * kSec);

    // Crossing 50% of nofile emits immediately even if delta < 32, and stays at 2 s.
    r.fds = 512;
    EXPECT_TRUE(vela_supervisor_monitor_record(&monitor, 25 * kSec, &r, nullptr));
    EXPECT_EQ(vela_supervisor_monitor_next_delay_ns(&monitor), 2 * kSec);

    // While under pressure, cadence stays 2 s even with zero change.
    EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, 27 * kSec, &r, nullptr));
    EXPECT_EQ(vela_supervisor_monitor_next_delay_ns(&monitor), 2 * kSec);

    // Smaller FD delta (+8) and sync_file delta (+4) emit immediately under pressure.
    r.fds = 520;
    EXPECT_TRUE(vela_supervisor_monitor_record(&monitor, 29 * kSec, &r, nullptr));
    r.sync_file += VELA_MONITOR_DELTA_SYNC_FILE_PRESSURE;
    EXPECT_TRUE(vela_supervisor_monitor_record(&monitor, 31 * kSec, &r, nullptr));

    // Leaving pressure emits recovery sample and resets to fast before backing off.
    r.fds = 500;
    EXPECT_TRUE(vela_supervisor_monitor_record(&monitor, 33 * kSec, &r, nullptr));
    EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, 35 * kSec, &r, nullptr));
    EXPECT_EQ(vela_supervisor_monitor_next_delay_ns(&monitor), 5 * kSec);
}

TEST(SupervisorMonitor, StalledStateEmitsBoundedBurstThenBacksOffAndEmitsRecovery)
{
    EXPECT_TRUE(vela_process_state_stalled('T'));
    EXPECT_TRUE(vela_process_state_stalled('t'));
    EXPECT_TRUE(vela_process_state_stalled('D'));
    EXPECT_FALSE(vela_process_state_stalled('R'));
    EXPECT_FALSE(vela_process_state_stalled('S'));
    EXPECT_FALSE(vela_process_state_stalled('\0'));

    struct vela_supervisor_monitor monitor { };
    vela_supervisor_monitor_init(&monitor, 0);
    auto r = steady_resources();

    EXPECT_TRUE(vela_supervisor_monitor_record(&monitor, 0, &r, nullptr));

    // Enter stopped state past warmup: emits VELA_MONITOR_STALLED_FAST_EMITS times at 2 s.
    r.state = 'T';
    int64_t t = 20 * kSec;
    for (int i = 0; i < VELA_MONITOR_STALLED_FAST_EMITS; ++i) {
        EXPECT_TRUE(vela_supervisor_monitor_record(&monitor, t, &r, nullptr)) << "burst " << i;
        if (i + 1 < VELA_MONITOR_STALLED_FAST_EMITS) {
            EXPECT_EQ(vela_supervisor_monitor_next_delay_ns(&monitor), 2 * kSec);
        } else {
            EXPECT_EQ(vela_supervisor_monitor_next_delay_ns(&monitor), 5 * kSec);
        }
        t += vela_supervisor_monitor_next_delay_ns(&monitor);
    }

    // Remaining stopped without drift backs off instead of flooding the log.
    EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, t, &r, nullptr));
    EXPECT_EQ(vela_supervisor_monitor_next_delay_ns(&monitor), 10 * kSec);
    t += 10 * kSec;
    EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, t, &r, nullptr));
    EXPECT_EQ(vela_supervisor_monitor_next_delay_ns(&monitor), 30 * kSec);

    // Resuming emits recovery sample and re-arms burst if stalled again later.
    r.state = 'S';
    t += 30 * kSec;
    EXPECT_TRUE(vela_supervisor_monitor_record(&monitor, t, &r, nullptr));
    EXPECT_EQ(vela_supervisor_monitor_next_delay_ns(&monitor), 2 * kSec);

    r.state = 'D';
    t += 2 * kSec;
    EXPECT_TRUE(vela_supervisor_monitor_record(&monitor, t, &r, nullptr));
}

TEST(SupervisorMonitor, FlushesOnlyTrailingUnemittedSamplesInChronologicalOrder)
{
    struct vela_supervisor_monitor monitor { };
    vela_supervisor_monitor_init(&monitor, 0);
    auto r = steady_resources();

    // Baseline emitted at t=0.
    EXPECT_TRUE(vela_supervisor_monitor_record(&monitor, 0, &r, nullptr));
    // Two quiet samples at t=2, t=4.
    r.fds = 41;
    EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, 2 * kSec, &r, nullptr));
    r.fds = 42;
    EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, 4 * kSec, &r, nullptr));
    // Drift sample emitted at t=6.
    r.fds = 80;
    EXPECT_TRUE(vela_supervisor_monitor_record(&monitor, 6 * kSec, &r, nullptr));
    // Three trailing quiet samples at t=8, t=10, t=12.
    r.fds = 81;
    EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, 8 * kSec, &r, nullptr));
    r.fds = 82;
    EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, 10 * kSec, &r, nullptr));
    r.fds = 83;
    EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, 12 * kSec, &r, nullptr));

    // Only t=8, t=10, t=12 (strictly after the last emit at t=6) are flushed.
    struct vela_resource_sample flushed[VELA_MONITOR_RING_CAPACITY] {};
    const size_t n = vela_supervisor_monitor_take_unemitted(&monitor, flushed, VELA_MONITOR_RING_CAPACITY);
    ASSERT_EQ(n, 3u);
    EXPECT_EQ(flushed[0].elapsed_s, 8u);
    EXPECT_EQ(flushed[0].resources.fds, 81u);
    EXPECT_EQ(flushed[1].elapsed_s, 10u);
    EXPECT_EQ(flushed[1].resources.fds, 82u);
    EXPECT_EQ(flushed[2].elapsed_s, 12u);
    EXPECT_EQ(flushed[2].resources.fds, 83u);

    // Calling again returns nothing (already marked emitted).
    EXPECT_EQ(vela_supervisor_monitor_take_unemitted(&monitor, flushed, VELA_MONITOR_RING_CAPACITY), 0u);
}

TEST(SupervisorMonitor, RingWrapAroundKeepsNewestTrailingSamples)
{
    struct vela_supervisor_monitor monitor { };
    vela_supervisor_monitor_init(&monitor, 0);
    auto r = steady_resources();

    EXPECT_TRUE(vela_supervisor_monitor_record(&monitor, 0, &r, nullptr));

    // Record more quiet samples than ring capacity before heartbeat (2 s apart -> 40 * 2 = 80 s < 300 s).
    const size_t total = VELA_MONITOR_RING_CAPACITY + 8;
    for (size_t i = 1; i <= total; ++i) {
        r.fds = 40 + (unsigned)(i % 10);
        EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, (int64_t)(i * 2) * kSec, &r, nullptr));
    }

    // Request a smaller buffer than the ring: must return the newest 4 in order.
    struct vela_resource_sample small[4] {};
    const size_t got = vela_supervisor_monitor_take_unemitted(&monitor, small, 4);
    ASSERT_EQ(got, 4u);
    EXPECT_EQ(small[0].elapsed_s, (total - 3) * 2);
    EXPECT_EQ(small[1].elapsed_s, (total - 2) * 2);
    EXPECT_EQ(small[2].elapsed_s, (total - 1) * 2);
    EXPECT_EQ(small[3].elapsed_s, total * 2);
}

TEST(SupervisorMonitor, HandlesNonMonotonicTimestampsAndZeroNofileSafely)
{
    struct vela_supervisor_monitor monitor { };
    vela_supervisor_monitor_init(&monitor, 50 * kSec);
    auto r = steady_resources();
    r.nofile = 0;

    struct vela_resource_sample sample { };
    EXPECT_TRUE(vela_supervisor_monitor_record(&monitor, 40 * kSec, &r, &sample));
    EXPECT_EQ(sample.elapsed_s, 0u);
    EXPECT_FALSE(vela_supervisor_monitor_record(&monitor, 45 * kSec, &r, &sample));
    EXPECT_EQ(sample.elapsed_s, 0u);
}

TEST(SupervisorMonitor, FormatsTheRecordWithTheProcessState)
{
    struct vela_resource_sample sample { };
    sample.elapsed_s = 42;
    sample.resources = steady_resources();
    sample.resources.state = 'T';
    char line[256];
    size_t length = vela_resource_sample_format(line, sizeof(line), 1234, &sample);
    EXPECT_STREQ(line,
        "vela-supervise: resources pid=1234 elapsed_s=42 fds=40 sync_file=4 dmabuf=8 eventfd=4 "
        "sockets=12 nofile=1024 rss_kib=80000 state=T\n");
    EXPECT_EQ(length, strlen(line));
}

TEST(SupervisorMonitor, FormatsTheRecordWithoutAnUnknownOrInvalidState)
{
    struct vela_resource_sample sample { };
    sample.resources = steady_resources();
    char line[256];
    for (char state : { '\0', '?', ' ', '=' }) {
        sample.resources.state = state;
        size_t length = vela_resource_sample_format(line, sizeof(line), 7, &sample);
        EXPECT_EQ(length, strlen(line));
        EXPECT_EQ(strstr(line, "state="), nullptr) << line;
        EXPECT_STREQ(line + length - strlen("rss_kib=80000\n"), "rss_kib=80000\n");
    }
}

TEST(SupervisorMonitor, FormatTruncatesWithinTheBuffer)
{
    struct vela_resource_sample sample { };
    sample.resources = steady_resources();
    char line[16];
    memset(line, 'x', sizeof(line));
    EXPECT_EQ(vela_resource_sample_format(line, sizeof(line), 7, &sample), sizeof(line) - 1);
    EXPECT_EQ(line[sizeof(line) - 1], '\0');
    EXPECT_EQ(vela_resource_sample_format(nullptr, 8, 7, &sample), 0u);
    EXPECT_EQ(vela_resource_sample_format(line, 0, 7, &sample), 0u);
}
