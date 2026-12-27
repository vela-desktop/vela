// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Unit tests for vela-lock's secret wiping (secret.h), the password's editing
// and the key repeat (password_field.h), PAM conversation and
// worker lifecycle (pam_auth.h), and double-buffered SHM swapchain (shm_pool.h).
// Pure C++20: runs without Qt, a Wayland server, or system PAM.

#include "../coredump.h"
#include "../handshake.h"
#include "../pam_auth.h"
#include "../password_field.h"
#include "../secret.h"
#include "../shm_pool.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using vela::lock::Authenticator;
using vela::lock::AuthResult;
using vela::lock::CoreDumpOps;
using vela::lock::freePamResponses;
using vela::lock::KeyRepeat;
using vela::lock::limitCoreDumps;
using vela::lock::makeUndumpable;
using vela::lock::pamConversation;
using vela::lock::pamConversationWithAllocator;
using vela::lock::PasswordField;
using vela::lock::SecretBuffer;
using vela::lock::ShmOps;
using vela::lock::ShmPool;
using vela::lock::ShmSlot;

int failures = 0;

void check(bool condition, const std::string& description)
{
    if (!condition) {
        std::cerr << "FAIL: " << description << '\n';
        ++failures;
    }
}

// Polls `condition` for up to two seconds: a test that waits on another
// thread fails instead of hanging the suite.
template <typename Condition> bool waitUntil(Condition condition)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!condition()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

bool allZero(const char* data, size_t size)
{
    for (size_t i = 0; i < size; ++i) {
        if (data[i] != '\0') {
            return false;
        }
    }
    return true;
}

void testSecretBuffer()
{
    SecretBuffer secret;
    check(secret.empty() && secret.size() == 0, "starts empty");
    check(secret.append("abc", 3), "appends ASCII");
    check(secret.append("\xc3\xa0", 2), "appends 2-byte UTF-8");
    check(secret.size() == 5 && secret.view() == "abc\xc3\xa0", "tracks UTF-8 bytes");

    // Inspect raw buffer backing after popUtf8Char(): removed bytes must be zeroed.
    const char* raw = secret.c_str();
    check(secret.popUtf8Char(), "pops full UTF-8 character");
    check(secret.size() == 3 && secret.view() == "abc", "leaves preceding bytes intact");
    check(allZero(raw + 3, 2), "popUtf8Char wipes popped bytes in place");

    // Take transfers content and wipes the original buffer.
    SecretBuffer moved = secret.take();
    check(secret.empty() && allZero(raw, SecretBuffer::kMaxBytes + 1), "take wipes source buffer");
    check(moved.view() == "abc", "take preserves secret in destination");

    // Clear wipes destination.
    const char* movedRaw = moved.c_str();
    moved.clear();
    check(moved.empty() && allZero(movedRaw, SecretBuffer::kMaxBytes + 1), "clear wipes entire buffer");

    // Boundary check: never truncates a multi-byte character across kMaxBytes.
    SecretBuffer full;
    std::string padding(SecretBuffer::kMaxBytes - 1, 'x');
    check(full.append(padding.data(), padding.size()), "fills up to kMaxBytes - 1");
    check(!full.append("\xc3\xa0", 2), "rejects 2-byte char when only 1 byte remains");
    check(full.size() == SecretBuffer::kMaxBytes - 1, "size unchanged after rejected append");
    check(full.append("z", 1), "accepts final 1-byte char");
    check(!full.append("!", 1), "rejects append past kMaxBytes");
    check(!full.append(nullptr, 1) && !full.append("a", 0), "rejects null/empty append");
}

void testPamConversation()
{
    SecretBuffer secret;
    check(secret.append("s3cr3t!", 7), "prepare secret for PAM tests");

    // 1. Standard password + info/error messages succeed.
    pam_message mInfo { PAM_TEXT_INFO, "Welcome" };
    pam_message mPass { PAM_PROMPT_ECHO_OFF, "Password:" };
    pam_message mErr { PAM_ERROR_MSG, "Notice" };
    const pam_message* batch[] = { &mInfo, &mPass, &mErr };
    pam_response* replies = nullptr;
    check(pamConversation(3, batch, &replies, &secret) == PAM_SUCCESS, "accepts ECHO_OFF + info/error");
    check(replies != nullptr, "allocates replies array");
    if (replies) {
        check(replies[0].resp == nullptr, "TEXT_INFO gets null resp");
        check(replies[1].resp != nullptr && std::strcmp(replies[1].resp, "s3cr3t!") == 0,
            "ECHO_OFF receives secret copy");
        check(replies[2].resp == nullptr, "ERROR_MSG gets null resp");
        freePamResponses(replies, 3);
    }

    // 2. PAM_PROMPT_ECHO_ON must be refused so the password is never echoed/leaked.
    pam_message mEchoOn { PAM_PROMPT_ECHO_ON, "OTP:" };
    const pam_message* mixed[] = { &mPass, &mEchoOn };
    replies = reinterpret_cast<pam_response*>(0x1);
    check(pamConversation(2, mixed, &replies, &secret) == PAM_CONV_ERR, "refuses PAM_PROMPT_ECHO_ON");
    check(replies == nullptr, "clears *responses on ECHO_ON error");

    // 3. Invalid arguments are cleanly rejected without allocating.
    check(pamConversation(0, batch, &replies, &secret) == PAM_CONV_ERR && replies == nullptr, "rejects count == 0");
    check(pamConversation(-1, batch, &replies, &secret) == PAM_CONV_ERR && replies == nullptr, "rejects count < 0");
    check(pamConversation(PAM_MAX_NUM_MSG + 1, batch, &replies, &secret) == PAM_CONV_ERR && replies == nullptr,
        "rejects count > PAM_MAX_NUM_MSG");
    check(
        pamConversation(1, nullptr, &replies, &secret) == PAM_CONV_ERR && replies == nullptr, "rejects null messages");
    check(pamConversation(1, batch, nullptr, &secret) == PAM_CONV_ERR, "rejects null responses pointer");
    check(pamConversation(1, batch, &replies, nullptr) == PAM_CONV_ERR && replies == nullptr, "rejects null data");

    const pam_message* withNullEntry[] = { &mPass, nullptr };
    check(pamConversation(2, withNullEntry, &replies, &secret) == PAM_CONV_ERR && replies == nullptr,
        "rejects null message entry after prior ECHO_OFF");

    // 4. Mid-batch allocation failure cleans up prior copies and returns PAM_BUF_ERR.
    static int allocCalls = 0;
    allocCalls = 0;
    auto failOnSecond = [](const char* s) -> char* {
        if (++allocCalls == 2) {
            return nullptr;
        }
        return ::strdup(s);
    };
    const pam_message* twoPasswords[] = { &mPass, &mPass };
    check(pamConversationWithAllocator(2, twoPasswords, &replies, &secret, failOnSecond) == PAM_BUF_ERR
            && replies == nullptr,
        "returns PAM_BUF_ERR and frees earlier replies on strdup failure");
}

void testAuthenticatorLifecycle()
{
    using vela::lock::pamResult;
    check(pamResult(PAM_SUCCESS) == AuthResult::Accepted, "a successful check");
    check(pamResult(PAM_AUTH_ERR) == AuthResult::Rejected, "incorrect password");
    check(pamResult(PAM_AUTHINFO_UNAVAIL) == AuthResult::Unavailable, "unavailable authentication");
    check(pamResult(PAM_SYSTEM_ERR) == AuthResult::Unavailable, "PAM service failure");
    check(pamResult(-1) == AuthResult::Unavailable, "unexpected PAM result");
    for (const auto outcome : { AuthResult::Rejected, AuthResult::Unavailable }) {
        Authenticator auth([outcome](const std::string&, SecretBuffer&) {
            if (outcome == AuthResult::Unavailable) {
                throw std::runtime_error("backend failure");
            }
            return outcome;
        });
        AuthResult delivered = AuthResult::Accepted;
        check(
            auth.start("alice", SecretBuffer {}, [&](AuthResult result) { delivered = result; }), "start failed check");
        check(waitUntil([&] { return !auth.inFlight(); }), "failure is delivered");
        auth.shutdown();
        check(delivered == outcome, "unavailable and rejected are distinct");
    }

    // 1. Successful auth passes username and secret, wipes secret before callback.
    {
        std::string observedUser;
        std::string observedSecret;
        std::atomic<int> callbackCalls { 0 };
        std::atomic<bool> callbackOk { false };

        Authenticator auth([&](const std::string& user, SecretBuffer& secret) {
            observedUser = user;
            observedSecret = std::string(secret.view());
            return AuthResult::Accepted;
        });

        SecretBuffer pass;
        check(pass.append("hunter2", 7), "build password");
        check(auth.start("alice", std::move(pass),
                  [&](AuthResult result) {
                      // A slow callback: inFlight() is already false, and a
                      // shutdown() meanwhile must wait for it, not drop it.
                      std::this_thread::sleep_for(std::chrono::milliseconds(20));
                      callbackOk.store(result == AuthResult::Accepted);
                      callbackCalls.fetch_add(1);
                  }),
            "starts auth");
        while (auth.inFlight()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        auth.shutdown();
        check(callbackCalls.load() == 1, "shutdown() after !inFlight() waits for the running callback");
        check(observedUser == "alice", "passes username by value");
        check(observedSecret == "hunter2", "passes secret to backend");
        check(callbackCalls.load() == 1 && callbackOk.load(), "invokes callback once with result");
    }

    // 2. Empty username is rejected without invoking backend and wipes secret.
    {
        std::atomic<int> backendCalls { 0 };
        Authenticator auth([&](const std::string&, SecretBuffer&) {
            backendCalls.fetch_add(1);
            return AuthResult::Accepted;
        });
        SecretBuffer pass;
        pass.append("secret", 6);
        check(!auth.start("", std::move(pass), [](AuthResult) {}), "rejects empty username");
        check(backendCalls.load() == 0, "never calls backend for empty username");
    }

    // 3. Concurrent start while an auth is in-flight is rejected, and shutdown()
    // suppresses callbacks from still-running auth and joins cleanly.
    {
        std::atomic<bool> entered { false };
        std::atomic<bool> release { false };
        std::atomic<int> callbackCalls { 0 };

        Authenticator auth([&](const std::string&, SecretBuffer&) {
            entered.store(true);
            while (!release.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            return AuthResult::Accepted;
        });

        SecretBuffer first;
        first.append("first", 5);
        const bool started = auth.start("bob", std::move(first), [&](AuthResult) { callbackCalls.fetch_add(1); });
        check(started, "starts slow auth");
        if (!started) {
            return;
        }
        if (!waitUntil([&] { return entered.load(); })) {
            check(false, "the worker enters the backend");
            release.store(true);
            return;
        }

        SecretBuffer second;
        second.append("second", 6);
        check(!auth.start("bob", std::move(second), [&](AuthResult) { callbackCalls.fetch_add(1); }),
            "rejects overlapping auth while in-flight");

        // Release the worker only once shutdown() has disabled callbacks (it
        // then joins): its late result must be dropped, whatever the timing.
        std::thread releaser;
        try {
            releaser = std::thread([&] {
                const bool disabled = waitUntil([&] { return auth.shuttingDown(); });
                check(disabled, "shutdown() disables callbacks before joining");
                release.store(true);
            });
        } catch (...) {
            release.store(true); // or ~Authenticator joins a backend that never returns
            throw;
        }
        auth.shutdown();
        releaser.join();
        check(callbackCalls.load() == 0, "shutdown suppresses late completion callback");

        SecretBuffer afterShutdown;
        afterShutdown.append("late", 4);
        check(!auth.start("bob", std::move(afterShutdown), [&](AuthResult) { callbackCalls.fetch_add(1); }),
            "rejects auth after shutdown");
    }

    // 4. A throwing completion callback is contained in the worker (no
    // std::terminate), counted, and inFlight() still turns false.
    {
        // Declared before auth: the worker may still store to them until
        // auth is destroyed.
        std::atomic<bool> ran { false };
        std::atomic<int> busyInCallback { -1 };
        Authenticator auth([](const std::string&, SecretBuffer&) { return AuthResult::Accepted; });
        SecretBuffer pass;
        pass.append("pw", 2);
        const bool started =
            auth.start("carol", std::move(pass), [](AuthResult) { throw std::runtime_error("callback"); });
        check(started, "starts auth with a throwing callback");
        if (started) {
            check(waitUntil([&] { return auth.callbackFailures() == 1; }),
                "the throwing callback is counted, its result dropped");
            check(!auth.inFlight(), "inFlight() clears after a throwing callback");
            SecretBuffer again;
            again.append("pw", 2);
            check(auth.start("carol", std::move(again),
                      [&](AuthResult) {
                          busyInCallback.store(auth.inFlight() ? 1 : 0);
                          ran.store(true);
                      }),
                "starts again after a throwing callback");
            check(waitUntil([&] { return ran.load(); }), "the next callback runs");
            // The GUI accepts the next password as soon as the result
            // arrives: start() must not still see the finished check.
            check(busyInCallback.load() == 0, "inFlight() is already false when the callback runs");
        }
        auth.shutdown();
    }
}

struct FakeShmState {
    int nextFd = 100;
    int openFds = 0;
    int createCalls = 0;
    int destroyedBuffers = 0;
    int unmappedCount = 0;
    bool failTruncate = false;
    bool failMap = false;
    bool failBuffer = false;
};

FakeShmState* gFakeShm = nullptr;

ShmOps fakeShmOps()
{
    ShmOps ops;
    ops.createMemfd = [](const char*) -> int {
        ++gFakeShm->createCalls;
        ++gFakeShm->openFds;
        return gFakeShm->nextFd++;
    };
    ops.truncateFd = [](int, off_t) -> int { return gFakeShm->failTruncate ? -1 : 0; };
    ops.closeFd = [](int) -> int {
        --gFakeShm->openFds;
        return 0;
    };
    ops.mapMemory = [](size_t size, int) -> void* {
        if (gFakeShm->failMap) {
            return MAP_FAILED;
        }
        return ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    };
    ops.unmapMemory = [](void* data, size_t size) -> int {
        ++gFakeShm->unmappedCount;
        return ::munmap(data, size);
    };
    ops.createBuffer = [](wl_shm*, int, int, int, int, int32_t, ShmSlot* slot) -> wl_buffer* {
        if (gFakeShm->failBuffer) {
            return nullptr;
        }
        return reinterpret_cast<wl_buffer*>(slot);
    };
    ops.destroyBuffer = [](wl_buffer*) { ++gFakeShm->destroyedBuffers; };
    return ops;
}

void testShmPool()
{
    FakeShmState fake;
    gFakeShm = &fake;
    auto* fakeShm = reinterpret_cast<wl_shm*>(0x1234);

    // 1. Double-buffered steady-state reuse; with both buffers busy the
    // redraw waits for a release instead of allocating a third.
    do {
        ShmPool pool(fakeShm, fakeShmOps());
        int available = 0;
        pool.setAvailableHandler([&] { ++available; });
        ShmSlot* a = pool.acquire(100, 50);
        check(a != nullptr && fake.createCalls == 1 && fake.openFds == 0,
            "first acquire allocates slot 0 and closes memfd");
        ShmSlot* b = pool.acquire(100, 50);
        check(b != nullptr && b != a && fake.createCalls == 2 && fake.openFds == 0,
            "second busy acquire allocates slot 1");
        if (!a || !b) {
            break; // the scenario below needs both slots
        }

        // Releasing slot 0 makes the next acquire reuse it with zero new allocations.
        void* aData = a->data;
        pool.onReleased(a);
        check(available == 0, "a release nobody waits for doesn't call the handler");
        ShmSlot* aAgain = pool.acquire(100, 50);
        check(aAgain == a && aAgain->data == aData && fake.createCalls == 2,
            "reuses released slot without allocating a new memfd/buffer");

        // Both persistent slots are busy: no third buffer, the redraw waits.
        check(pool.acquire(100, 50) == nullptr && pool.waiting() && fake.createCalls == 2 && pool.bufferCount() == 2,
            "doesn't allocate when both persistent slots are busy");
        check(pool.acquire(100, 50) == nullptr && fake.createCalls == 2, "repeated redraws while busy coalesce");
        pool.onReleased(b);
        check(available == 1 && !pool.waiting(), "the next release calls the handler once");
        pool.onReleased(b);
        check(available == 1, "the handler runs once per wait");

        // Resize while slot 0 is busy and slot 1 is free: slot 0 retires, slot 1 is replaced.
        ShmSlot* resized = pool.acquire(200, 100);
        check(resized != nullptr && resized->width == 200 && resized->height == 100, "allocates resized buffer");
        check(pool.retiredCount() == 1, "old busy slot moved to retired list on resize");
        pool.onReleased(aAgain);
        check(pool.retiredCount() == 0, "old busy slot freed on release after resize");
    } while (false);
    check(fake.openFds == 0, "no leaked FDs after pool destruction");
    check(fake.destroyedBuffers == fake.createCalls && fake.unmappedCount == fake.createCalls,
        "every created buffer and mapping destroyed cleanly on teardown");

    // 2. A wait that a later draw satisfies (a resize retires both busy
    // slots and paints the latest scene) leaves no redraw pending.
    do {
        fake = FakeShmState {};
        ShmPool pool(fakeShm, fakeShmOps());
        int available = 0;
        pool.setAvailableHandler([&] { ++available; });
        ShmSlot* a = pool.acquire(100, 50);
        ShmSlot* b = pool.acquire(100, 50);
        check(a && b && pool.acquire(100, 50) == nullptr && pool.waiting(), "both slots busy: the redraw waits");
        if (!a || !b) {
            break;
        }
        ShmSlot* resized = pool.acquire(120, 50);
        check(resized != nullptr && !pool.waiting(), "the resized draw clears the pending redraw");
        pool.onReleased(a);
        pool.onReleased(b);
        check(available == 0, "releases after that draw don't redraw the same scene again");
        pool.onReleased(resized);
    } while (false);
    check(fake.openFds == 0, "no leaked FDs after pool destruction");

    // 3. Resizes while the compositor withholds every release: at most
    // kSlotCount + kMaxRetired buffers, then the redraw waits; a release
    // paints the latest size from the handler.
    do {
        fake = FakeShmState {};
        ShmPool pool(fakeShm, fakeShmOps());
        int width = 100;
        ShmSlot* painted = nullptr;
        pool.setAvailableHandler([&] { painted = pool.acquire(width, 50); });
        std::vector<ShmSlot*> held;
        for (; width < 1000; width += 100) {
            if (ShmSlot* slot = pool.acquire(width, 50)) {
                held.push_back(slot);
            }
            if (ShmSlot* slot = pool.acquire(width, 50)) {
                held.push_back(slot);
            }
            check(pool.bufferCount() <= ShmPool::kSlotCount + ShmPool::kMaxRetired,
                "buffers stay bounded while releases stall");
        }
        width -= 100;
        check(pool.waiting(), "a redraw waits for a release");
        if (held.empty()) {
            check(false, "the pool allocated buffers before stalling");
            break;
        }
        pool.onReleased(held.front());
        check(painted && painted->width == width, "the release paints the latest size");
        check(pool.bufferCount() <= ShmPool::kSlotCount + ShmPool::kMaxRetired, "still bounded after the release");
    } while (false);
    check(fake.openFds == 0, "no leaked FDs after pool destruction");
    check(fake.destroyedBuffers == fake.createCalls && fake.unmappedCount == fake.createCalls,
        "every created buffer and mapping destroyed cleanly on teardown");

    // 4. Failure paths: ftruncate/mmap/buffer creation must never leak FDs or mappings.
    {
        fake = FakeShmState {};
        ShmPool pool(fakeShm, fakeShmOps());

        fake.failTruncate = true;
        check(pool.acquire(100, 50) == nullptr, "fails cleanly on ftruncate error");
        check(fake.openFds == 0, "closes memfd when ftruncate fails (no FD leak)");

        fake.failTruncate = false;
        fake.failMap = true;
        check(pool.acquire(100, 50) == nullptr, "fails cleanly on mmap error");
        check(fake.openFds == 0, "closes memfd when mmap fails");

        fake.failMap = false;
        fake.failBuffer = true;
        check(pool.acquire(100, 50) == nullptr, "fails cleanly on wl_buffer creation error");
        check(fake.openFds == 0 && fake.unmappedCount == 1, "unmaps memory and closes memfd when createBuffer fails");
        check(!pool.waiting(), "an allocation failure waits for no release: vela-lock retries it on a timer");

        // Invalid and overflowing dimensions never even call memfd_create.
        fake.failBuffer = false;
        const int callsBefore = fake.createCalls;
        check(pool.acquire(0, 100) == nullptr, "rejects zero width");
        check(pool.acquire(100, -1) == nullptr, "rejects negative height");
        check(pool.acquire(std::numeric_limits<int>::max(), 2) == nullptr, "rejects stride overflow");
        check(pool.acquire(32768, 32768) == nullptr, "rejects int32 shm pool size overflow");
        check(fake.createCalls == callsBefore, "overflow checks happen before memfd_create");
    }
    gFakeShm = nullptr;
}

struct FakeCoreDumpState {
    bool failLimit = false;
    bool failOpen = false;
    bool failWrite = false;
    bool failClose = false;
    bool failUndumpable = false;
    int openFds = 0;
    int undumpableCalls = 0;
    std::string written;
};

FakeCoreDumpState* gFakeDump = nullptr;

CoreDumpOps fakeCoreDumpOps()
{
    CoreDumpOps ops;
    ops.disableCoreLimit = [] { return gFakeDump->failLimit ? -1 : 0; };
    ops.openFilter = [] {
        if (gFakeDump->failOpen) {
            return -1;
        }
        ++gFakeDump->openFds;
        return 7;
    };
    ops.writeFilter = [](int, const char* data, size_t size) -> ssize_t {
        if (gFakeDump->failWrite) {
            return -1;
        }
        gFakeDump->written.append(data, size);
        return ssize_t(size);
    };
    ops.closeFilter = [](int) {
        --gFakeDump->openFds;
        return gFakeDump->failClose ? -1 : 0;
    };
    ops.makeUndumpable = [] {
        ++gFakeDump->undumpableCalls;
        return gFakeDump->failUndumpable ? -1 : 0;
    };
    return ops;
}

void testCoreDumps()
{
    FakeCoreDumpState fake;
    gFakeDump = &fake;
    const CoreDumpOps ops = fakeCoreDumpOps();

    check(limitCoreDumps(ops) && fake.written == "0" && fake.openFds == 0, "limit and empty filter both set");
    check(fake.undumpableCalls == 0, "stays dumpable until the compositor has checked it");
    check(makeUndumpable(ops) && fake.undumpableCalls == 1, "non-dumpable before the lock");

    // Each early protection failing on its own is reported, and closes the
    // filter; non-dumpable still keeps the password out of dumps.
    for (int failure = 0; failure < 4; ++failure) {
        fake = {};
        fake.failLimit = failure == 0;
        fake.failOpen = failure == 1;
        fake.failWrite = failure == 2;
        fake.failClose = failure == 3;
        check(!limitCoreDumps(ops) && fake.openFds == 0, "reports a failed protection and closes the filter");
        check(makeUndumpable(ops), "non-dumpable whatever the early protections did");
    }

    fake = {};
    fake.failUndumpable = true;
    check(limitCoreDumps(ops) && !makeUndumpable(ops), "refuses to lock when it can't become non-dumpable");
    gFakeDump = nullptr;
}

void testPasswordField()
{
    PasswordField field;
    check(!field.selectAll() && !field.selected(), "nothing to select in an empty field");
    check(!field.backspace(), "nothing to delete in an empty field");

    check(field.type("a", 1) && field.type("\xc3\xa0", 2) && field.type("b", 1), "types");
    check(field.backspace() && field.view() == "a\xc3\xa0", "Backspace deletes a character");
    check(field.backspace() && field.view() == "a", "of any length");

    // Backspace on the selection, wiped with what was past the first byte.
    check(field.type("secret", 6) && field.selectAll() && field.selected(), "selects");
    check(!field.selectAll() && field.selected(), "selecting again changes nothing");
    const char* bytes = field.view().data();
    check(field.backspace() && field.empty() && !field.selected(), "Backspace deletes the selection");
    check(allZero(bytes, SecretBuffer::kMaxBytes + 1), "and wipes it");

    // Typing over the selection.
    check(field.type("secret", 6) && field.selectAll(), "selects");
    check(field.type("n", 1) && field.view() == "n" && !field.selected(), "typing replaces the selection");
    check(allZero(bytes + 1, SecretBuffer::kMaxBytes), "and wipes the rest of it");
    check(field.type("o", 1) && field.view() == "no", "then goes on after it");

    // A key that types nothing leaves the selection as it is.
    check(field.selectAll() && !field.type("", 0) && !field.type(nullptr, 1), "nothing typed");
    check(field.selected() && field.view() == "no", "the selection stays");
    field.clear();
    check(field.empty() && !field.selected(), "clearing ends the selection");

    // A full field takes no more, but its selection is replaced.
    const std::string full(SecretBuffer::kMaxBytes, 'x');
    check(field.type(full.data(), full.size()) && !field.type("y", 1), "full");
    check(field.view() == full, "a character too many changes nothing");
    check(field.selectAll() && field.type("y", 1) && field.view() == "y", "a full field is replaced");

    // Enter with everything selected.
    check(field.selectAll(), "selects");
    const SecretBuffer taken = field.take();
    check(taken.view() == "y", "the selected password is taken whole");
    check(field.empty() && !field.selected() && allZero(bytes, SecretBuffer::kMaxBytes + 1), "and leaves nothing");
    check(field.type("z", 1) && field.type("z", 1) && field.view() == "zz", "nothing selected afterwards");
}

void testKeyRepeat()
{
    constexpr uint32_t backspace = 14;
    KeyRepeat repeat;
    check(!repeat.press(backspace) && !repeat.active(), "no repeat until the compositor gives a rate");

    repeat.setInfo(30, 400);
    check(!repeat.active(), "a rate alone starts nothing");
    check(repeat.press(backspace) && repeat.active(), "a held key repeats");
    check(repeat.delay() == 400 && repeat.interval() == 33, "at the compositor's delay and rate");
    check(!repeat.release(30) && repeat.active(), "another key's release doesn't end it");
    repeat.setInfo(10, 200);
    check(repeat.active() && repeat.interval() == 100, "a new rate applies to the held key");
    check(repeat.release(backspace) && !repeat.active(), "its own release does");
    check(!repeat.release(backspace), "once");

    check(repeat.press(backspace), "held again");
    repeat.stop();
    check(!repeat.active() && !repeat.release(backspace), "stopped before the release");

    check(repeat.press(backspace), "held again");
    repeat.setInfo(0, 400);
    check(!repeat.active() && !repeat.press(backspace), "a rate of 0 ends it and turns it off");
    repeat.setInfo(-1, -1);
    check(!repeat.press(backspace) && repeat.delay() == 0, "invalid values are off");
    repeat.setInfo(5000, 0);
    check(repeat.press(backspace) && repeat.interval() == 1, "never a zero interval");
}

void testLockHandshake()
{
    using vela::lock::LockHandshake;
    using Reply = LockHandshake::Reply;
    LockHandshake delayed;
    check(!delayed.canAuthenticate() && !delayed.answered(), "configured outputs alone cannot start authentication");
    delayed.confirm();
    check(delayed.canAuthenticate() && !delayed.succeeded(0), "locked permits authentication but is not an unlock");
    check(delayed.finish() == Reply::UnlockAndDestroy && delayed.answered(), "release a confirmed lock");
    check(!delayed.succeeded(-1) && delayed.succeeded(0), "success requires a completed Wayland roundtrip");
    check(!delayed.canAuthenticate() && delayed.finish() == Reply::None,
        "finished and a queued authentication result cannot answer twice");

    LockHandshake refused;
    check(refused.finish() == Reply::Destroy, "finished before locked requires plain destroy");
    refused.confirm();
    check(!refused.canAuthenticate() && refused.answered() && !refused.succeeded(0) && refused.finish() == Reply::None,
        "a late event cannot revive a refused lock");
}

} // namespace

int main()
{
    // An exception escaping a test case is a failure to report, not a crash.
    try {
        testSecretBuffer();
        testPasswordField();
        testKeyRepeat();
        testLockHandshake();
        testPamConversation();
        testAuthenticatorLifecycle();
        testShmPool();
        testCoreDumps();
    } catch (const std::exception& error) {
        std::cerr << "lock security: unexpected exception: " << error.what() << "\n";
        return 1;
    } catch (...) {
        std::cerr << "lock security: unexpected exception\n";
        return 1;
    }
    if (failures == 0) {
        std::cout << "lock security: all tests passed\n";
    }
    return failures == 0 ? 0 : 1;
}
