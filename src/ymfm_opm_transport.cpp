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
#include <utility>

namespace ymfm
{

//*********************************************************
//  small rational helpers
//*********************************************************

int opm_transport::rational_compare(opm_rational a, opm_rational b)
{
	// den is always positive; compare exactly with 128-bit products
	__int128 lhs = (__int128)a.num * b.den;
	__int128 rhs = (__int128)b.num * a.den;
	if (lhs < rhs) return -1;
	if (lhs > rhs) return 1;
	return 0;
}

opm_rational opm_transport::min_rational(opm_rational a, opm_rational b)
{
	return rational_compare(a, b) <= 0 ? a : b;
}

opm_rational opm_transport::sample_time(uint64_t k) const
{
	// sample k is on rational tick k * input_clock / reported_sample_rate
	return opm_rational{ k * uint64_t(m_input_clock), uint64_t(m_sample_rate) };
}

//*********************************************************
//  construction
//*********************************************************

opm_transport::opm_transport(uint32_t input_clock, std::vector<opm_write_record> records) :
	m_input_clock(input_clock),
	m_sample_rate(0),
	m_records(std::move(records)),
	m_chip(*this)
{
	// stable-sort by absolute tick so equal-tick writes keep score order
	std::stable_sort(m_records.begin(), m_records.end(),
		[](opm_write_record const &a, opm_write_record const &b) { return a.tick < b.tick; });

	// the chip reports the integer output rate used for sample tick placement
	m_sample_rate = m_chip.sample_rate(m_input_clock);

	// reset drives the interface cancel callbacks for both timers; host state is
	// already in the inactive defaults
	m_chip.reset();
}

//*********************************************************
//  ymfm_interface callbacks -- all timing is expressed in input-clock ticks
//*********************************************************

void opm_transport::ymfm_set_timer(uint32_t tnum, int32_t duration_in_clocks)
{
	if (tnum > 1)
		return;

	if (duration_in_clocks < 0)
	{
		// the chip asks to cancel the timer: drop its old plan
		m_timer_active[tnum] = false;
		m_timer_deadline[tnum] = OPM_TICK_NONE;
		return;
	}

	// replace the previous plan with a deadline measured from the tick at
	// which the chip made the request (a mode write or a timer expiry)
	m_timer_active[tnum] = true;
	m_timer_deadline[tnum] = m_now_tick + uint64_t(duration_in_clocks);
}

void opm_transport::ymfm_set_busy_end(uint32_t clocks)
{
	// busy updates are internal state only
	m_busy_deadline = m_now_tick + uint64_t(clocks);
}

bool opm_transport::ymfm_is_busy()
{
	if (m_busy_deadline == OPM_TICK_NONE)
		return false;

	// compare the current group time (possibly a rational sample tick) against
	// the integer busy deadline
	opm_rational deadline{ m_busy_deadline, 1 };
	return rational_compare(m_now, deadline) < 0;
}

void opm_transport::ymfm_update_irq(bool asserted)
{
	// the known IRQ level is always tracked, even while an early prefix is
	// digested silently after a seek
	m_irq_level = asserted;
	if (m_recording)
		emit_notice(opm_notice{ m_now_tick, opm_notice_kind::irq_level_changed, asserted, 0, 0 });
}

void opm_transport::ymfm_external_write(access_class type, uint32_t address, uint8_t data)
{
	(void)type;
	if (m_recording)
		emit_notice(opm_notice{ m_now_tick, opm_notice_kind::external_write, false, uint8_t(address), data });
}

//*********************************************************
//  notice log
//*********************************************************

void opm_transport::emit_notice(opm_notice const &notice)
{
	m_notices.push_back(notice);
}

//*********************************************************
//  merged event clock
//*********************************************************

opm_rational opm_transport::next_time() const
{
	// the next moment is the earliest among: next score write, scheduled timer
	// deadlines, and the next PCM sample's rational tick
	opm_rational t = sample_time(m_sample_index);

	if (m_write_cursor < m_records.size())
		t = min_rational(t, opm_rational{ m_records[m_write_cursor].tick, 1 });

	if (m_timer_active[0])
		t = min_rational(t, opm_rational{ m_timer_deadline[0], 1 });

	if (m_timer_active[1])
		t = min_rational(t, opm_rational{ m_timer_deadline[1], 1 });

	return t;
}

void opm_transport::apply_record(opm_write_record const &rec)
{
	// exactly mirror the chip's address/data port write cycle
	m_chip.write_address(rec.address);
	m_chip.write_data(rec.data);
}

opm_transport::step_result opm_transport::step_once()
{
	opm_rational t = next_time();
	m_now = t;

	// integer moments are the only places timer/write events live
	bool integral = (t.den != 0 && t.num % t.den == 0);
	uint64_t tick = integral ? (t.num / t.den) : 0;
	if (integral)
		m_now_tick = tick;

	step_result result;

	// 1) Timer A: deliver it if still due at this moment
	if (integral && m_timer_active[0] && m_timer_deadline[0] <= tick)
	{
		if (m_recording)
			emit_notice(opm_notice{ tick, opm_notice_kind::timer_a_expired });

		// the chip sets status/IRQ and reprograms (or cancels) Timer A inside
		// this call; our ymfm_set_timer replaces the old plan
		m_engine->engine_timer_expired(0);
	}

	// 2) Timer B: re-read its current plan after Timer A's delivery and deliver
	if (integral && m_timer_active[1] && m_timer_deadline[1] <= tick)
	{
		if (m_recording)
			emit_notice(opm_notice{ tick, opm_notice_kind::timer_b_expired });

		m_engine->engine_timer_expired(1);
	}

	// 3) score register writes at this tick, in stable original order
	if (integral)
	{
		while (m_write_cursor < m_records.size() &&
		       m_records[m_write_cursor].tick == tick)
		{
			opm_write_record rec = m_records[m_write_cursor];
			++m_write_cursor;
			apply_record(rec);
		}
	}

	// 4) the PCM sample exactly at this moment is generated last
	opm_rational st = sample_time(m_sample_index);
	if (rational_compare(st, t) == 0)
	{
		ym2151::output_data out;
		m_chip.generate(&out, 1);
		result.produced_sample = true;
		result.frame.left = out.data[0];
		result.frame.right = out.data[1];
		++m_sample_index;
	}

	return result;
}

std::vector<opm_frame> opm_transport::render(uint64_t count)
{
	std::vector<opm_frame> frames;
	frames.reserve(size_t(count));

	for (uint64_t produced = 0; produced < count; )
	{
		step_result step = step_once();
		if (step.produced_sample)
		{
			frames.push_back(step.frame);
			++produced;
		}
	}
	return frames;
}

//*********************************************************
//  save / restore / seek
//*********************************************************

opm_checkpoint opm_transport::checkpoint()
{
	opm_checkpoint cp;
	cp.write_cursor = m_write_cursor;
	cp.sample_index = m_sample_index;
	cp.timer_deadline[0] = m_timer_deadline[0];
	cp.timer_deadline[1] = m_timer_deadline[1];
	cp.timer_active[0] = m_timer_active[0];
	cp.timer_active[1] = m_timer_active[1];
	cp.busy_deadline = m_busy_deadline;
	cp.irq_level = m_irq_level;

	// the real chip state, via the original save_restore
	ymfm_saved_state saver(cp.chip_state, true);
	m_chip.save_restore(saver);
	return cp;
}

void opm_transport::restore_checkpoint(opm_checkpoint const &cp)
{
	m_write_cursor = cp.write_cursor;
	m_sample_index = cp.sample_index;
	m_timer_deadline[0] = cp.timer_deadline[0];
	m_timer_deadline[1] = cp.timer_deadline[1];
	m_timer_active[0] = cp.timer_active[0];
	m_timer_active[1] = cp.timer_active[1];
	m_busy_deadline = cp.busy_deadline;
	m_irq_level = cp.irq_level;

	// restore the real chip state from the checkpoint blob (a local copy keeps
	// the checkpoint itself const and untouched)
	std::vector<uint8_t> blob = cp.chip_state;
	ymfm_saved_state restorer(blob, false);
	m_chip.save_restore(restorer);

	// a restored segment starts with a fresh notice log and publishes again
	m_notices.clear();
	m_recording = true;
	m_now = next_time();
	opm_rational t = m_now;
	if (t.den != 0 && t.num % t.den == 0)
		m_now_tick = t.num / t.den;
}

opm_rational opm_transport::checkpoint_time(opm_checkpoint const &cp) const
{
	opm_rational t{ cp.sample_index * uint64_t(m_input_clock), uint64_t(m_sample_rate) };

	if (cp.write_cursor < m_records.size())
		t = min_rational(t, opm_rational{ m_records[cp.write_cursor].tick, 1 });

	if (cp.timer_active[0])
		t = min_rational(t, opm_rational{ cp.timer_deadline[0], 1 });

	if (cp.timer_active[1])
		t = min_rational(t, opm_rational{ cp.timer_deadline[1], 1 });

	return t;
}

int opm_transport::select_checkpoint(std::vector<opm_checkpoint> const &points, uint64_t target_tick) const
{
	opm_rational target{ target_tick, 1 };
	int best = -1;
	opm_rational best_time{ 0, 1 };

	for (size_t i = 0; i < points.size(); ++i)
	{
		opm_rational t = checkpoint_time(points[i]);
		if (rational_compare(t, target) <= 0)
		{
			if (best < 0 || rational_compare(t, best_time) > 0)
			{
				best = int(i);
				best_time = t;
			}
		}
	}
	return best;
}

void opm_transport::seek_to_tick(uint64_t target_tick)
{
	opm_rational target{ target_tick, 1 };

	// digest the strict prefix silently; notices from these early events are
	// not published (the chip state still advances through every event)
	m_recording = false;
	while (rational_compare(next_time(), target) < 0)
		step_once();
	m_recording = true;
}

} // namespace ymfm
