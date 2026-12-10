// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Who may call (caller.h, sandbox.h): sandboxes on a fake /proc, Vela's
// executables, and a pidfd's process and liveness.

extern "C" {
#include "caller.h"
}

#include "privatetemp.h"

#include <gtest/gtest.h>

#include <climits>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <systemd/sd-id128.h>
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

    // A process that keeps the host's root, as a classic snap does.
    fs::path hostProcess(int pid, const std::string &cgroup) const
    {
        fs::path dir = proc / std::to_string(pid);
        fs::create_directories(dir);
        fs::create_symlink(host, dir / "root");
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
    hostProcess(400, "0::/user.slice/user-1000.slice/user@1000.service/app.slice/snap.code.code-123.scope\n");
    writeApparmor(400, "unconfined\n");
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 400, host.c_str()), VELA_SANDBOX_NONE);

    // Same without AppArmor (Arch, Fedora).
    hostProcess(401, "0::/user.slice/user-1000.slice/user@1000.service/app.slice/snap.code.code-123.scope\n");
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 401, host.c_str()), VELA_SANDBOX_NONE);

    // Another root outside a snap's scope (a toolbox or distrobox container,
    // in the host's pid namespace) is no sandbox either.
    process(402);
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 402, host.c_str()), VELA_SANDBOX_NONE);
}

TEST_F(Sandbox, StrictSnapHidingItsBase)
{
    // Without AppArmor, a strict snap whose layout covers /meta (a bind of an
    // empty directory, or a tmpfs) shows no meta/snap.yaml: its root other
    // than the host's, in a snap's scope, still gives it away.
    process(510, "0::/user.slice/user-1000.slice/user@1000.service/app.slice/snap.foo.foo-1.scope\n");
    fs::create_directories(proc / "510" / "root" / "meta");
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 510, host.c_str()), VELA_SANDBOX_SNAP);
    EXPECT_TRUE(vela_caller_sandboxed(proc.c_str(), 510));
    // A hook's scope, and cgroup v1's many lines.
    process(511, "12:pids:/user.slice\n1:name=systemd:/user.slice/snap.foo.hook.configure-2.scope\n0::/user.slice\n");
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 511, host.c_str()), VELA_SANDBOX_SNAP);

    // Its cgroup can't be read, or is too long to be read whole: unknown.
    process(512);
    fs::remove(proc / "512" / "cgroup");
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 512, host.c_str()), VELA_SANDBOX_UNKNOWN);
    EXPECT_TRUE(vela_caller_sandboxed(proc.c_str(), 512));
    process(513, "0::/user.slice/" + std::string(8192, 'x') + "/snap.foo.foo-1.scope\n");
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 513, host.c_str()), VELA_SANDBOX_UNKNOWN);
    // Exactly as long as the buffer allows still fits.
    process(514, "0::/" + std::string(4096 - 6, 'x') + "\n");
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 514, host.c_str()), VELA_SANDBOX_NONE);

    EXPECT_FALSE(vela_snap_cgroup(nullptr));
    EXPECT_FALSE(vela_snap_cgroup("0::/user.slice/user-1000.slice/session-2.scope\n"));
    EXPECT_FALSE(vela_snap_cgroup("0::/user.slice/app-snapshot.scope\n"));
    EXPECT_TRUE(vela_snap_cgroup("0::/user.slice/snap.foo.foo-1.scope\n"));
}

TEST_F(Sandbox, BaseSnapSquashfsRoot)
{
    // A base snap's root is a squashfs, which no layout changes. Any squashfs
    // mounted here (the snaps of a runner with snapd) stands in for one: a
    // directory of it other than its own root has no meta/snap.yaml.
    std::ifstream mountinfo("/proc/self/mountinfo");
    std::string line;
    fs::path squashfs;
    while (squashfs.empty() && std::getline(mountinfo, line)) {
        // "36 25 7:1 / /snap/core22/1380 ro,nodev,relatime shared:9 - squashfs /dev/loop1 ro"
        const auto dash = line.find(" - squashfs ");
        if (dash == std::string::npos) {
            continue;
        }
        std::istringstream fields(line.substr(0, dash));
        std::string skip;
        std::string target;
        fields >> skip >> skip >> skip >> skip >> target;
        std::error_code ec;
        for (const auto &entry : fs::directory_iterator(target, ec)) {
            if (entry.is_directory(ec) && !entry.is_symlink(ec) && entry.path().filename() != "meta") {
                squashfs = entry.path();
                break;
            }
        }
    }
    if (squashfs.empty()) {
        GTEST_SKIP() << "no squashfs mounted";
    }
    int base = open(squashfs.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC);
    int other = open(host.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC);
    ASSERT_GE(base, 0) << squashfs;
    ASSERT_GE(other, 0);
    EXPECT_EQ(vela_root_sandbox(base, other, nullptr, "0::/user.slice\n"), VELA_SANDBOX_SNAP) << squashfs;
    // The host's own root on a squashfs is not a sandbox.
    EXPECT_EQ(vela_root_sandbox(base, base, nullptr, "0::/user.slice\n"), VELA_SANDBOX_NONE);
    close(other);
    close(base);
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

    // A host root that can't be opened fails closed too.
    process(602);
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 602, (root / "no-host").c_str()), VELA_SANDBOX_UNKNOWN);

    // A <proc> too long for a path.
    const std::string longProc(PATH_MAX, 'p');
    EXPECT_EQ(vela_proc_sandbox(longProc.c_str(), 602, host.c_str()), VELA_SANDBOX_UNKNOWN);

    // Descriptors that can't be inspected.
    int processRoot = open((proc / "602" / "root").c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC);
    ASSERT_GE(processRoot, 0);
    EXPECT_EQ(vela_root_sandbox(processRoot, -1, nullptr, ""), VELA_SANDBOX_UNKNOWN);
    EXPECT_EQ(vela_root_sandbox(-1, processRoot, nullptr, ""), VELA_SANDBOX_UNKNOWN);
    close(processRoot);

    // Root bypasses the permission checks below.
    if (geteuid() == 0) {
        return;
    }
    // A root that can be opened (O_PATH needs no permission on the directory
    // itself) but not searched: /.flatpak-info fails with EACCES, not ENOENT.
    process(601);
    ASSERT_EQ(chmod((proc / "601" / "root").c_str(), 0000), 0);
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 601, host.c_str()), VELA_SANDBOX_UNKNOWN);
    EXPECT_TRUE(vela_caller_sandboxed(proc.c_str(), 601));

    // A root that can't be opened at all, as /proc/<pid>/root of a
    // non-dumpable process: here a link into a directory nobody may search.
    fs::create_directories(root / "locked" / "root");
    fs::create_directories(proc / "603");
    fs::create_symlink(root / "locked" / "root", proc / "603" / "root");
    ASSERT_EQ(chmod((root / "locked").c_str(), 0000), 0);
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 603, host.c_str()), VELA_SANDBOX_UNKNOWN);
    EXPECT_TRUE(vela_caller_sandboxed(proc.c_str(), 603));
}

TEST_F(Sandbox, UnreadableApparmorLabelFallsBack)
{
    // attr/apparmor/current that can't be read (a directory: EISDIR) or is
    // empty: the label is taken from attr/current.
    process(310);
    fs::create_directories(proc / "310" / "attr" / "apparmor" / "current");
    writeApparmor(310, "snap.foo.bar (enforce)\n", false);
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 310, host.c_str()), VELA_SANDBOX_SNAP);

    process(311);
    writeApparmor(311, "");
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 311, host.c_str()), VELA_SANDBOX_NONE);
    writeApparmor(311, "snap.foo.bar (enforce)\n", false);
    EXPECT_EQ(vela_proc_sandbox(proc.c_str(), 311, host.c_str()), VELA_SANDBOX_SNAP);
}

TEST_F(Sandbox, PidfdInfoWithoutAUsablePid)
{
    fs::path fdinfo = proc / "self" / "fdinfo";
    fs::create_directories(fdinfo);
    std::ofstream(fdinfo / "3") << "pos:\t0\nflags:\t02000002\nPid:\t1234\nNSpid:\t1234\n";
    EXPECT_EQ(vela_pidfd_pid(proc.c_str(), 3), 1234);
    // Not a pidfd.
    std::ofstream(fdinfo / "4") << "pos:\t0\nflags:\t02000002\nmnt_id:\t15\n";
    EXPECT_EQ(vela_pidfd_pid(proc.c_str(), 4), -1);
    // In another pid namespace (0), exited (-1), or out of range.
    std::ofstream(fdinfo / "5") << "Pid:\t0\n";
    EXPECT_EQ(vela_pidfd_pid(proc.c_str(), 5), -1);
    std::ofstream(fdinfo / "6") << "Pid:\t-1\n";
    EXPECT_EQ(vela_pidfd_pid(proc.c_str(), 6), -1);
    std::ofstream(fdinfo / "7") << "Pid:\t4294967296\n";
    EXPECT_EQ(vela_pidfd_pid(proc.c_str(), 7), -1);

    EXPECT_EQ(vela_pidfd_pid(nullptr, 3), -1);
    const std::string longProc(PATH_MAX, 'p');
    EXPECT_EQ(vela_pidfd_pid(longProc.c_str(), 3), -1);
}

namespace {

// A direct D-Bus connection over a socketpair. Its calls have no sender, so
// sd_bus_query_sender_creds() reports the socket's peer: the process that
// made the pair.
class DirectBus {
public:
    DirectBus(int serverFd, int clientFd)
    {
        sd_id128_t id;
        if (sd_id128_randomize(&id) < 0 || sd_bus_new(&server_) < 0 || sd_bus_set_fd(server_, serverFd, serverFd) < 0
            || sd_bus_set_server(server_, 1, id) < 0 || sd_bus_start(server_) < 0 || sd_bus_new(&client_) < 0
            || sd_bus_set_fd(client_, clientFd, clientFd) < 0 || sd_bus_start(client_) < 0) {
            ADD_FAILURE() << "can't set up the direct bus";
        }
    }
    ~DirectBus()
    {
        sd_bus_flush_close_unref(client_);
        sd_bus_flush_close_unref(server_);
    }
    DirectBus(const DirectBus &) = delete;
    DirectBus &operator=(const DirectBus &) = delete;

    // A call from the client, as the server receives it (owned by the caller).
    sd_bus_message *call()
    {
        if (sd_bus_call_method_async(
                client_, nullptr, nullptr, "/org/vela/Test", "org.vela.Test", "Ping", nullptr, nullptr, "")
            < 0) {
            return nullptr;
        }
        for (int i = 0; i < 2000; ++i) {
            int sent = sd_bus_process(client_, nullptr);
            sd_bus_message *message = nullptr;
            int received = sd_bus_process(server_, &message);
            if (message && sd_bus_message_is_method_call(message, "org.vela.Test", "Ping") > 0) {
                return message;
            }
            sd_bus_message_unref(message);
            if (sent < 0 || received < 0) {
                return nullptr;
            }
            if (sent == 0 && received == 0) {
                sd_bus_wait(server_, 1000);
            }
        }
        return nullptr;
    }

private:
    sd_bus *server_ = nullptr;
    sd_bus *client_ = nullptr;
};

constexpr const char *kRefused = "org.vela.Test.Error.NotAllowed";

// vela_caller_check() on `call`: 0, or the error's name.
std::string check(sd_bus_message *call, vela_caller_trust trust, const char *const *allowed)
{
    sd_bus_error error = SD_BUS_ERROR_NULL;
    int result = vela_caller_check(call, trust, allowed, kRefused, &error);
    std::string name = result == 0 ? "0" : result < 0 && error.name ? error.name : "?";
    sd_bus_error_free(&error);
    return name;
}

// Whether the bus ties `call` to its sender's process with a pidfd.
bool senderPidfd(sd_bus_message *call)
{
#ifdef VELA_HAVE_PIDFD_CREDS
    sd_bus_creds *creds = nullptr;
    bool pidfd = sd_bus_query_sender_creds(call, SD_BUS_CREDS_PIDFD, &creds) >= 0
        && (sd_bus_creds_get_mask(creds) & SD_BUS_CREDS_PIDFD);
    sd_bus_creds_unref(creds);
    return pidfd;
#else
    (void)call;
    return false;
#endif
}

} // namespace

TEST(Caller, CheckOnADirectBus)
{
    if (vela_proc_sandbox("/proc", getpid(), "/") != VELA_SANDBOX_NONE) {
        GTEST_SKIP() << "the tests themselves run in a sandbox";
    }
    int fds[2];
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds), 0);
    DirectBus bus(fds[0], fds[1]);
    sd_bus_message *call = bus.call();
    ASSERT_NE(call, nullptr);

    std::error_code ec;
    const std::string self = fs::read_symlink("/proc/self/exe", ec).string();
    ASSERT_FALSE(ec) << ec.message();
    const char *const ours[] = { self.c_str(), nullptr };
    const char *const others[] = { "/usr/bin/vela-shell", nullptr };

    EXPECT_EQ(check(call, VELA_CALLER_SAME_USER, nullptr), "0");
    EXPECT_EQ(check(call, VELA_CALLER_UNSANDBOXED, nullptr), "0");
    EXPECT_EQ(check(call, VELA_CALLER_VELA_UI, ours), "0");
    EXPECT_EQ(check(call, VELA_CALLER_VELA_UI, others), kRefused);
    EXPECT_EQ(check(call, VELA_CALLER_VELA_UI, nullptr), kRefused);
    sd_bus_message_unref(call);
}

TEST(Caller, CheckRefusesAPeerThatExited)
{
    // A child makes the pair, hands both ends over and exits: the peer is a
    // zombie, then reaped. Its user is still known, but not its process.
    int channel[2];
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, channel), 0);
    pid_t child = fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
        int pair[2];
        if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0) {
            _exit(1);
        }
        char byte = 0;
        iovec data = { &byte, 1 };
        alignas(cmsghdr) char control[CMSG_SPACE(sizeof(pair))] = {};
        msghdr message = {};
        message.msg_iov = &data;
        message.msg_iovlen = 1;
        message.msg_control = control;
        message.msg_controllen = sizeof(control);
        cmsghdr *header = CMSG_FIRSTHDR(&message);
        header->cmsg_level = SOL_SOCKET;
        header->cmsg_type = SCM_RIGHTS;
        header->cmsg_len = CMSG_LEN(sizeof(pair));
        memcpy(CMSG_DATA(header), pair, sizeof(pair));
        _exit(sendmsg(channel[1], &message, 0) == 1 ? 0 : 1);
    }
    close(channel[1]);
    char byte = 0;
    iovec data = { &byte, 1 };
    alignas(cmsghdr) char control[CMSG_SPACE(2 * sizeof(int))] = {};
    msghdr message = {};
    message.msg_iov = &data;
    message.msg_iovlen = 1;
    message.msg_control = control;
    message.msg_controllen = sizeof(control);
    ASSERT_EQ(recvmsg(channel[0], &message, MSG_CMSG_CLOEXEC), 1);
    close(channel[0]);
    cmsghdr *header = CMSG_FIRSTHDR(&message);
    ASSERT_NE(header, nullptr);
    ASSERT_EQ(header->cmsg_len, CMSG_LEN(2 * sizeof(int)));
    int pair[2];
    memcpy(pair, CMSG_DATA(header), sizeof(pair));

    siginfo_t info = {};
    ASSERT_EQ(waitid(P_PID, static_cast<id_t>(child), &info, WEXITED | WNOWAIT), 0);
    {
        DirectBus bus(pair[0], pair[1]);
        sd_bus_message *call = bus.call();
        ASSERT_NE(call, nullptr);
        EXPECT_EQ(check(call, VELA_CALLER_SAME_USER, nullptr), "0");
        // With a pidfd the zombie is refused as such; without one, because
        // its root can't be opened any more.
        const bool pidfd = senderPidfd(call);
        testing::internal::CaptureStderr();
        EXPECT_EQ(check(call, VELA_CALLER_UNSANDBOXED, nullptr), kRefused);
        const std::string log = testing::internal::GetCapturedStderr();
        EXPECT_NE(log.find(pidfd ? "): no process" : "): sandboxed"), std::string::npos) << log;
        sd_bus_message_unref(call);
    }

    int status = 0;
    ASSERT_EQ(waitpid(child, &status, 0), child);
    EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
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
