// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Unit tests for vela-lock's secret wiping (secret.h) and PAM conversation and
// worker lifecycle (pam_auth.h).
// Pure C++20: runs without Qt, a Wayland server, or system PAM.

#include "../pam_auth.h"
#include "../secret.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>

namespace {

using vela::lock::Authenticator;
using vela::lock::freePamResponses;
using vela::lock::pamConversation;
using vela::lock::pamConversationWithAllocator;
using vela::lock::SecretBuffer;

int failures = 0;

void check(bool condition, const std::string& description)
{
    if (!condition) {
        std::cerr << "FAIL: " << description << '\n';
        ++failures;
    }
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
    // 1. Successful auth passes username and secret, wipes secret before callback.
    {
        std::string observedUser;
        std::string observedSecret;
        std::atomic<int> callbackCalls { 0 };
        std::atomic<bool> callbackOk { false };

        Authenticator auth([&](const std::string& user, SecretBuffer& secret) {
            observedUser = user;
            observedSecret = std::string(secret.view());
            return true;
        });

        SecretBuffer pass;
        check(pass.append("hunter2", 7), "build password");
        check(auth.start("alice", std::move(pass),
                  [&](bool ok) {
                      // A slow callback: inFlight() must stay true until it
                      // returns, or a shutdown() right after would drop it.
                      std::this_thread::sleep_for(std::chrono::milliseconds(20));
                      callbackOk.store(ok);
                      callbackCalls.fetch_add(1);
                  }),
            "starts auth");
        while (auth.inFlight()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        check(callbackCalls.load() == 1, "inFlight() stays true until the callback has run");
        auth.shutdown();
        check(observedUser == "alice", "passes username by value");
        check(observedSecret == "hunter2", "passes secret to backend");
        check(callbackCalls.load() == 1 && callbackOk.load(), "invokes callback once with result");
    }

    // 2. Empty username is rejected without invoking backend and wipes secret.
    {
        std::atomic<int> backendCalls { 0 };
        Authenticator auth([&](const std::string&, SecretBuffer&) {
            backendCalls.fetch_add(1);
            return true;
        });
        SecretBuffer pass;
        pass.append("secret", 6);
        check(!auth.start("", std::move(pass), [](bool) {}), "rejects empty username");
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
            return true;
        });

        SecretBuffer first;
        first.append("first", 5);
        check(auth.start("bob", std::move(first), [&](bool) { callbackCalls.fetch_add(1); }), "starts slow auth");
        while (!entered.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        SecretBuffer second;
        second.append("second", 6);
        check(!auth.start("bob", std::move(second), [&](bool) { callbackCalls.fetch_add(1); }),
            "rejects overlapping auth while in-flight");

        // Release worker shortly after shutdown() begins waiting to join.
        std::thread releaser([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            release.store(true);
        });
        auth.shutdown();
        releaser.join();
        check(callbackCalls.load() == 0, "shutdown suppresses late completion callback");

        SecretBuffer afterShutdown;
        afterShutdown.append("late", 4);
        check(!auth.start("bob", std::move(afterShutdown), [&](bool) { callbackCalls.fetch_add(1); }),
            "rejects auth after shutdown");
    }
}

} // namespace

int main()
{
    testSecretBuffer();
    testPamConversation();
    testAuthenticatorLifecycle();
    if (failures == 0) {
        std::cout << "lock security: all tests passed\n";
    }
    return failures == 0 ? 0 : 1;
}
