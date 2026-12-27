// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

namespace vela::lock {

// ext-session-lock-v1 can configure an output and deliver input before all
// outputs are locked. Only the compositor's locked event grants the lock.
class LockHandshake {
public:
    enum class Reply { None, Destroy, UnlockAndDestroy };

    void confirm()
    {
        if (m_phase == Phase::Waiting) {
            m_phase = Phase::Locked;
        }
    }

    bool canAuthenticate() const { return m_phase == Phase::Locked; }
    bool answered() const { return m_phase == Phase::Refused || m_phase == Phase::UnlockSent; }

    // Called on finished, or after successful authentication. One destructor
    // even if finished races with the queued authentication result.
    Reply finish()
    {
        if (answered()) {
            return Reply::None;
        }
        if (m_phase == Phase::Waiting) {
            m_phase = Phase::Refused;
            return Reply::Destroy;
        }
        m_phase = Phase::UnlockSent;
        return Reply::UnlockAndDestroy;
    }

    bool succeeded(int roundtrip) const { return m_phase == Phase::UnlockSent && roundtrip >= 0; }

private:
    enum class Phase { Waiting, Locked, Refused, UnlockSent };
    Phase m_phase = Phase::Waiting;
};

} // namespace vela::lock
