// BSD 3-Clause License
//
// Copyright (c) 2021, Aaron Giles
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are met:
//
// 1. Redistributions of source code must retain the above copyright notice, this
//    list of conditions and the following disclaimer.
//
// 2. Redistributions in binary form must reproduce the above copyright notice,
//    this list of conditions and the following disclaimer in the documentation
//    and/or other materials provided with the distribution.
//
// 3. Neither the name of the copyright holder nor the names of its
//    contributors may be used to endorse or promote products derived from
//    this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
// AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
// IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
// DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
// FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
// DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
// SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
// CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
// OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#include "ymfm_opm_transport.h"

#include <algorithm>
#include <limits>

namespace ymfm
{

//*********************************************************
//  INTERNAL INTERFACE
//*********************************************************

// ======================> transport_interface

// ymfm_interface implementation that expresses every host-side obligation of
// the chip (timers, busy, IRQ, external writes) in ticks of the single input
// clock owned by the transport.
class opm_transport::transport_interface : public ymfm_interface
{
public:
	explicit transport_interface(opm_transport &owner) : m_owner(owner) { }

	// deliver a timer expiry straight into the real chip engine
	void timer_expired(uint32_t tnum) { m_engine->engine_timer_expired(tnum); }

	opm_transport &m_owner;

protected:
	// the chip asks us to (re)schedule or cancel one of its timers
	virtual void ymfm_set_timer(uint32_t tnum, int32_t duration_in_clocks) override
	{
		m_owner.set_timer(tnum, duration_in_clocks);
	}

	// the chip asks us to remember the end of a busy window
	virtual void ymfm_set_busy_end(uint32_t clocks) override
	{
		m_owner.set_busy_end(clocks);
	}

	// the chip asks whether it is still busy
	virtual bool ymfm_is_busy() override
	{
		return m_owner.is_busy();
	}

	// the chip signals a new IRQ line level
	virtual void ymfm_update_irq(bool asserted) override
	{
		m_owner.update_irq(asserted);
	}

	// the chip writes outside itself (e.g. register 0x1b output lines)
	virtual void ymfm_external_write(access_class type, uint32_t address, uint8_t data) override
	{
		m_owner.external_write(type, address, data);
	}
};



//*********************************************************
//  CONSTRUCTION / DESTRUCTION
//*********************************************************

opm_transport::opm_transport(uint32_t input_clock, std::vector<opm_register_write> const &score) :
	m_interface(new transport_interface(*this)),
	m_chip(*m_interface),
	m_score(score),
	m_event_index(0),
	m_input_clock(input_clock),
	m_sample_rate(m_chip.sample_rate(input_clock)),
	m_ticks_per_sample(input_clock / m_sample_rate),
	m_tick(0),
	m_next_sample_index(0),
	m_tick_processed(false),
	m_timer_a_active(false),
	m_timer_b_active(false),
	m_timer_a_deadline(0),
	m_timer_b_deadline(0),
	m_busy_end(0),
	m_irq_level(false),
	m_publish(false)
{
	// bring the real chip to its reset state; timer callbacks issued here
	// simply leave both timers inactive
	m_chip.reset();
}

opm_transport::~opm_transport()
{
	delete m_interface;
}



//*********************************************************
//  HOST-SIDE CLOCK ENTRIES
//*********************************************************

void opm_transport::set_timer(uint32_t tnum, int32_t duration_in_clocks)
{
	// a negative duration cancels the outstanding schedule; either way the
	// chip's new request replaces the old one
	if (duration_in_clocks < 0)
	{
		if (tnum == 0)
			m_timer_a_active = false;
		else
			m_timer_b_active = false;
		return;
	}

	uint64_t deadline = m_tick + uint64_t(duration_in_clocks);
	if (deadline < m_tick)
		deadline = std::numeric_limits<uint64_t>::max();

	if (tnum == 0)
	{
		m_timer_a_active = true;
		m_timer_a_deadline = deadline;
	}
	else
	{
		m_timer_b_active = true;
		m_timer_b_deadline = deadline;
	}
}

void opm_transport::set_busy_end(uint32_t clocks)
{
	uint64_t end = m_tick + uint64_t(clocks);
	if (end < m_tick)
		end = std::numeric_limits<uint64_t>::max();
	m_busy_end = end;
}

void opm_transport::update_irq(bool asserted)
{
	// remember the level regardless; only actual edges become notices, and
	// notices are suppressed while we are silently catching up
	if (m_irq_level == asserted)
		return;
	m_irq_level = asserted;
	if (m_publish)
		m_notices.emplace_back(m_tick, opm_notice::IRQ_CHANGED, asserted ? 1u : 0u);
}

void opm_transport::external_write(access_class type, uint32_t address, uint8_t data)
{
	(void)type;
	(void)address;
	if (m_publish)
		m_notices.emplace_back(m_tick, opm_notice::EXTERNAL_WRITE, data);
}



//*********************************************************
//  EVENT PROCESSING
//*********************************************************

void opm_transport::apply_write(opm_register_write const &ev)
{
	// one score entry is one external register write; write_data is what
	// the chip observes, including its busy and external-write side effects
	m_chip.write_address(ev.reg);
	m_chip.write_data(ev.data);
}

void opm_transport::fire_timer(uint32_t tnum, bool publish)
{
	if (publish)
		m_notices.emplace_back(m_tick,
			(tnum == 0) ? opm_notice::TIMER_A_EXPIRED : opm_notice::TIMER_B_EXPIRED);

	// drive the real chip: its status/IRQ effects and its reschedule or
	// cancel request all happen synchronously through the interface
	m_interface->timer_expired(tnum);
}

bool opm_transport::process_tick_events(bool publish)
{
	// fixed order at one tick: timer A first if it is still due, then a
	// fresh look at timer B, then the score writes in their original order
	bool did_work = false;

	if (m_timer_a_active && m_timer_a_deadline <= m_tick)
	{
		fire_timer(0, publish);
		did_work = true;
	}
	if (m_timer_b_active && m_timer_b_deadline <= m_tick)
	{
		fire_timer(1, publish);
		did_work = true;
	}

	while (m_event_index < m_score.size() && m_score[m_event_index].tick == m_tick)
	{
		apply_write(m_score[m_event_index]);
		++m_event_index;
		did_work = true;
	}

	return did_work;
}

void opm_transport::process_due_events(uint64_t upto, bool publish)
{
	// advance only across ticks that actually carry work; every visited
	// tick lies within [m_tick, upto]. A tick already consumed (a seek
	// target we are sitting on) is never processed twice.
	bool processed_upto = false;

	while (m_tick < upto || (m_tick == upto && !m_tick_processed))
	{
		// smallest tick in [m_tick, upto] carrying any work, else upto
		uint64_t candidate = upto;
		if (m_timer_a_active && m_timer_a_deadline <= candidate)
			candidate = std::min(candidate, m_timer_a_deadline);
		if (m_timer_b_active && m_timer_b_deadline <= candidate)
			candidate = std::min(candidate, m_timer_b_deadline);
		if (m_event_index < m_score.size() && m_score[m_event_index].tick <= candidate)
			candidate = std::min(candidate, m_score[m_event_index].tick);

		if (candidate < m_tick || candidate > upto)
			break;

		if (candidate == m_tick)
		{
			// no real work due at the current unprocessed tick
			bool due = (m_timer_a_active && m_timer_a_deadline <= m_tick) ||
				(m_timer_b_active && m_timer_b_deadline <= m_tick) ||
				(m_event_index < m_score.size() && m_score[m_event_index].tick == m_tick);
			if (!due)
				break;
		}

		m_tick = candidate;
		bool did_work = process_tick_events(publish);
		m_tick_processed = did_work;
		if (m_tick == upto)
		{
			processed_upto = did_work;
			break;
		}
	}

	// jump over any idle tail; a tick with no events stays "unprocessed"
	if (m_tick < upto)
	{
		m_tick = upto;
		m_tick_processed = false;
	}
	else if (m_tick == upto && !m_tick_processed)
	{
		// keep the flag: either genuinely unprocessed, or just marked above
	}
	else
	{
		m_tick_processed = processed_upto || m_tick_processed;
	}
}



//*********************************************************
//  PCM GENERATION
//*********************************************************

void opm_transport::generate(output_data *output, uint32_t numsamples)
{
	m_publish = true;
	for (uint32_t samp = 0; samp < numsamples; samp++, output++)
	{
		// deliver every event up to and including this sample boundary;
		// process_tick_events leaves the boundary's PCM for us to make here,
		// after all of that tick's events have run
		uint64_t boundary = sample_tick(m_next_sample_index);
		process_due_events(boundary, true);

		// the genuine chip implementation produces the frame
		m_chip.generate(output, 1);
		++m_next_sample_index;
	}
	m_publish = false;
}



//*********************************************************
//  SAVE / RESTORE / SEEK
//*********************************************************

opm_transport_savepoint opm_transport::save()
{
	opm_transport_savepoint sp;
	sp.tick = m_tick;
	sp.next_event_index = m_event_index;
	sp.next_sample_index = m_next_sample_index;
	sp.timer_a_deadline = m_timer_a_deadline;
	sp.timer_b_deadline = m_timer_b_deadline;
	sp.busy_end = m_busy_end;
	sp.timer_a_active = m_timer_a_active;
	sp.timer_b_active = m_timer_b_active;
	sp.irq_level = m_irq_level;
	sp.tick_processed = m_tick_processed;

	// the chip's own save_restore carries the complete synthesis state
	ymfm_saved_state state(sp.chip_state, true);
	m_chip.save_restore(state);
	return sp;
}

void opm_transport::restore_host_state(opm_transport_savepoint const &sp)
{
	m_tick = sp.tick;
	m_event_index = sp.next_event_index;
	m_next_sample_index = sp.next_sample_index;
	m_timer_a_deadline = sp.timer_a_deadline;
	m_timer_b_deadline = sp.timer_b_deadline;
	m_busy_end = sp.busy_end;
	m_timer_a_active = sp.timer_a_active;
	m_timer_b_active = sp.timer_b_active;
	m_irq_level = sp.irq_level;
	m_tick_processed = sp.tick_processed;
	m_publish = false;
}

void opm_transport::seek(uint64_t target_tick)
{
	// without a snapshot the chip state cannot be rewound
	if (target_tick < m_tick)
		return;

	// a new segment starts here: everything before the target is digested
	// silently and the notice log restarts
	m_notices.clear();
	catch_up(target_tick);
}

void opm_transport::seek(opm_transport_savepoint const &savepoint, uint64_t target_tick)
{
	// the snapshot must not be in the future relative to the target
	if (target_tick < savepoint.tick)
		return;

	// restore the genuine chip state, then all host-side clocks
	ymfm_saved_state state(const_cast<std::vector<uint8_t> &>(savepoint.chip_state), false);
	m_chip.save_restore(state);
	restore_host_state(savepoint);

	m_notices.clear();

	// advance past the snapshot up to the target, still silently
	catch_up(target_tick);
}

void opm_transport::catch_up(uint64_t target_tick)
{
	// sample boundaries fully before the target still have to be clocked
	// through the real chip, but their PCM is discarded and no notices leak
	while (true)
	{
		uint64_t boundary = sample_tick(m_next_sample_index);
		if (boundary >= target_tick)
			break;

		process_due_events(boundary, false);
		output_data discarded;
		m_chip.generate(&discarded, 1);
		++m_next_sample_index;
	}

	// consume the remaining events strictly before the target tick; anything
	// exactly at the target belongs to the new segment, so the score cursor
	// still names that tick's first unprocessed event
	if (target_tick > m_tick)
	{
		process_due_events(target_tick - 1, false);
		m_tick = target_tick;
		m_tick_processed = false;
	}
	// target_tick == m_tick: leave the processed flag untouched
}

opm_transport_savepoint const *opm_transport::select_savepoint(
	std::vector<opm_transport_savepoint> const &savepoints, uint64_t target_tick)
{
	// a point qualifies when it is strictly before the target, or when it
	// sits exactly on the target and that tick has not been processed yet;
	// among the qualifying points, take the one closest to the target (and
	// on a tick tie prefer the unprocessed one)
	opm_transport_savepoint const *best = nullptr;
	for (opm_transport_savepoint const &sp : savepoints)
	{
		bool qualifies = (sp.tick < target_tick) ||
			(sp.tick == target_tick && !sp.tick_processed);
		if (!qualifies)
			continue;

		if (best == nullptr || sp.tick > best->tick ||
			(sp.tick == best->tick && !sp.tick_processed && best->tick_processed))
		{
			best = &sp;
		}
	}
	return best;
}

}
