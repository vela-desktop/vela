// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

extern "C" {
#include "diagnostics.h"
}

#include "undervalgrind.h"

#include <gtest/gtest.h>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <sys/eventfd.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

TEST(ProcessResources, CountsDescriptorsAndReturnsToBaseline)
{
    struct vela_process_resources before{}, during{}, after{};
    ASSERT_TRUE(vela_process_resources(getpid(), &before));
    EXPECT_EQ(before.state, 'R');
    int event = eventfd(0, EFD_CLOEXEC);
    int pair[2];
    ASSERT_GE(event, 0);
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair), 0);
    EXPECT_TRUE(vela_process_resources(getpid(), &during));
    EXPECT_EQ(during.fds, before.fds + 3);
    EXPECT_EQ(during.eventfd, before.eventfd + 1);
    EXPECT_EQ(during.sockets, before.sockets + 2);
    struct rlimit limit;
    ASSERT_EQ(getrlimit(RLIMIT_NOFILE, &limit), 0);
    // Valgrind keeps descriptors for itself above the limit it reports.
    if (!VELA_UNDER_VALGRIND()) {
        EXPECT_EQ(during.nofile, limit.rlim_cur);
    }
    EXPECT_GT(during.rss_kib, 0u);
    close(event);
    close(pair[0]);
    close(pair[1]);
    EXPECT_TRUE(vela_process_resources(getpid(), &after));
    EXPECT_EQ(after.fds, before.fds);
}

TEST(ProcessResources, ReportsStoppedStateForFrozenChild)
{
    int ready[2];
    ASSERT_EQ(pipe2(ready, O_CLOEXEC), 0);
    pid_t child = fork();
    if (child < 0) {
        close(ready[0]);
        close(ready[1]);
        FAIL() << "fork failed";
    }
    if (child == 0) {
        close(ready[0]);
        const char byte = 1;
        (void)!write(ready[1], &byte, 1);
        close(ready[1]);
        for (;;) {
            pause();
        }
    }
    close(ready[1]);
    char byte = 0;
    ssize_t n;
    do {
        n = read(ready[0], &byte, 1);
    } while (n < 0 && errno == EINTR);
    close(ready[0]);
    EXPECT_EQ(n, 1);

    struct vela_process_resources sample { };
    int status = 0;
    if (kill(child, SIGSTOP) == 0) {
        pid_t waited;
        do {
            waited = waitpid(child, &status, WUNTRACED);
        } while (waited < 0 && errno == EINTR);
        EXPECT_EQ(waited, child);
        EXPECT_TRUE(WIFSTOPPED(status));
        if (waited == child && WIFSTOPPED(status)) {
            EXPECT_TRUE(vela_process_resources(child, &sample));
            EXPECT_EQ(sample.state, 'T');
        }
    } else {
        ADD_FAILURE() << "kill(SIGSTOP) failed";
    }

    kill(child, SIGKILL);
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) { }
}

TEST(ProcessResources, UnavailableProcessDoesNotProduceInventedData)
{
    struct vela_process_resources sample{};
    sample.fds = 42;
    sample.state = 'R';
    EXPECT_FALSE(vela_process_resources(-1, &sample));
    EXPECT_EQ(sample.fds, 0u);
    EXPECT_EQ(sample.state, '\0');
}
