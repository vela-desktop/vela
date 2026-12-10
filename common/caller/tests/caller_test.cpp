// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Who may call (caller.h, sandbox.h): sandboxes on a fake /proc, Vela's
// executables, and a pidfd's process and liveness.

extern "C" {
#include "caller.h"
}

#include "privatetemp.h"

#include <gtest/gtest.h>

#include <csignal>
#include <filesystem>
#include <fstream>
#include <string>

#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {

class Sandbox : public testing::Test {
protected:
    fs::path root;
    fs::path proc;
    fs::path host;

    void SetUp() override
    {
        root = vela::test::privateTempDirectory("vela-caller-proc");
        proc = root / "proc";
        host = root / "host";
        fs::create_directories(proc);
        fs::create_directories(host);
    }

    void TearDown() override
    {
        std::error_code ec;
        for (const auto &entry : fs::recursive_directory_iterator(root, ec)) {
            if (entry.is_directory(ec)) {
                chmod(entry.path().c_str(), 0700);
            }
        }
        fs::remove_all(root);
    }

    fs::path process(int pid, const std::string &cgroup = "0::/user.slice/user-1000.slice/session-2.scope\n") const
    {
        fs::path dir = proc / std::to_string(pid);
        fs::create_directories(dir / "root");
        std::ofstream(dir / "cgroup") << cgroup;
        return dir;
    }

    void writeApparmor(int pid, const std::string &label, bool stacked = true) const
    {
        fs::path attr = proc / std::to_string(pid) / "attr";
        if (stacked) {
            fs::create_directories(attr / "apparmor");
            std::ofstream(attr / "apparmor" / "current") << label;
        } else {
            fs::create_directories(attr);
            std::ofstream(attr / "current") << label;
        }
    }
};

} // namespace

TEST_F(Sandbox, FlatpakRegularMissingAndSymlink)
{
    process(100);
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 100, host.c_str()), VELA_SANDBOX_NONE);
    EXPECT_FALSE(vela_caller_sandboxed(proc.c_str(), 100));

    process(200);
    std::ofstream(proc / "200" / "root" / ".flatpak-info") << "[Application]\nname=org.example.App\n";
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 200, host.c_str()), VELA_SANDBOX_FLATPAK);
    EXPECT_TRUE(vela_caller_sandboxed(proc.c_str(), 200));

    // A dangling symlink must fail closed (O_NOFOLLOW -> ELOOP), not be
    // followed into ENOENT as access() would.
    process(201);
    fs::create_symlink("/nonexistent", proc / "201" / "root" / ".flatpak-info");
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 201, host.c_str()), VELA_SANDBOX_UNKNOWN);
    EXPECT_TRUE(vela_caller_sandboxed(proc.c_str(), 201));

    // A self-referential symlink also fails closed.
    process(202);
    fs::create_symlink(".flatpak-info", proc / "202" / "root" / ".flatpak-info");
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 202, host.c_str()), VELA_SANDBOX_UNKNOWN);
    EXPECT_TRUE(vela_caller_sandboxed(proc.c_str(), 202));
}

TEST_F(Sandbox, StrictAndDevmodeSnapApparmorLabels)
{
    process(300);
    writeApparmor(300, "snap.foo.bar (enforce)\n");
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 300, host.c_str()), VELA_SANDBOX_SNAP);
    EXPECT_TRUE(vela_caller_sandboxed(proc.c_str(), 300));

    process(301);
    writeApparmor(301, "snap.foo.bar (complain)\n");
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 301, host.c_str()), VELA_SANDBOX_SNAP);
    EXPECT_TRUE(vela_caller_sandboxed(proc.c_str(), 301));

    // Legacy attr/current fallback (kernels before 5.8).
    process(302);
    writeApparmor(302, "snap.chromium.chromium (enforce)\n", false);
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 302, host.c_str()), VELA_SANDBOX_SNAP);
    EXPECT_TRUE(vela_caller_sandboxed(proc.c_str(), 302));

    // Non-snap labels (unconfined, snapd helpers, SELinux) stay unsandboxed.
    process(303);
    writeApparmor(303, "unconfined\n");
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 303, host.c_str()), VELA_SANDBOX_NONE);
    EXPECT_FALSE(vela_caller_sandboxed(proc.c_str(), 303));

    process(304);
    writeApparmor(304, "snap-update-ns.firefox (enforce)\n");
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 304, host.c_str()), VELA_SANDBOX_NONE);
    EXPECT_FALSE(vela_caller_sandboxed(proc.c_str(), 304));

    process(305);
    writeApparmor(305, "unconfined_u:unconfined_r:unconfined_t:s0-s0:c0.c1023", false);
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 305, host.c_str()), VELA_SANDBOX_NONE);
    EXPECT_FALSE(vela_caller_sandboxed(proc.c_str(), 305));
}

TEST_F(Sandbox, ClassicSnapAndChildrenNotFalselySandboxed)
{
    // A classic snap (or any process started from a classic-snap terminal or
    // IDE) lives in a snap.* systemd scope but keeps the host root and an
    // unconfined AppArmor label.
    process(400, "0::/user.slice/user-1000.slice/user@1000.service/app.slice/snap.code.code-123.scope\n");
    writeApparmor(400, "unconfined\n");
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 400, host.c_str()), VELA_SANDBOX_NONE);
    EXPECT_FALSE(vela_caller_sandboxed(proc.c_str(), 400));

    // Same without AppArmor (Arch, Fedora).
    process(401, "0::/user.slice/user-1000.slice/user@1000.service/app.slice/snap.code.code-123.scope\n");
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 401, host.c_str()), VELA_SANDBOX_NONE);
    EXPECT_FALSE(vela_caller_sandboxed(proc.c_str(), 401));
}

TEST_F(Sandbox, BaseSnapRootAndUbuntuCoreHostRoot)
{
    // Strict snap without AppArmor: a root other than the host's carrying the
    // base snap's /meta/snap.yaml.
    process(500);
    fs::create_directories(proc / "500" / "root" / "meta");
    std::ofstream(proc / "500" / "root" / "meta" / "snap.yaml") << "name: core22\n";
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 500, host.c_str()), VELA_SANDBOX_SNAP);
    EXPECT_TRUE(vela_caller_sandboxed(proc.c_str(), 500));

    // A dangling symlink at /meta/snap.yaml fails closed.
    process(501);
    fs::create_directories(proc / "501" / "root" / "meta");
    fs::create_symlink("/nonexistent", proc / "501" / "root" / "meta" / "snap.yaml");
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 501, host.c_str()), VELA_SANDBOX_UNKNOWN);
    EXPECT_TRUE(vela_caller_sandboxed(proc.c_str(), 501));

    // /meta as a regular file (ENOTDIR) is not a base snap.
    process(502);
    std::ofstream(proc / "502" / "root" / "meta") << "not a directory\n";
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 502, host.c_str()), VELA_SANDBOX_NONE);
    EXPECT_FALSE(vela_caller_sandboxed(proc.c_str(), 502));

    // Ubuntu Core: the host itself boots from a base snap with /meta/snap.yaml.
    // A caller sharing that host root is unsandboxed unless its AppArmor label
    // says otherwise.
    fs::create_directories(host / "meta");
    std::ofstream(host / "meta" / "snap.yaml") << "name: core22\n";
    fs::create_directories(proc / "503");
    fs::create_symlink(host, proc / "503" / "root");
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 503, host.c_str()), VELA_SANDBOX_NONE);

    // Same host root, but with a strict Snap AppArmor label: still sandboxed.
    writeApparmor(503, "snap.firefox.firefox (enforce)\n");
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 503, host.c_str()), VELA_SANDBOX_SNAP);
}

TEST_F(Sandbox, UnreadableAndErrorPathsFailClosed)
{
    // Missing process, invalid pid, null paths.
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 999, host.c_str()), VELA_SANDBOX_UNKNOWN);
    EXPECT_TRUE(vela_caller_sandboxed(proc.c_str(), 999));
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 0, host.c_str()), VELA_SANDBOX_UNKNOWN);
    EXPECT_TRUE(vela_caller_sandboxed(proc.c_str(), 0));
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), -1, host.c_str()), VELA_SANDBOX_UNKNOWN);
    EXPECT_TRUE(vela_caller_sandboxed(proc.c_str(), -1));
    EXPECT_EQ(vela_proc_sandbox(nullptr, 100, host.c_str()), VELA_SANDBOX_UNKNOWN);
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 100, nullptr), VELA_SANDBOX_UNKNOWN);

    // Missing /proc/<pid>/root fails closed.
    fs::create_directories(proc / "600");
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 600, host.c_str()), VELA_SANDBOX_UNKNOWN);
    EXPECT_TRUE(vela_caller_sandboxed(proc.c_str(), 600));

    // Unreadable /proc/<pid>/root fails closed (skip if running as root, which
    // bypasses DAC permission checks).
    if (geteuid() != 0) {
        process(601);
        ASSERT_EQ(chmod((proc / "601" / "root").c_str(), 0000), 0);
        EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 601, host.c_str()), VELA_SANDBOX_UNKNOWN);
        EXPECT_TRUE(vela_caller_sandboxed(proc.c_str(), 601));
    }
}

TEST(Caller, VelasExecutables)
{
    const char *const allowed[] = { "/usr/bin/vela-shell", "/usr/bin/vela-settings", nullptr };
    EXPECT_TRUE(vela_caller_exe_allowed("/usr/bin/vela-shell", allowed));
    EXPECT_TRUE(vela_caller_exe_allowed("/usr/bin/vela-settings", allowed));
    // Replaced by an update while it runs.
    EXPECT_TRUE(vela_caller_exe_allowed("/usr/bin/vela-shell (deleted)", allowed));
    EXPECT_FALSE(vela_caller_exe_allowed("/usr/bin/vela-shell2", allowed));
    EXPECT_FALSE(vela_caller_exe_allowed("/usr/bin/vela-shel", allowed));
    EXPECT_FALSE(vela_caller_exe_allowed("/home/user/vela-shell", allowed));
    EXPECT_FALSE(vela_caller_exe_allowed("/usr/bin/python3", allowed));
    EXPECT_FALSE(vela_caller_exe_allowed("/usr/bin/vela-shell", nullptr));
}

TEST(Caller, PidfdNamesItsProcessAndDetectsExit)
{
    int pidfd = int(syscall(SYS_pidfd_open, getpid(), 0));
    if (pidfd < 0) {
        GTEST_SKIP() << "no pidfd_open";
    }
    EXPECT_EQ(vela_caller_pidfd_pid("/proc", pidfd), getpid());
    EXPECT_TRUE(vela_pidfd_alive(pidfd));
    close(pidfd);
    EXPECT_EQ(vela_caller_pidfd_pid("/proc", pidfd), -1);
    EXPECT_FALSE(vela_pidfd_alive(pidfd));
    EXPECT_EQ(vela_caller_pidfd_pid("/proc", -1), -1);
    EXPECT_FALSE(vela_pidfd_alive(-1));

    // A child that exits becomes a zombie before waitpid: fdinfo still lists
    // its PID, but vela_pidfd_alive() must already report it gone.
    int sync_pipe[2];
    ASSERT_EQ(pipe(sync_pipe), 0);
    pid_t child = fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
        close(sync_pipe[1]);
        char byte = 0;
        (void)read(sync_pipe[0], &byte, 1);
        close(sync_pipe[0]);
        _exit(0);
    }
    close(sync_pipe[0]);
    int child_fd = int(syscall(SYS_pidfd_open, child, 0));
    ASSERT_GE(child_fd, 0);
    EXPECT_EQ(vela_caller_pidfd_pid("/proc", child_fd), child);
    EXPECT_TRUE(vela_pidfd_alive(child_fd));

    // Let the child exit and wait until its pidfd signals exit (zombie state),
    // before reaping it with waitpid.
    close(sync_pipe[1]);
    siginfo_t info = {};
    ASSERT_EQ(waitid(P_PIDFD, static_cast<id_t>(child_fd), &info, WEXITED | WNOWAIT), 0);
    EXPECT_FALSE(vela_pidfd_alive(child_fd));

    int status = 0;
    ASSERT_EQ(waitpid(child, &status, 0), child);
    EXPECT_EQ(vela_caller_pidfd_pid("/proc", child_fd), -1);
    EXPECT_FALSE(vela_pidfd_alive(child_fd));
    close(child_fd);
}
