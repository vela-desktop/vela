// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The password must not stay in freed heap memory (docs/polkit-agent.md §9).
// This binary replaces operator new and delete: while a test is "watching",
// every block freed is searched for the secret before it goes back to malloc.
// Its own executable, so the other tests keep the usual allocator.

#include "../agent/agent.hpp"
#include "../protocol.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <cstring>
#include <new>
#include <string_view>

using namespace vela::polkit;
using namespace std::string_view_literals;

namespace {

// Longer than any small-string buffer, so it always lives on the heap.
constexpr char kSecret[] = "vela-secret-0123456789abcdef";
constexpr size_t kSecretSize = sizeof(kSecret) - 1;

// Read by operator delete: no allocation, no locks.
bool g_watching = false;
size_t g_leaks = 0;
size_t g_allocations = 0;

// Every block carries its size in front, so unsized delete can search
// exactly what was asked for (malloc_usable_size would read uninitialized
// bytes too). 16 bytes keep new's alignment.
constexpr size_t kHeader = 16;

void* allocate(size_t size)
{
    const size_t payload = size ? size : 1;
    void* base = std::malloc(kHeader + payload);
    if (!base) {
        throw std::bad_alloc();
    }
    // A block malloc hands back may still hold an earlier block's bytes, and
    // a string's spare capacity is never written: zeroed, the search on
    // delete finds only what was stored in this block.
    std::memset(static_cast<char*>(base) + kHeader, 0, payload);
    *static_cast<size_t*>(base) = size;
    ++g_allocations;
    return static_cast<char*>(base) + kHeader;
}

void release(void* data) noexcept
{
    if (!data) {
        return;
    }
    char* base = static_cast<char*>(data) - kHeader;
    const size_t size = *reinterpret_cast<size_t*>(base);
    if (g_watching && memmem(data, size, kSecret, kSecretSize)) {
        ++g_leaks;
    }
    std::free(base);
}

// Watches the frees made during its lifetime.
struct Watch {
    Watch()
    {
        g_leaks = 0;
        g_watching = true;
    }
    ~Watch() { g_watching = false; }
    size_t leaks() const { return g_leaks; }
};

std::string_view secret()
{
    return { kSecret, kSecretSize };
}

} // namespace

// clang-format off
void* operator new(size_t size) { return allocate(size); }
void* operator new[](size_t size) { return allocate(size); }
void* operator new(size_t size, const std::nothrow_t&) noexcept { try { return allocate(size); } catch (...) { return nullptr; } }
void* operator new[](size_t size, const std::nothrow_t&) noexcept { try { return allocate(size); } catch (...) { return nullptr; } }
void operator delete(void* data) noexcept { release(data); }
void operator delete[](void* data) noexcept { release(data); }
void operator delete(void* data, size_t) noexcept { release(data); }
void operator delete[](void* data, size_t) noexcept { release(data); }
void operator delete(void* data, const std::nothrow_t&) noexcept { release(data); }
void operator delete[](void* data, const std::nothrow_t&) noexcept { release(data); }
// clang-format on

// Valgrind's Memcheck puts its own operator new and delete in place of the
// ones above: the watch would see nothing, and the test of the tests fails
// for that alone. The search needs this allocator, so the tests skip.
class Secret : public ::testing::Test {
protected:
    void SetUp() override
    {
        const size_t before = g_allocations;
        char* probe = new char[1];
        asm volatile("" : : "r"(probe) : "memory");
        delete[] probe;
        if (g_allocations == before) {
            GTEST_SKIP() << "operator new is not this test's own (Valgrind?)";
        }
    }
};

TEST_F(Secret, TheWatchSeesAFreedCopy)
{
    // The test of the tests: without a wipe, the copy is found.
    Watch watch;
    {
        std::string copy(secret());
        // The block must really exist: the compiler may drop a new/delete pair.
        asm volatile("" : : "r"(copy.data()) : "memory");
    }
    EXPECT_EQ(watch.leaks(), 1u);
}

TEST_F(Secret, WipedStringLeavesNothing)
{
    Watch watch;
    {
        std::string copy(secret());
        wipe(copy);
    }
    EXPECT_EQ(watch.leaks(), 0u);
}

TEST_F(Secret, EncodedResponseLeavesNothing)
{
    // What the prompt does with the answer: escaping goes straight into the
    // line, whose size is exact. A backslash makes the escaped text longer.
    Watch watch;
    for (std::string_view suffix : { ""sv, "\\"sv, "\n\\\r"sv }) {
        std::string answer;
        answer.reserve(kSecretSize + suffix.size()); // the test's own copy mustn't grow
        answer.append(secret());
        answer += suffix;
        std::string line = encode("response", answer);
        wipe(answer);
        wipe(line);
    }
    EXPECT_EQ(watch.leaks(), 0u);
}

TEST_F(Secret, LineBufferGrowingLeavesNothing)
{
    // The answer, then more than the buffer holds: growing must not free the
    // old block as it is.
    const std::string more(8192, 'x');
    Watch watch;
    {
        LineBuffer buffer;
        buffer.append("response ");
        buffer.append(secret());
        buffer.append(more);
        buffer.append("\n");
        std::string line;
        ASSERT_TRUE(buffer.next(line));
        EXPECT_NE(line.find(secret()), std::string::npos);
        wipe(line);
    }
    EXPECT_EQ(watch.leaks(), 0u);
}

TEST_F(Secret, LineBufferLeavesNoTailBehind)
{
    // A short line after the answer: what's left moves to the front, and the
    // answer's bytes past the new end must not stay there.
    Watch watch;
    {
        LineBuffer buffer;
        buffer.append("response ");
        buffer.append(secret());
        buffer.append("\ncancel\n");
        std::string line;
        ASSERT_TRUE(buffer.next(line));
        wipe(line);
        ASSERT_TRUE(buffer.next(line));
        EXPECT_EQ(line, "cancel");
    }
    EXPECT_EQ(watch.leaks(), 0u);
}

namespace {

struct Session : AuthSession {
    std::string* received;
    void respond(std::string& answer) override
    {
        *received = answer == secret() ? "the secret" : "something else";
        wipe(answer);
    }
    void cancel() override { }
};

struct OnePrompt : Prompt {
    void send(const std::string&) override { }
};

struct QuietBackend : Backend {
    std::string received;
    Prompt::Events promptEvents;
    std::vector<std::function<void()>> deferred;

    std::unique_ptr<AuthSession> startSession(const Identity&, const std::string&, AuthSession::Events) override
    {
        auto session = std::make_unique<Session>();
        session->received = &received;
        return session;
    }
    std::unique_ptr<Prompt> startPrompt(Prompt::Events events) override
    {
        promptEvents = std::move(events);
        return std::make_unique<OnePrompt>();
    }
    void defer(std::function<void()> task) override { deferred.push_back(std::move(task)); }
    void run()
    {
        while (!deferred.empty()) {
            auto tasks = std::move(deferred);
            deferred.clear();
            for (auto& task : tasks) {
                task();
            }
        }
    }
};

} // namespace

TEST_F(Secret, AgentLeavesNothingOfTheResponse)
{
    // The line from the prompt is parsed, the answer goes to PAM: neither the
    // parsed message nor a copy may be freed with the password in it.
    QuietBackend backend;
    Agent agent { backend };
    Request request;
    request.cookie = "c1";
    request.actionId = "org.example.action";
    request.identities = { { 1000, "me", "me name", {} } };
    agent.begin(std::move(request), [](Outcome) {});
    backend.run();
    ASSERT_TRUE(backend.promptEvents.line);

    Watch watch;
    std::string line = encode("response", secret());
    line.pop_back();
    backend.promptEvents.line(line);
    backend.run();
    wipe(line);
    EXPECT_EQ(watch.leaks(), 0u);
    EXPECT_EQ(backend.received, "the secret");
}
