// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The password must not stay in freed heap memory (docs/polkit-agent.md §9).
// This binary replaces operator new and delete: while a test is "watching",
// every block freed is searched for the password before it goes back to
// malloc. Its own executable, so the other tests keep the usual allocator.
//
// Only what goes through C++ new and delete is searched: Vela's code here.
// What C libraries allocate with malloc (GLib, libpolkit-agent-1, PAM) and
// Qt's own strings in the prompt are outside this test.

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

// The passwords tried: one long enough for the heap, one with the characters
// the protocol escapes in the middle, and one short enough for a string's
// own buffer, so that only the lines carrying it reach the heap.
constexpr std::string_view kPasswords[] = {
    "vela-secret-0123456789abcdef"sv,
    "vela-secret-0123\\4567\n89ab\rcdef"sv,
    "p\\w\n7!"sv,
};

// Read by operator delete: no allocation, no locks. The password as it is,
// and as the protocol escapes it: the lines carry that form.
bool g_watching = false;
std::string_view g_needles[2];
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

bool holdsPassword(const void* data, size_t size) noexcept
{
    for (std::string_view needle : g_needles) {
        if (!needle.empty() && memmem(data, size, needle.data(), needle.size())) {
            return true;
        }
    }
    return false;
}

void release(void* data) noexcept
{
    if (!data) {
        return;
    }
    char* base = static_cast<char*>(data) - kHeader;
    const size_t size = *reinterpret_cast<size_t*>(base);
    if (g_watching && holdsPassword(data, size)) {
        ++g_leaks;
    }
    std::free(base);
}

// Watches the frees made during its lifetime for one password. Its escaped
// copy is made before the watch starts and freed after it ends.
class Watch {
public:
    explicit Watch(std::string_view password = kPasswords[0])
        : m_escaped(escape(password))
    {
        g_needles[0] = password;
        g_needles[1] = m_escaped;
        g_leaks = 0;
        g_watching = true;
    }
    ~Watch() { g_watching = false; }
    Watch(const Watch&) = delete;
    Watch& operator=(const Watch&) = delete;

    size_t leaks() const { return g_leaks; }
    std::string_view escaped() const { return m_escaped; }

private:
    std::string m_escaped;
};

// Memcheck and Valgrind's other tools load their own malloc and operator new
// into the program this way.
bool underValgrind()
{
    const char* preload = std::getenv("LD_PRELOAD");
    return preload && std::strstr(preload, "/vgpreload_");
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

// The search needs the allocator above. Valgrind puts its own operator new
// and delete in place of it: the watch would see nothing, so under Valgrind
// the tests skip. Anywhere else, an allocator that isn't this one is a
// failure: the tests would pass without looking.
class Secret : public ::testing::Test {
protected:
    void SetUp() override
    {
        const size_t before = g_allocations;
        char* probe = new char[1];
        asm volatile("" : : "r"(probe) : "memory");
        delete[] probe;
        if (g_allocations != before) {
            return;
        }
        if (underValgrind()) {
            GTEST_SKIP() << "Valgrind replaces this test's operator new";
        }
        FAIL() << "operator new is not this test's own: the watch would see nothing";
    }
};

TEST_F(Secret, TheWatchSeesAFreedCopy)
{
    // The test of the tests: without a wipe, the copy is found, also when
    // only its escaped form is on the heap (a short one included).
    for (std::string_view password : kPasswords) {
        Watch watch(password);
        {
            std::string copy;
            copy.reserve(64);
            copy.append(watch.escaped());
            // The block must really exist: the compiler may drop a new/delete pair.
            asm volatile("" : : "r"(copy.data()) : "memory");
        }
        EXPECT_EQ(watch.leaks(), 1u) << password;
    }
}

TEST_F(Secret, WipedStringLeavesNothing)
{
    Watch watch;
    {
        std::string copy(kPasswords[0]);
        wipe(copy);
    }
    EXPECT_EQ(watch.leaks(), 0u);
}

TEST_F(Secret, EncodedResponseLeavesNothing)
{
    // What the prompt does with the answer: escaping goes straight into the
    // line, whose size is exact. A backslash makes the escaped text longer.
    for (std::string_view password : kPasswords) {
        Watch watch(password);
        for (std::string_view suffix : { ""sv, "\\"sv, "\n\\\r"sv }) {
            std::string answer;
            answer.reserve(password.size() + suffix.size()); // the test's own copy mustn't grow
            answer.append(password);
            answer += suffix;
            std::string line = encode("response", answer);
            wipe(answer);
            wipe(line);
        }
        EXPECT_EQ(watch.leaks(), 0u) << password;
    }
}

TEST_F(Secret, LineBufferGrowingLeavesNothing)
{
    // The answer, then more than the buffer holds: growing must not free the
    // old block as it is.
    const std::string more(8192, 'x');
    for (std::string_view password : kPasswords) {
        Watch watch(password);
        {
            LineBuffer buffer;
            buffer.append("response ");
            buffer.append(watch.escaped());
            buffer.append(more);
            buffer.append("\n");
            std::string line;
            ASSERT_TRUE(buffer.next(line));
            EXPECT_NE(line.find(watch.escaped()), std::string::npos);
            wipe(line);
        }
        EXPECT_EQ(watch.leaks(), 0u) << password;
    }
}

TEST_F(Secret, LineBufferLeavesNoTailBehind)
{
    // A short line after the answer: what's left moves to the front, and the
    // answer's bytes past the new end must not stay there.
    for (std::string_view password : kPasswords) {
        Watch watch(password);
        {
            LineBuffer buffer;
            buffer.append("response ");
            buffer.append(watch.escaped());
            buffer.append("\ncancel\n");
            std::string line;
            ASSERT_TRUE(buffer.next(line));
            wipe(line);
            ASSERT_TRUE(buffer.next(line));
            EXPECT_EQ(line, "cancel");
        }
        EXPECT_EQ(watch.leaks(), 0u) << password;
    }
}

namespace {

struct Session : AuthSession {
    std::string_view expected;
    std::string* received = nullptr;
    void respond(std::string& answer) override
    {
        *received = answer == expected ? "the password" : "something else";
        wipe(answer);
    }
    void cancel() override { }
};

struct OnePrompt : Prompt {
    void send(const std::string&) override { }
};

struct QuietBackend : Backend {
    std::string_view expected;
    std::string received;
    Prompt::Events promptEvents;
    std::vector<std::function<void()>> deferred;

    std::unique_ptr<AuthSession> startSession(const Identity&, const std::string&, AuthSession::Events) override
    {
        auto session = std::make_unique<Session>();
        session->expected = expected;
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
    for (std::string_view password : kPasswords) {
        QuietBackend backend;
        backend.expected = password;
        Agent agent { backend };
        Request request;
        request.cookie = "c1";
        request.actionId = "org.example.action";
        request.identities = { { 1000, "me", "me name", { } } };
        agent.begin(std::move(request), [](Outcome) { });
        backend.run();
        ASSERT_TRUE(backend.promptEvents.line);

        Watch watch(password);
        std::string line = encode("response", password);
        line.pop_back();
        backend.promptEvents.line(line);
        backend.run();
        wipe(line);
        EXPECT_EQ(watch.leaks(), 0u) << password;
        EXPECT_EQ(backend.received, "the password") << password;
    }
}
