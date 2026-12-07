/*
 * SRT - Secure, Reliable, Transport
 * Copyright (c) 2024 Haivision Systems Inc.
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 *
 */

#include "platform_sys.h"

#include "feedback_gate.h"

namespace srt {

using namespace srt::sync;

FeedbackGate::FeedbackGate()
    : m_lock()
    , m_enabled(false)
    , m_quietMs(0)
    , m_probeMs(0)
    , m_armed(false)
    , m_quietStart()
    , m_lastSent()
    , m_gateEntry()
{
}

bool FeedbackGate::validConfig(int quiet_ms, int probe_ms)
{
    // (0, 0) disables the protection.
    if (quiet_ms == 0 && probe_ms == 0)
        return true;

    // Any other mixed-zero combination is invalid.
    if (quiet_ms <= 0 || probe_ms <= 0)
        return false;

    if (quiet_ms < QUIET_MS_MIN || quiet_ms > QUIET_MS_MAX)
        return false;

    if (probe_ms < PROBE_MS_MIN || probe_ms > quiet_ms)
        return false;

    return true;
}

bool FeedbackGate::configure(int quiet_ms, int probe_ms)
{
    if (!validConfig(quiet_ms, probe_ms))
        return false;

    ScopedLock guard(m_lock);

    m_enabled = !(quiet_ms == 0 && probe_ms == 0);
    m_quietMs = quiet_ms;
    m_probeMs = probe_ms;

    // A configuration change must never leave stale timing state or an
    // outstanding probe credit behind, and it must not deadlock the sender:
    // reset every timer. The next successful selection re-arms the quiet
    // period from scratch and a gated entry grants its immediate first probe.
    m_armed      = false;
    m_quietStart = time_point();
    m_lastSent   = time_point();
    m_gateEntry  = time_point();

    return true;
}

bool FeedbackGate::enabled() const
{
    ScopedLock guard(m_lock);
    return m_enabled;
}

int FeedbackGate::quietMs() const
{
    ScopedLock guard(m_lock);
    return m_quietMs;
}

int FeedbackGate::probeMs() const
{
    ScopedLock guard(m_lock);
    return m_probeMs;
}

void FeedbackGate::noteSelection(const time_point& now)
{
    ScopedLock guard(m_lock);
    if (!m_enabled || m_armed)
        return;

    // The quiet period starts at the first packet actually selected for
    // sending. Reset any leftover gated state as well.
    m_armed      = true;
    m_quietStart = now;
    m_gateEntry  = time_point();
    m_lastSent   = time_point();
}

void FeedbackGate::noteIdle()
{
    ScopedLock guard(m_lock);

    // Nothing in flight and nothing pending: stop measuring until data flows
    // again, at which point noteSelection() re-arms a fresh period.
    m_armed      = false;
    m_quietStart = time_point();
    m_lastSent   = time_point();
    m_gateEntry  = time_point();
}

void FeedbackGate::noteAdvancingAck(const time_point& now)
{
    ScopedLock guard(m_lock);
    if (!m_enabled)
        return;

    // A strictly advancing FULL ACK restores the normal rhythm immediately.
    // Probe credit accumulated during silence is not repaid: restart the
    // quiet measurement from this instant and clear the gated region.
    m_armed      = true;
    m_quietStart = now;
    m_gateEntry  = time_point();
    m_lastSent   = time_point();
}

bool FeedbackGate::gatedNoLock(const time_point& now) const
{
    if (!m_enabled || !m_armed)
        return false;

    return now >= m_quietStart + quietDuration(m_quietMs);
}

bool FeedbackGate::gated(const time_point& now) const
{
    ScopedLock guard(m_lock);
    return gatedNoLock(now);
}

bool FeedbackGate::armed() const
{
    ScopedLock guard(m_lock);
    return m_armed;
}

bool FeedbackGate::canSelectNoLock(const time_point& now) const
{
    if (!m_enabled)
        return true;

    // Before arming (no selection ever happened) and while the quiet period
    // has not elapsed, selection keeps its original pacing.
    if (!m_armed || !gatedNoLock(now))
        return true;

    const duration probe = probeDuration(m_probeMs);

    // Entering the gated region immediately grants one probe packet.
    if (is_zero(m_gateEntry))
        return true;

    // Afterwards adjacent selections must be at least probe_ms apart. A late
    // wakeup grants at most one packet: credits never accumulate.
    return now >= m_lastSent + probe;
}

bool FeedbackGate::canSelect(const time_point& now) const
{
    ScopedLock guard(m_lock);
    return canSelectNoLock(now);
}

void FeedbackGate::noteSent(const time_point& now)
{
    ScopedLock guard(m_lock);
    if (!m_enabled || !m_armed)
        return;

    // Lazily mark the entry into the gated region. The first gated selection
    // is free (granted at the gate boundary), and it becomes the reference for
    // the following probe intervals.
    if (gatedNoLock(now))
    {
        if (is_zero(m_gateEntry))
            m_gateEntry = now;
        m_lastSent = now;
    }
}

FeedbackGate::time_point FeedbackGate::nextWakeup(const time_point& now) const
{
    ScopedLock guard(m_lock);

    if (!m_enabled || !m_armed)
        return time_point();

    const time_point gate_at = m_quietStart + quietDuration(m_quietMs);
    if (now < gate_at)
    {
        // Quiet period still running: the boundary is the next interesting
        // instant, at which one probe packet must be selectable immediately.
        return gate_at;
    }

    // Gated.
    if (is_zero(m_gateEntry))
    {
        // The boundary probe has not been consumed yet: it is available now.
        return time_point();
    }

    // No credit at hand: wake up exactly when the next probe becomes due.
    return m_lastSent + probeDuration(m_probeMs);
}

} // namespace srt
