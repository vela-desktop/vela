// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// PAM conversation and managed authentication thread for vela-lock.
//
// - pamConversation() only answers PAM_PROMPT_ECHO_OFF with the password,
//   refuses PAM_PROMPT_ECHO_ON so the password is never sent in the clear to
//   unexpected prompts, checks allocation failures, and wipes any partial
//   copies before freeing on error.
// - Authenticator runs PAM on a single joinable worker thread, wipes secrets on
//   every exit path, and guarantees no completion callback runs after
//   shutdown(). inFlight() turns false right before the callback runs, so a
//   check the callback hands to another thread can start at once (not from
//   the worker itself: start() joins it); shutdown() still waits for a
//   callback that has begun. A callback that throws is contained and its
//   result dropped (fail closed).

#include "secret.h"

#include <security/pam_appl.h>
#include <unistd.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

namespace vela::lock {

inline void freePamResponses(pam_response* replies, int count) noexcept
{
    if (!replies) {
        return;
    }
    for (int i = 0; i < count; ++i) {
        if (replies[i].resp) {
            // Each reply is a copy of a SecretBuffer: never longer than its capacity.
            wipeMemory(replies[i].resp, ::strnlen(replies[i].resp, SecretBuffer::kMaxBytes + 1));
            std::free(replies[i].resp);
            replies[i].resp = nullptr;
        }
    }
    std::free(replies);
}

inline int pamConversationWithAllocator(int count, const pam_message** messages, pam_response** responses,
    const SecretBuffer* secret, char* (*duplicate)(const char*)) noexcept
{
    if (!responses) {
        return PAM_CONV_ERR;
    }
    *responses = nullptr;
    if (count <= 0 || count > PAM_MAX_NUM_MSG || !messages || !secret || !duplicate) {
        return PAM_CONV_ERR;
    }
    auto* replies = static_cast<pam_response*>(std::calloc(size_t(count), sizeof(pam_response)));
    if (!replies) {
        return PAM_BUF_ERR;
    }
    for (int i = 0; i < count; ++i) {
        if (!messages[i]) {
            freePamResponses(replies, i);
            return PAM_CONV_ERR;
        }
        switch (messages[i]->msg_style) {
        case PAM_PROMPT_ECHO_OFF: {
            char* copy = duplicate(secret->c_str());
            if (!copy) {
                freePamResponses(replies, i);
                return PAM_BUF_ERR;
            }
            replies[i].resp = copy;
            break;
        }
        case PAM_PROMPT_ECHO_ON:
            // Never leak the password into an echo-on prompt (e.g. username or OTP).
            freePamResponses(replies, i);
            return PAM_CONV_ERR;
        case PAM_ERROR_MSG:
        case PAM_TEXT_INFO: break;
        default: freePamResponses(replies, i); return PAM_CONV_ERR;
        }
    }
    *responses = replies;
    return PAM_SUCCESS;
}

inline int pamConversation(int count, const pam_message** messages, pam_response** responses, void* data) noexcept
{
    return pamConversationWithAllocator(count, messages, responses, static_cast<const SecretBuffer*>(data), ::strdup);
}

// Failures of the verifier must not be reported as a mistyped password.
enum class AuthResult { Unavailable, Rejected, Accepted };

inline AuthResult pamResult(int status) noexcept
{
    switch (status) {
    case PAM_SUCCESS: return AuthResult::Accepted;
    case PAM_AUTH_ERR:
    case PAM_USER_UNKNOWN:
    case PAM_MAXTRIES: return AuthResult::Rejected;
    default: return AuthResult::Unavailable;
    }
}

class Authenticator {
public:
    using Backend = std::function<AuthResult(const std::string& user, SecretBuffer& secret)>;
    using Callback = std::function<void(AuthResult)>;

    explicit Authenticator(Backend backend = defaultPamBackend())
        : m_backend(std::move(backend))
    {
    }

    ~Authenticator() { shutdown(); }

    Authenticator(const Authenticator&) = delete;
    Authenticator& operator=(const Authenticator&) = delete;

    bool start(std::string user, SecretBuffer secret, Callback onFinished)
    {
        if (m_shuttingDown.load(std::memory_order_acquire) || user.empty() || !m_backend) {
            secret.clear();
            return false;
        }
        if (m_inFlight.exchange(true, std::memory_order_acq_rel)) {
            secret.clear();
            return false;
        }
        if (m_worker.joinable()) {
            m_worker.join();
        }
        try {
            m_worker = std::thread(
                [this, user = std::move(user), secret = std::move(secret), callback = std::move(onFinished)]() mutable {
                    AuthResult result = AuthResult::Unavailable;
                    try {
                        result = m_backend(user, secret);
                    } catch (...) {
                        result = AuthResult::Unavailable;
                    }
                    secret.clear();
                    // inFlight clears before the callback, so whatever the
                    // callback starts (the GUI accepting the next password)
                    // finds the authenticator ready for start(). Under the
                    // mutex: a caller that sees !inFlight() and then calls
                    // shutdown() waits for the callback, and loses no result.
                    std::lock_guard<std::mutex> lock(m_callbackMutex);
                    m_inFlight.store(false, std::memory_order_release);
                    if (!m_shuttingDown.load(std::memory_order_acquire) && callback) {
                        // A throwing callback must not escape the worker
                        // (std::terminate). Its result is dropped: the lock
                        // stays as it is, which fails closed.
                        try {
                            callback(result);
                        } catch (...) {
                            m_callbackFailures.fetch_add(1, std::memory_order_relaxed);
                        }
                    }
                });
        } catch (...) {
            m_inFlight.store(false, std::memory_order_release);
            return false;
        }
        return true;
    }

    bool inFlight() const noexcept { return m_inFlight.load(std::memory_order_acquire); }

    // True once shutdown() has begun: from then on no callback runs.
    bool shuttingDown() const noexcept { return m_shuttingDown.load(std::memory_order_acquire); }

    // Completion callbacks that threw (and whose result was dropped).
    int callbackFailures() const noexcept { return m_callbackFailures.load(std::memory_order_relaxed); }

    void shutdown()
    {
        {
            std::lock_guard<std::mutex> lock(m_callbackMutex);
            m_shuttingDown.store(true, std::memory_order_release);
        }
        if (m_worker.joinable()) {
            m_worker.join();
        }
    }

    static AuthResult authenticatePam(
        const std::string& user, SecretBuffer& secret, const char* serviceOverride = nullptr) noexcept
    {
        if (user.empty()) {
            secret.clear();
            return AuthResult::Unavailable;
        }
        const char* service =
            serviceOverride ? serviceOverride : (::access("/etc/pam.d/vela-lock", F_OK) == 0 ? "vela-lock" : "login");
        const pam_conv conversation { pamConversation, &secret };
        pam_handle_t* handle = nullptr;
        const int startStatus = pam_start(service, user.c_str(), &conversation, &handle);
        int endStatus = startStatus;
        AuthResult result = AuthResult::Unavailable;
        if (startStatus == PAM_SUCCESS && handle) {
            const int authStatus = pam_authenticate(handle, 0);
            endStatus = authStatus;
            result = pamResult(authStatus);
            if (result == AuthResult::Accepted) {
                pam_setcred(handle, PAM_REFRESH_CRED);
            }
        }
        if (handle) {
            pam_end(handle, endStatus);
        }
        secret.clear();
        return result;
    }

    static Backend defaultPamBackend()
    {
        return [](const std::string& user, SecretBuffer& secret) { return authenticatePam(user, secret); };
    }

private:
    Backend m_backend;
    std::thread m_worker;
    std::atomic<bool> m_inFlight { false };
    std::atomic<bool> m_shuttingDown { false };
    std::atomic<int> m_callbackFailures { 0 };
    std::mutex m_callbackMutex;
};

} // namespace vela::lock
