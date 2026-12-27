// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "wine_recovery.h"

#include <gtest/gtest.h>

namespace {

constexpr int64_t ms = 1000000;
constexpr int64_t deadline = VELA_WINE_EXIT_MS * ms;

TEST(WineRecovery, CoalescesEarlyChangesAndPollsLateChangesPromptly)
{
    EXPECT_EQ(vela_wine_first_poll_ms(deadline - 120 * ms), 12);
    EXPECT_EQ(vela_wine_first_poll_ms(deadline - 245 * ms), 1);
    EXPECT_EQ(vela_wine_first_poll_ms(1), 1);
    EXPECT_EQ(vela_wine_first_poll_ms(0), 0);
    EXPECT_EQ(vela_wine_first_poll_ms(-ms), 0);
}

TEST(WineRecovery, OnlyPendingReadsCanFinishAfterTheDeadline)
{
    EXPECT_FALSE(vela_wine_can_poll(false, 0));
    EXPECT_FALSE(vela_wine_can_poll(false, deadline - 257 * ms));
    EXPECT_TRUE(vela_wine_can_poll(true, 0));
    EXPECT_TRUE(vela_wine_can_poll(true, deadline - 257 * ms));
    EXPECT_FALSE(vela_wine_can_poll(true, deadline - 270 * ms));
}

} // namespace
