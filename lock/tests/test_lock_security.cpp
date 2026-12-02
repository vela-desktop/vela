// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Unit tests for vela-lock's secret wiping (secret.h).
// Pure C++20: runs without Qt, a Wayland server, or system PAM.

#include "../secret.h"

#include <cstring>
#include <iostream>
#include <string>

namespace {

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

} // namespace

int main()
{
    testSecretBuffer();
    if (failures == 0) {
        std::cout << "lock security: all tests passed\n";
    }
    return failures == 0 ? 0 : 1;
}
