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

#ifndef YMFM_OPM_TRANSPORT_H
#define YMFM_OPM_TRANSPORT_H

#pragma once

#include "ymfm_opm.h"

#include <cstdint>
#include <vector>

namespace ymfm
{

// ======================> opm_register_write

// one entry of the score: a single external register write, stamped with
// the absolute input-clock tick at which it takes effect
struct opm_register_write
{
	opm_register_write() : tick(0), reg(0), data(0) { }
	opm_register_write(uint64_t t, uint8_t r, uint8_t d) : tick(t), reg(r), data(d) { }

	uint64_t tick;       // absolute input-clock tick
	uint8_t reg;         // register number
	uint8_t data;        // register value
};


// ======================> opm_notice

// externally observable events, recorded in the order they actually fire
struct opm_notice
{
	enum kind_t : uint8_t
	{
		TIMER_A_EXPIRED = 0,   // timer A reached its deadline
		TIMER_B_EXPIRED,       // timer B reached its deadline
		IRQ_CHANGED,           // the IRQ line changed level
		EXTERNAL_WRITE         // the chip wrote outside itself (e.g. reg 0x1b)
	};

	opm_notice() : tick(0), kind(TIMER_A_EXPIRED), value(0) { }
	opm_notice(uint64_t t, kind_t k, uint32_t v = 0) : tick(t), kind(k), value(v) { }

	uint64_t tick;          // absolute input-clock tick of the event
	kind_t kind;            // what happened
	uint32_t value;         // IRQ: new level (0/1); external write: data; timers: 0
};


// ======================> opm_transport_savepoint

// a complete, resumable snapshot. It may be taken between two output samples
// (for example right after a seek to an arbitrary tick). In that case tick is
// not a sample boundary, next_sample_index names the first sample boundary at
// or after tick, and next_event_index names the first score write at tick that
// has not been processed, so seeking back to exactly tick neither repeats nor
// skips events.
struct opm_transport_savepoint
{
	opm_transport_savepoint() :
		tick(0), next_event_index(0), next_sample_index(0),
		timer_a_deadline(0), timer_b_deadline(0), busy_end(0),
		timer_a_active(false), timer_b_active(false), irq_level(false),
		tick_processed(false)
	{ }

	uint64_t tick;                  // clock tick the snapshot was taken at
	uint64_t next_event_index;      // index of first unprocessed score write
	uint64_t next_sample_index;     // index of the next sample to generate

	uint64_t timer_a_deadline;      // current timer A deadline, if active
	uint64_t timer_b_deadline;      // current timer B deadline, if active
	uint64_t busy_end;              // end of the current busy window

	bool timer_a_active;            // timer A currently scheduled
	bool timer_b_active;            // timer B currently scheduled
	bool irq_level;                 // last IRQ level reported by the chip
	bool tick_processed;            // events at `tick` were already consumed

	std::vector<uint8_t> chip_state; // raw ym2151 save_restore blob
};


// ======================> opm_transport

// offline, seekable YM2151 transport.
//
// Everything the host would normally track on its own -- the score's register
// write cursor, the host-side timers, the busy timer and the fractional
// boundary of the current output sample -- is driven from one clock: the
// chip's input clock, counted in absolute integer ticks.
//
// Output sample k lives at rational tick k * input_clock / sample_rate, with
// k starting at 0 and sample_rate taken from the chip itself. All events at a
// tick are processed in a fixed order: the still-due timer A first, then a
// fresh look at timer B, then the score writes in score order, and finally
// the PCM sample whose boundary falls exactly on that tick.
class opm_transport
{
public:
	using output_data = ym2151::output_data;

	// construction; the score must be stably sorted by tick
	opm_transport(uint32_t input_clock, std::vector<opm_register_write> const &score);
	~opm_transport();

	// the integer sample rate reported by the underlying chip
	uint32_t sample_rate() const { return m_sample_rate; }

	// integer input-clock ticks between two adjacent sample boundaries
	uint64_t ticks_per_sample() const { return m_ticks_per_sample; }

	// rational tick position of sample k: floor(k * input_clock / rate)
	uint64_t sample_tick(uint64_t sample_index) const
	{
		return uint64_t((unsigned __int128)sample_index * m_input_clock / m_sample_rate);
	}

	// current absolute clock tick
	uint64_t tick() const { return m_tick; }

	// index of the next sample that will be produced
	uint64_t next_sample_index() const { return m_next_sample_index; }

	// current timer deadlines (only meaningful while the timer is active)
	uint64_t timer_deadline(uint32_t tnum) const
	{
		return (tnum == 0) ? m_timer_a_deadline : m_timer_b_deadline;
	}
	bool timer_active(uint32_t tnum) const
	{
		return (tnum == 0) ? m_timer_a_active : m_timer_b_active;
	}

	// end of the current busy window (absolute tick)
	uint64_t busy_end() const { return m_busy_end; }

	// last IRQ level reported by the chip
	bool irq_level() const { return m_irq_level; }

	// notices accumulated since the last seek (or construction); each
	// externally visible event is published exactly once
	std::vector<opm_notice> const &notices() const { return m_notices; }
	void clear_notices() { m_notices.clear(); }

	// generate the next numsamples output frames, processing every event up
	// to and including each sample boundary; PCM for a boundary tick is
	// produced after all of that tick's events
	void generate(output_data *output, uint32_t numsamples);

	// capture the full transport state at the current tick
	opm_transport_savepoint save();

	// seek to an arbitrary absolute tick, which need not be a sample
	// boundary. Events strictly before the target tick are replayed
	// internally without notices; events exactly at the target tick are
	// left for the new segment, whose first PCM frame is the first sample
	// boundary at or after the target. A backward seek without a savepoint
	// cannot unwind the chip and is ignored.
	void seek(uint64_t target_tick);

	// seek back to a previously captured savepoint, optionally advancing
	// past it to target_tick (which must be >= the savepoint's tick); the
	// default target is the savepoint's own tick
	void seek(opm_transport_savepoint const &savepoint, uint64_t target_tick);
	void seek(opm_transport_savepoint const &savepoint)
	{
		seek(savepoint, savepoint.tick);
	}

	// choose the savepoint closest to target_tick that is valid for a seek:
	// any point strictly before the target qualifies, as does one sitting
	// exactly on the target whose tick has not been processed yet; nullptr
	// if none qualifies
	static opm_transport_savepoint const *select_savepoint(
		std::vector<opm_transport_savepoint> const &savepoints, uint64_t target_tick);

private:
	// the ymfm_interface implementation; lives entirely on this clock
	class transport_interface;
	friend class transport_interface;

	// apply one score write to the chip
	void apply_write(opm_register_write const &ev);

	// process all events (timers, then score writes) at the current tick;
	// returns true if at least one event was consumed
	bool process_tick_events(bool publish);

	// fire a timer whose deadline has arrived (the chip reschedules it)
	void fire_timer(uint32_t tnum, bool publish);

	// advance through every event tick t with m_tick < t <= upto, jumping
	// straight over idle time
	void process_due_events(uint64_t upto, bool publish);

	// silently bring the transport to target_tick, clocking any fully
	// contained sample boundaries through the chip but discarding their
	// PCM and suppressing all notices; events exactly at the target are
	// left unprocessed
	void catch_up(uint64_t target_tick);

	// timer/busy/IRQ bookkeeping entry points used by the interface
	void set_timer(uint32_t tnum, int32_t duration_in_clocks);
	void set_busy_end(uint32_t clocks);
	bool is_busy() const { return m_tick < m_busy_end; }
	void update_irq(bool asserted);
	void external_write(access_class type, uint32_t address, uint8_t data);

	// restore all host-side state (the chip blob is restored separately)
	void restore_host_state(opm_transport_savepoint const &sp);

	// underlying chip and its clocked interface
	transport_interface *m_interface;
	ym2151 m_chip;

	// score and the cursor into it
	std::vector<opm_register_write> const &m_score;
	uint64_t m_event_index;

	// one-clock timing
	uint32_t m_input_clock;
	uint32_t m_sample_rate;
	uint64_t m_ticks_per_sample;

	// current position
	uint64_t m_tick;
	uint64_t m_next_sample_index;
	bool m_tick_processed;          // events at m_tick have been consumed

	// host-side timer state
	bool m_timer_a_active;
	bool m_timer_b_active;
	uint64_t m_timer_a_deadline;
	uint64_t m_timer_b_deadline;

	// busy window
	uint64_t m_busy_end;

	// last IRQ level known to the outside world
	bool m_irq_level;

	// when false, events still update internal state but emit no notices
	bool m_publish;

	// externally visible events of the current segment
	std::vector<opm_notice> m_notices;
};

}

#endif // YMFM_OPM_TRANSPORT_H
