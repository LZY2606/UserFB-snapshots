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

//*********************************************************
//  OPM OFFLINE TRANSPORT
//
//  A deterministic, seekable clock for an offline YM2151 (OPM) audition.
//
//  All time is measured in absolute ticks of the chip's input clock
//  (e.g. 3579545 Hz). Register writes carry an integer tick and are fed to
//  the real ym2151 in stable score order. The chip reports the integer
//  output rate R = chip.sample_rate(input_clock); output sample k is placed
//  on the rational tick k * input_clock / R (k starts at 0).
//
//  Every moment is processed in one fixed order:
//    1. Timer A, if its deadline is due,
//    2. Timer B, re-checked after A's delivery,
//    3. the score register writes at that tick, in original order,
//    4. the PCM sample sitting exactly at that moment, generated last.
//
//  The transport implements ymfm_interface on behalf of the chip: timer
//  (re)programming and busy windows are kept as host deadlines, while IRQ
//  level changes and external writes become published notices. Timer reset
//  requests and busy updates only mutate internal state.
//*********************************************************

// one stable-sorted register write record
struct opm_write_record
{
	uint64_t tick = 0;        // absolute input-clock tick of the write
	uint8_t address = 0;      // chip address register value
	uint8_t data = 0;         // chip data register value
};

// kinds of externally published notices
enum class opm_notice_kind : uint8_t
{
	timer_a_expired = 0,      // actual Timer A delivery
	timer_b_expired = 1,      // actual Timer B delivery
	irq_level_changed = 2,    // ymfm_update_irq callback
	external_write = 3        // ymfm_external_write callback (reg 0x1b CT bits)
};

// one published event, in actual trigger order
struct opm_notice
{
	uint64_t tick = 0;                         // input-clock tick of the event
	opm_notice_kind kind = opm_notice_kind::timer_a_expired;
	bool irq_asserted = false;                 // irq_level_changed: new IRQ level
	uint8_t address = 0;                       // external_write: access address
	uint8_t data = 0;                          // external_write: written data
};

// one stereo output frame as produced by the real chip (post fp roundtrip)
struct opm_frame
{
	int32_t left = 0;
	int32_t right = 0;
};

// exact rational time, value = num / den with den > 0
struct opm_rational
{
	uint64_t num = 0;
	uint64_t den = 1;
};

// sentinel for "no scheduled deadline"
static constexpr uint64_t OPM_TICK_NONE = UINT64_MAX;

// a complete save point: host cursor state plus the real chip save_restore blob
struct opm_checkpoint
{
	uint64_t write_cursor = 0;                 // first score record not yet applied
	uint64_t sample_index = 0;                 // next sample k to generate
	uint64_t timer_deadline[2] = { OPM_TICK_NONE, OPM_TICK_NONE }; // A, B deadlines
	bool timer_active[2] = { false, false };   // whether each timer is scheduled
	uint64_t busy_deadline = OPM_TICK_NONE;    // end of the current busy window
	bool irq_level = false;                    // last known IRQ level
	std::vector<uint8_t> chip_state;           // ym2151::save_restore blob
};

class opm_transport : public ymfm_interface
{
public:
	// construction; records are stable-sorted by tick (equal ticks keep order)
	opm_transport(uint32_t input_clock, std::vector<opm_write_record> records);

	// clock configuration
	uint32_t input_clock() const { return m_input_clock; }
	uint32_t sample_rate() const { return m_sample_rate; }

	// the real chip; its existing interface keeps working standalone
	ym2151 &chip() { return m_chip; }
	ym2151 const &chip() const { return m_chip; }

	// render exactly count PCM samples, advancing the unified clock; all notices
	// produced along the way are appended to notices()
	std::vector<opm_frame> render(uint64_t count);

	// current host-side position/state
	uint64_t sample_index() const { return m_sample_index; }
	uint64_t write_cursor() const { return m_write_cursor; }
	uint64_t timer_deadline(uint32_t tnum) const { return m_timer_deadline[tnum & 1]; }
	bool timer_active(uint32_t tnum) const { return m_timer_active[tnum & 1]; }
	uint64_t busy_deadline() const { return m_busy_deadline; }
	bool irq_level() const { return m_irq_level; }
	opm_rational current_time() const { return m_now; }

	// published notices for the current segment
	std::vector<opm_notice> const &notices() const { return m_notices; }
	void clear_notices() { m_notices.clear(); }

	// capture a save point at the exact current cursor (may sit between samples)
	opm_checkpoint checkpoint();

	// restore a save point; the notice log is reset and recording is re-enabled
	void restore_checkpoint(opm_checkpoint const &cp);

	// Seek to an integer target tick. Every merged event strictly before the
	// target is replayed in the canonical order and digested internally (no
	// notices are published for it); the moment at the target is left unprocessed
	// so the following render() handles it as the new segment.
	void seek_to_tick(uint64_t target_tick);

	// rational time of the first unprocessed merged event at a checkpoint
	opm_rational checkpoint_time(opm_checkpoint const &cp) const;

	// Select the save point to resume from for target_tick: the latest point
	// whose resume time is <= target. A point whose resume time equals the
	// target is exactly the "at target with none of its events processed" case.
	// Returns -1 when no usable point exists.
	int select_checkpoint(std::vector<opm_checkpoint> const &points, uint64_t target_tick) const;

	// exact rational comparison: -1 if a < b, 0 if equal, 1 if a > b
	static int rational_compare(opm_rational a, opm_rational b);

protected:
	// ymfm_interface timing / I/O callbacks
	virtual void ymfm_set_timer(uint32_t tnum, int32_t duration_in_clocks) override;
	virtual void ymfm_set_busy_end(uint32_t clocks) override;
	virtual bool ymfm_is_busy() override;
	virtual void ymfm_update_irq(bool asserted) override;
	virtual void ymfm_external_write(access_class type, uint32_t address, uint8_t data) override;

private:
	struct step_result
	{
		bool produced_sample = false;
		opm_frame frame;
	};

	opm_rational sample_time(uint64_t k) const;
	opm_rational next_time() const;
	step_result step_once();
	void emit_notice(opm_notice const &notice);
	void apply_record(opm_write_record const &rec);
	static opm_rational min_rational(opm_rational a, opm_rational b);

	uint32_t m_input_clock;
	uint32_t m_sample_rate;
	std::vector<opm_write_record> m_records;

	// the real YM2151 and its engine callback link
	ym2151 m_chip;

	// host-side clock/cursor state (mirrored into checkpoints)
	uint64_t m_write_cursor = 0;
	uint64_t m_sample_index = 0;
	uint64_t m_timer_deadline[2] = { OPM_TICK_NONE, OPM_TICK_NONE };
	bool m_timer_active[2] = { false, false };
	uint64_t m_busy_deadline = OPM_TICK_NONE;
	bool m_irq_level = false;

	// time of the group currently being dispatched
	opm_rational m_now{ 0, 1 };
	uint64_t m_now_tick = 0;

	// notice sink control: false while an early prefix is digested after a seek
	bool m_recording = true;
	std::vector<opm_notice> m_notices;
};

} // namespace ymfm

#endif // YMFM_OPM_TRANSPORT_H
