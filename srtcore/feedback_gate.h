/*
 * SRT - Secure, Reliable, Transport
 * Copyright (c) 2018 Haivision Systems Inc.
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 *
 */

/*****************************************************************************
Written by
   Haivision Systems Inc.
 *****************************************************************************/

#ifndef INC_SRT_FEEDBACK_GATE_H
#define INC_SRT_FEEDBACK_GATE_H

#include <stddef.h>
#include <stdint.h>

#include "sync.h"

namespace srt
{

/// Optional feedback silence protection for live/message senders.
///
/// When the peer temporarily stops delivering full ACKs that advance
/// the full-ACK frontier, the connection is kept alive, but both fresh
/// (original) transmission and retransmission are throttled down to a
/// configurable probe pace so that the sender does not keep burning
/// bandwidth into a silent peer.
///
/// The silence timing starts at the first successfully selected data
/// packet and is restarted only by a full ACK that strictly advances
/// the full-ACK frontier (LITE ACKs, repeated full ACKs, NAKs and
/// keepalives do not touch it). Once the quiet period elapses without
/// such an ACK, the gate engages: one packet is allowed immediately,
/// and every further selection must be at least the probe interval
/// after the previous one. Fresh packets and retransmissions share a
/// single credit. An advancing full ACK restores the normal pace at
/// once; credits missed during the silence are not repaid. When there
/// is nothing in flight and nothing buffered to send, the timing is
/// released and re-arms on the next selection.
///
/// All decision entries take an explicit monotonic time point so that
/// production scheduling (which passes the real clock) and regression
/// tests (which pass controlled time) share the same code path.
class FeedbackGate
{
public:
    typedef sync::steady_clock::time_point time_point;
    typedef sync::steady_clock::duration   duration;

    // Configuration limits in milliseconds.
    static const int MIN_QUIET_MS = 50;
    static const int MAX_QUIET_MS = 60000;

    FeedbackGate();

    /// Validates a (quiet_ms, probe_ms) combination.
    /// quiet_ms == probe_ms == 0 disables the gate. Otherwise
    /// quiet_ms must be in [MIN_QUIET_MS, MAX_QUIET_MS] and
    /// probe_ms in [1, quiet_ms].
    static bool validConfig(int quiet_ms, int probe_ms);

    /// Applies a new configuration. Returns false and fully preserves
    /// the previous state when the combination is invalid. A success-
    /// ful (re)configuration - including disabling - drops all runtime
    /// state so that no stale credits survive a switch.
    bool configure(int quiet_ms, int probe_ms);

    bool isEnabled() const;
    void getConfig(int& w_quiet_ms, int& w_probe_ms) const;

    // --- Narrow internal entries, shared by CUDT and the regression ---
    // --- tests. All take an explicit monotonic time.                ---

    /// Called from the send path before a packet candidate is
    /// extracted. An empty candidate (@a has_candidate == false) never
    /// consumes a credit and never arms the timer, and is always let
    /// through to the regular "nothing to send" handling.
    /// @return true when the selection may proceed. When false is
    ///         returned, @a w_resume_at receives a definite time point
    ///         for the next selection attempt.
    bool maySelect(const time_point& now, bool has_candidate, time_point& w_resume_at);

    /// Called from the send path after a packet was actually extracted
    /// for sending. Arms the silence timer on the first selection and
    /// consumes the shared probe credit while gated.
    void noteSelected(const time_point& now);

    /// Called when a full ACK that strictly advanced the full-ACK
    /// frontier was accepted. Restarts the silence timing and restores
    /// the normal sending pace immediately; credits missed during the
    /// silence are not repaid.
    /// @return true when the gate was actively throttling, so that the
    ///         caller can wake up the sender.
    bool noteFullAck(const time_point& now);

    /// Called when there are no packets in flight and no buffered data
    /// waiting to be sent. Releases the silence timing; it re-arms on
    /// the next selection.
    void noteIdle();

    // Introspection (diagnostics and tests).
    bool isArmed() const;
    bool isGated() const;

private:
    void resetRuntimeState(); // caller must hold m_Lock

    mutable sync::Mutex m_Lock;

    bool     m_enabled;
    duration m_quiet; // silence tolerated before gating
    duration m_probe; // minimum spacing between selections while gated

    bool       m_armed;      // silence timing is running
    time_point m_origin;     // start of the current silence period
    bool       m_gated;      // quiet period elapsed, probe pacing in force
    bool       m_has_grant;  // a probe credit was consumed while gated
    time_point m_last_grant; // time of the last selection while gated
};

/// True when an ACK control payload length denotes a LITE ACK (only
/// the acknowledged sequence number, no full ACK fields). LITE ACKs
/// must never reset the feedback gate, but they remain valid packets
/// for the regular ACK/losslist/window accounting.
bool feedbackGateIsLiteAck(size_t ack_payload_len);

/// True when a full ACK carrying @a ack_seqno strictly advances the
/// full-ACK frontier @a last_full_ack. Handles the 31-bit sequence
/// number wraparound.
bool feedbackGateFullAckAdvances(int32_t last_full_ack, int32_t ack_seqno);

} // namespace srt

#endif // INC_SRT_FEEDBACK_GATE_H
