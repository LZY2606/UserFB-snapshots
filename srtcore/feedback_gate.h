/*
 * SRT - Secure, Reliable, Transport
 * Copyright (c) 2024 Haivision Systems Inc.
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 *
 */

#ifndef INC_SRT_FEEDBACK_GATE_H
#define INC_SRT_FEEDBACK_GATE_H

#include <cstddef>

#include "common.h"
#include "sync.h"

namespace srt
{

// FeedbackGate implements the optional "feedback silence protection" of a live
// sender. While enabled, the gate watches for a period (quiet_ms) during which
// no FULL ACK advancing the acknowledged sequence frontier is received. Once
// that period elapses, both original transmissions and retransmissions are
// paced out at a fixed probe rhythm (probe_ms) so that a peer that stopped
// acknowledging cannot make the sender drain the available bandwidth.
//
// The class keeps only timing state. It never touches the sending buffer, the
// loss list, sequence numbers or statistics: the caller (CUDT) remains in
// charge of every accounting action and consults the gate before committing a
// packet selection. All entry points take an explicit monotonically increasing
// time point so that production scheduling and regression tests share the very
// same code; the public callers read the real steady clock only to delegate
// here.
//
// The object is internally synchronized. In production every transition is
// additionally serialized by CUDT::m_RecvAckLock, which also guards the ACK
// frontier and packet selection; the embedded mutex keeps standalone use (and
// configuration changes racing with scheduling) correct on its own.
class FeedbackGate
{
public:
    typedef sync::steady_clock::time_point time_point;
    typedef sync::steady_clock::duration   duration;

    // Accepted configuration ranges, mirroring the public API contract.
    static const int QUIET_MS_MIN = 50;
    static const int QUIET_MS_MAX = 60000;
    static const int PROBE_MS_MIN = 1;

    FeedbackGate();

    // Replace the active configuration. (0, 0) disables the gate and drops all
    // timing state, so re-enabling it later starts a fresh quiet period. Any
    // previously accumulated probe credit is discarded as well. Returns false
    // and leaves the object untouched when the parameters are invalid.
    bool configure(int quiet_ms, int probe_ms);

    // Pure parameter validation used by both the C API and configure().
    // (0, 0) disables; otherwise quiet_ms must be in [50, 60000] and
    // probe_ms in [1, quiet_ms].
    static bool validConfig(int quiet_ms, int probe_ms);

    bool enabled() const;
    int  quietMs() const;
    int  probeMs() const;

    // Arm the quiet timer at @a now on the first packet that was actually
    // selected for sending. Successful selections while the timer is already
    // armed (including gated probe packets) are recorded through noteSent().
    void noteSelection(const time_point& now);

    // Disarm the quiet timer. Called when there is neither an in-flight packet
    // nor data waiting to be sent. The next selection re-arms the timer from
    // scratch.
    void noteIdle();

    // Reset the quiet period because a FULL ACK strictly advanced the
    // acknowledged frontier. LITE ACKs, repeated FULL ACKs, NAKs and
    // keepalives must not call this.
    void noteAdvancingAck(const time_point& now);

    // True when a packet may be selected right now at @a now. When the gate is
    // disabled or the quiet period has not elapsed yet, selection keeps its
    // normal rhythm and the gate only tracks timing. While gating, a single
    // probe credit is granted immediately upon entering the gated region, and
    // afterwards two committed selections must be at least probe_ms apart.
    // Late wakeups do not accumulate credits.
    bool canSelect(const time_point& now) const;

    // Commit a selection that was granted by canSelect(). This records the
    // time from which the next probe interval is measured. It must not be
    // called for a selection that was rejected, so rejected candidates keep
    // every buffer/loss/statistic record intact.
    void noteSent(const time_point& now);

    // Absolute time of the next opportunity to select, or a zero time point
    // when the gate does not require a wakeup (disabled, quiet period running
    // or currently holding a usable credit). The caller always gets a finite
    // deadline while gating with no credit at hand.
    time_point nextWakeup(const time_point& now) const;

    // True once the quiet period has elapsed and the probe rhythm is active.
    bool gated(const time_point& now) const;

    // True while the quiet timer is running.
    bool armed() const;

private:
    static duration quietDuration(int quiet_ms) { return sync::milliseconds_from(quiet_ms); }
    static duration probeDuration(int probe_ms) { return sync::milliseconds_from(probe_ms); }

    // Unlocked variants of the state queries, used internally.
    bool gatedNoLock(const time_point& now) const;
    bool canSelectNoLock(const time_point& now) const;

    mutable sync::Mutex m_lock;

    bool m_enabled;
    int  m_quietMs;
    int  m_probeMs;

    bool       m_armed;      // quiet timer is running
    time_point m_quietStart; // beginning of the quiet period
    time_point m_lastSent;   // last committed selection, zero if none
    time_point m_gateEntry;  // entry into the gated region, zero outside
};

} // namespace srt

#endif // INC_SRT_FEEDBACK_GATE_H
