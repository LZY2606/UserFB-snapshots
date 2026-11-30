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

#include "feedback_gate.h"

#include "common.h" // CSeqNo

namespace srt
{

// The LITE ACK carries exactly one 32-bit field: the acknowledged
// sequence number. Must match CUDT::SEND_LITE_ACK.
static const size_t SRT_LITE_ACK_PAYLOAD_LEN = sizeof(int32_t);

FeedbackGate::FeedbackGate()
    : m_enabled(false)
    , m_quiet()
    , m_probe()
    , m_armed(false)
    , m_origin()
    , m_gated(false)
    , m_has_grant(false)
    , m_last_grant()
{
}

bool FeedbackGate::validConfig(int quiet_ms, int probe_ms)
{
    if (quiet_ms == 0 && probe_ms == 0)
        return true; // disabled

    if (quiet_ms < MIN_QUIET_MS || quiet_ms > MAX_QUIET_MS)
        return false;

    if (probe_ms < 1 || probe_ms > quiet_ms)
        return false;

    return true;
}

void FeedbackGate::resetRuntimeState()
{
    m_armed      = false;
    m_origin     = time_point();
    m_gated      = false;
    m_has_grant  = false;
    m_last_grant = time_point();
}

bool FeedbackGate::configure(int quiet_ms, int probe_ms)
{
    if (!validConfig(quiet_ms, probe_ms))
        return false;

    sync::ScopedLock l(m_Lock);
    m_enabled = !(quiet_ms == 0 && probe_ms == 0);
    m_quiet   = sync::milliseconds_from(quiet_ms);
    m_probe   = sync::milliseconds_from(probe_ms);
    // Never carry old credits or timing over a configuration switch.
    resetRuntimeState();
    return true;
}

bool FeedbackGate::isEnabled() const
{
    sync::ScopedLock l(m_Lock);
    return m_enabled;
}

void FeedbackGate::getConfig(int& w_quiet_ms, int& w_probe_ms) const
{
    sync::ScopedLock l(m_Lock);
    w_quiet_ms = m_enabled ? (int) sync::count_milliseconds(m_quiet) : 0;
    w_probe_ms = m_enabled ? (int) sync::count_milliseconds(m_probe) : 0;
}

bool FeedbackGate::maySelect(const time_point& now, bool has_candidate, time_point& w_resume_at)
{
    sync::ScopedLock l(m_Lock);

    if (!m_enabled || !m_armed)
        return true;

    // An empty candidate must not consume a credit; let the regular
    // "nothing to send" handling run.
    if (!has_candidate)
        return true;

    if (now < m_origin + m_quiet)
        return true; // still within the tolerated silence

    if (!m_gated)
        return true; // entering the gate: allow one packet immediately

    if (m_has_grant && now - m_last_grant < m_probe)
    {
        // Definite deadline for the next attempt. Late wakeups do not
        // accumulate credits: the grant is stamped with the actual
        // selection time in noteSelected().
        w_resume_at = m_last_grant + m_probe;
        return false;
    }

    return true;
}

void FeedbackGate::noteSelected(const time_point& now)
{
    sync::ScopedLock l(m_Lock);

    if (!m_enabled)
        return;

    if (!m_armed)
    {
        // The silence timing starts at the first selected packet.
        m_armed  = true;
        m_origin = now;
        return;
    }

    if (m_gated || now >= m_origin + m_quiet)
    {
        m_gated      = true;
        m_has_grant  = true;
        m_last_grant = now;
    }
}

bool FeedbackGate::noteFullAck(const time_point& now)
{
    sync::ScopedLock l(m_Lock);

    if (!m_enabled)
        return false;

    const bool was_gated = m_gated;

    if (m_armed)
    {
        // An advancing full ACK restarts the silence timing and
        // restores the normal pace. Credits missed during the silence
        // are not repaid.
        m_origin     = now;
        m_gated      = false;
        m_has_grant  = false;
        m_last_grant = time_point();
    }

    return was_gated;
}

void FeedbackGate::noteIdle()
{
    sync::ScopedLock l(m_Lock);
    resetRuntimeState();
}

bool FeedbackGate::isArmed() const
{
    sync::ScopedLock l(m_Lock);
    return m_armed;
}

bool FeedbackGate::isGated() const
{
    sync::ScopedLock l(m_Lock);
    return m_gated;
}

bool feedbackGateIsLiteAck(size_t ack_payload_len)
{
    return ack_payload_len == SRT_LITE_ACK_PAYLOAD_LEN;
}

bool feedbackGateFullAckAdvances(int32_t last_full_ack, int32_t ack_seqno)
{
    return CSeqNo::seqoff(last_full_ack, ack_seqno) > 0;
}

} // namespace srt
