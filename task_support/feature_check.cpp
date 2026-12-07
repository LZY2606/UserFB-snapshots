// Task checks for the independent OPM offline transport
// (src/ymfm_opm_transport.cpp).
//
// This file is the check entry invoked by task_support/run.sh through the
// supplied driver (task_support/driver.c). It registers cases in the three
// required groups: timer_order, seek and notices. It intentionally has no main.

#include "check.h"

#include "ymfm_opm_transport.h"

#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <utility>
#include <vector>

using namespace ymfm;

namespace
{

constexpr uint32_t kClock = 3579545u; // real YM2151 input clock -> 55930 Hz

// ---------------------------------------------------------------------------
// small score builders (stable-sorted register write records)
// ---------------------------------------------------------------------------

void rec(std::vector<opm_write_record> &score, uint64_t tick, uint8_t addr, uint8_t data)
{
	score.push_back(opm_write_record{ tick, addr, data });
}

// Configure one OPM channel (4 operators at offsets ch, ch+8, ch+16, ch+24).
// panreg is the value for register 0x20+ch (pan + feedback + algorithm).
void setup_channel(std::vector<opm_write_record> &score, uint64_t tick, uint8_t ch,
                   uint8_t panreg, uint8_t keycode, uint8_t multiple)
{
	rec(score, tick, uint8_t(0x20 + ch), panreg);
	rec(score, tick, uint8_t(0x28 + ch), keycode);
	rec(score, tick, uint8_t(0x30 + ch), 0x00);
	const uint8_t ops[4] = { uint8_t(ch), uint8_t(ch + 8), uint8_t(ch + 16), uint8_t(ch + 24) };
	for (uint8_t op : ops)
	{
		rec(score, tick, uint8_t(0x40 + op), multiple); // detune=0, multiple
		rec(score, tick, uint8_t(0x60 + op), 0x00);     // total level 0 (full)
		rec(score, tick, uint8_t(0x80 + op), 0x1f);     // KSR=0, attack rate 31
	}
}

void key_on(std::vector<opm_write_record> &score, uint64_t tick, uint8_t ch, bool on)
{
	// register 0x08: low 3 bits = channel, bits 3..6 = operator mask
	rec(score, tick, 0x08, uint8_t((on ? 0x78u : 0x00u) | (ch & 7u)));
}

// The dedicated same-tick ordering score: Timer A deadline, Timer B deadline
// and one external write all land on tick 1024. Both timer periods are exactly
// 1024 input ticks from the tick-0 load (m_total_clocks is still 0).
std::vector<opm_write_record> triple_score()
{
	std::vector<opm_write_record> s;
	rec(s, 0, 0x10, 0xfc); // Timer A value 1008 -> (1024-1008)*64 = 1024
	rec(s, 0, 0x11, 0x00);
	rec(s, 0, 0x12, 0xff); // Timer B value 255 -> 16*(256-255)*64 = 1024
	rec(s, 0, 0x14, 0x0f); // load + enable Timer A and B
	rec(s, 1024, 0x1b, 0x40); // CT bits = 1 -> external write data 1
	return s;
}

// Timer plan replacement / cancellation score.
std::vector<opm_write_record> replacement_score()
{
	std::vector<opm_write_record> s;
	rec(s, 0, 0x10, 0x00); // Timer A value 0 -> period 65536
	rec(s, 0, 0x11, 0x00);
	rec(s, 0, 0x14, 0x05); // load + enable Timer A only
	rec(s, 1000, 0x14, 0x00); // mode write with no load strobes -> cancel timers
	rec(s, 2000, 0x10, 0xf8); // Timer A value 992 -> (1024-992)*64 = 2048
	rec(s, 2000, 0x11, 0x00);
	rec(s, 2000, 0x14, 0x05); // reload Timer A -> deadline 2000+2048 = 4048
	return s;
}

// Notice semantics score: IRQ assert at the first dual-timer expiry, IRQ
// deassert when the timer status bits are reset at tick 5000 (which also
// cancels both timers), an external write at 8500, and a Timer A restart at
// 8000 that re-asserts IRQ at its 9024 deadline.
std::vector<opm_write_record> notice_score()
{
	std::vector<opm_write_record> s;
	rec(s, 0, 0x10, 0xfc); // A period 1024
	rec(s, 0, 0x11, 0x00);
	rec(s, 0, 0x12, 0xff); // B period 1024
	rec(s, 0, 0x14, 0x0f);
	rec(s, 5000, 0x14, 0x30); // reset Timer A/B status bits; load bits clear -> cancel
	rec(s, 8000, 0x14, 0x05); // restart Timer A (period still 1024) -> deadline 9024
	rec(s, 8500, 0x1b, 0xc0); // CT bits = 3 -> external write data 3
	return s;
}

// A small two-channel stereo score with note changes, timer reprogramming,
// external writes and cancellations spread across the timeline.
std::vector<opm_write_record> main_score()
{
	std::vector<opm_write_record> s;

	// timers start with long periods: A at 65536, B at 262144
	rec(s, 0, 0x10, 0x00);
	rec(s, 0, 0x11, 0x00);
	rec(s, 0, 0x12, 0x00);
	rec(s, 0, 0x14, 0x0f);

	// channel 0 -> left output only (register 0x20 bit 6), algorithm 7
	setup_channel(s, 0, 0, 0x47, 0x4a, 0x01);
	// channel 1 -> right output only (bit 7), different pitch/multiple
	setup_channel(s, 0, 1, 0x87, 0x52, 0x02);
	key_on(s, 0, 0, true);
	key_on(s, 0, 1, true);

	key_on(s, 40000, 0, false);
	key_on(s, 40000, 1, false);

	rec(s, 60000, 0x28, 0x50); // new channel-0 key code
	rec(s, 60000, 0x29, 0x58); // new channel-1 key code
	key_on(s, 60000, 0, true);
	key_on(s, 60000, 1, true);

	rec(s, 70000, 0x1b, 0x80); // external write, CT data = 2

	rec(s, 120000, 0x14, 0x00); // cancel both timers

	// reload with short periods after the cancellation (chip is not running)
	rec(s, 130000, 0x10, 0xf8); // A value 992 -> A period (1024-992)*64 = 2048
	rec(s, 130000, 0x11, 0x00);
	rec(s, 130000, 0x12, 0x80); // B value 128 -> base 16*(256-128)=2048 FM units (*64 clocks)
	rec(s, 130000, 0x14, 0x0f);

	key_on(s, 170000, 0, false);
	key_on(s, 170000, 1, false);

	rec(s, 180000, 0x1b, 0x00); // external write, CT data = 0

	rec(s, 190000, 0x28, 0x44);
	rec(s, 190000, 0x29, 0x4c);
	key_on(s, 190000, 0, true);
	key_on(s, 190000, 1, true);

	rec(s, 230000, 0x1b, 0xc0); // external write, CT data = 3
	key_on(s, 230000, 0, false);
	key_on(s, 230000, 1, false);

	return s;
}

// ---------------------------------------------------------------------------
// comparison helpers
// ---------------------------------------------------------------------------

bool frame_eq(opm_frame const &a, opm_frame const &b)
{
	return a.left == b.left && a.right == b.right;
}

bool frames_eq(std::vector<opm_frame> const &a, std::vector<opm_frame> const &b)
{
	if (a.size() != b.size())
		return false;
	for (size_t i = 0; i < a.size(); ++i)
		if (!frame_eq(a[i], b[i]))
			return false;
	return true;
}

bool notice_eq(opm_notice const &a, opm_notice const &b)
{
	return a.tick == b.tick && a.kind == b.kind &&
	       a.irq_asserted == b.irq_asserted &&
	       a.address == b.address && a.data == b.data;
}

bool notices_eq(std::vector<opm_notice> const &a, std::vector<opm_notice> const &b)
{
	if (a.size() != b.size())
		return false;
	for (size_t i = 0; i < a.size(); ++i)
		if (!notice_eq(a[i], b[i]))
			return false;
	return true;
}

// ref notices that belong to the segment [target, end] where end is the
// rational time of the last generated sample in the seek segment.
std::vector<opm_notice> window_notices(std::vector<opm_notice> const &all,
                                       uint64_t target, opm_rational end)
{
	std::vector<opm_notice> out;
	for (opm_notice const &n : all)
	{
		if (n.tick < target)
			continue;
		if (opm_transport::rational_compare(opm_rational{ n.tick, 1 }, end) > 0)
			continue;
		out.push_back(n);
	}
	return out;
}

void print_notices(std::vector<opm_notice> const &ns)
{
	for (opm_notice const &n : ns)
	{
		printf("    notice tick=%llu kind=%u",
		       (unsigned long long)n.tick, unsigned(n.kind));
		if (n.kind == opm_notice_kind::irq_level_changed)
			printf(" irq=%d", int(n.irq_asserted));
		if (n.kind == opm_notice_kind::external_write)
			printf(" addr=%u data=%u", unsigned(n.address), unsigned(n.data));
		printf("\n");
	}
}

// A reference fixture: one long continuous render plus a chunked run that also
// produced the checkpoint bank used by seek tests.
struct MainFixture
{
	std::vector<opm_write_record> score;
	std::vector<opm_frame> ref_pcm;
	std::vector<opm_notice> ref_notices;
	std::vector<opm_checkpoint> cps;
	bool chunk_frames_ok = false;
	bool chunk_notices_ok = false;
};

MainFixture build_main_fixture(uint64_t total_samples = 16384, uint64_t chunk = 256)
{
	MainFixture f;
	f.score = main_score();

	opm_transport ref(kClock, f.score);
	f.ref_pcm = ref.render(total_samples);
	f.ref_notices = ref.notices();

	opm_transport bank(kClock, f.score);
	f.cps.push_back(bank.checkpoint());
	std::vector<opm_frame> bank_pcm;
	for (uint64_t done = 0; done < total_samples; done += chunk)
	{
		uint64_t n = std::min(chunk, total_samples - done);
		std::vector<opm_frame> part = bank.render(n);
		bank_pcm.insert(bank_pcm.end(), part.begin(), part.end());
		f.cps.push_back(bank.checkpoint());
	}
	// chunking must be observationally identical to one long render
	f.chunk_frames_ok = frames_eq(bank_pcm, f.ref_pcm);
	f.chunk_notices_ok = notices_eq(bank.notices(), f.ref_notices);
	printf("  fixture: ref samples=%zu notices=%zu checkpoints=%zu bank_pcm=%zu chunk_match=%d/%d\n",
	       f.ref_pcm.size(), f.ref_notices.size(), f.cps.size(), bank_pcm.size(),
	       int(f.chunk_frames_ok), int(f.chunk_notices_ok));
	return f;
}

struct SeekSegment
{
	int sel = -1;
	uint64_t sample_index = 0;
	uint64_t deadline_a = OPM_TICK_NONE;
	uint64_t deadline_b = OPM_TICK_NONE;
	bool active_a = false;
	bool active_b = false;
	bool irq = false;
	uint64_t write_cursor = 0;
	opm_rational end{ 0, 1 };
	std::vector<opm_frame> pcm;
	std::vector<opm_notice> notices;
};

SeekSegment run_seek_segment(std::vector<opm_checkpoint> const &cps,
                             std::vector<opm_write_record> const &score,
                             uint64_t target, uint64_t frames)
{
	SeekSegment s;
	opm_transport sk(kClock, score);
	s.sel = sk.select_checkpoint(cps, target);
	if (s.sel < 0)
		return s;
	sk.restore_checkpoint(cps[s.sel]);
	sk.seek_to_tick(target);
	s.sample_index = sk.sample_index();
	s.deadline_a = sk.timer_deadline(0);
	s.deadline_b = sk.timer_deadline(1);
	s.active_a = sk.timer_active(0);
	s.active_b = sk.timer_active(1);
	s.irq = sk.irq_level();
	s.write_cursor = sk.write_cursor();
	s.pcm = sk.render(frames);
	s.notices = sk.notices();
	s.end = sk.current_time();
	return s;
}

// ---------------------------------------------------------------------------
// group timer_order
// ---------------------------------------------------------------------------

int case_timer_same_tick_triple(void)
{
	std::vector<opm_write_record> score = triple_score();

	// --- long continuous run: 24 samples reach the tick-1024 cluster and the
	//     rescheduled 2048 deadlines are still pending afterwards
	opm_transport long_run(kClock, score);
	std::vector<opm_frame> long_pcm = long_run.render(24);
	std::vector<opm_notice> const &long_notes = long_run.notices();
	TASK_CHECK(long_pcm.size() == 24);

	// the four notices at tick 1024 in the mandated order
	std::vector<opm_notice> at1024;
	size_t first_idx[4];
	int found = 0;
	for (size_t i = 0; i < long_notes.size(); ++i)
	{
		if (long_notes[i].tick == 1024)
		{
			if (found < 4) first_idx[found] = i;
			++found;
			at1024.push_back(long_notes[i]);
		}
	}
	TASK_CHECK(found == 4);
	TASK_CHECK(at1024.size() == 4);
	TASK_CHECK(at1024[0].kind == opm_notice_kind::timer_a_expired);
	TASK_CHECK(at1024[1].kind == opm_notice_kind::irq_level_changed);
	TASK_CHECK(at1024[1].irq_asserted == true);
	TASK_CHECK(at1024[2].kind == opm_notice_kind::timer_b_expired);
	TASK_CHECK(at1024[3].kind == opm_notice_kind::external_write);
	TASK_CHECK(at1024[3].address == 0);
	TASK_CHECK(at1024[3].data == 1);
	// strict trigger order across the whole log
	TASK_CHECK(first_idx[0] < first_idx[1]);
	TASK_CHECK(first_idx[1] < first_idx[2]);
	TASK_CHECK(first_idx[2] < first_idx[3]);
	// nothing happens before the common tick
	TASK_CHECK(long_notes.front().tick == 1024);

	// deadline positions after the cluster: both timers replaced with 1024+1024
	TASK_CHECK(long_run.timer_active(0) && long_run.timer_active(1));
	TASK_CHECK(long_run.timer_deadline(0) == 2048);
	TASK_CHECK(long_run.timer_deadline(1) == 2048);
	// the 0x1b write at 1024 opened a 64-tick busy window ending at 1088
	TASK_CHECK(long_run.busy_deadline() == 1088);
	TASK_CHECK(long_run.irq_level() == true);

	// --- short chunking (one sample per call) must be identical
	opm_transport chunked(kClock, score);
	std::vector<opm_frame> chunk_pcm;
	for (int i = 0; i < 24; ++i)
	{
		std::vector<opm_frame> f = chunked.render(1);
		TASK_CHECK(f.size() == 1);
		chunk_pcm.push_back(f[0]);
	}
	TASK_CHECK(frames_eq(chunk_pcm, long_pcm));
	// both runs render the same 24 samples (through tick ~1472), so each log
	// contains exactly the four tick-1024 cluster notices
	std::vector<opm_notice> chunk_prefix;
	for (opm_notice const &n : chunked.notices())
		if (n.tick == 1024) chunk_prefix.push_back(n);
	TASK_CHECK(chunk_prefix.size() == 4);
	TASK_CHECK(notices_eq(chunk_prefix, std::vector<opm_notice>{ long_notes[0], long_notes[1], long_notes[2], long_notes[3] }));

	// --- checkpoint bank with one checkpoint per sample
	opm_transport bank(kClock, score);
	std::vector<opm_checkpoint> cps;
	cps.push_back(bank.checkpoint());
	for (int i = 0; i < 16; ++i)
		bank.render(1);
	opm_checkpoint cp_at_target = bank.checkpoint(); // after samples 0..15
	cps.push_back(cp_at_target);

	// this save point sits between sample 15 (r~960) and sample 16 (r~1024.007)
	opm_rational cp_time = bank.checkpoint_time(cp_at_target);
	TASK_CHECK(opm_transport::rational_compare(cp_time, opm_rational{ 1024, 1 }) == 0);
	opm_rational r15{ 15ull * kClock, 55930u };
	opm_rational r16{ 16ull * kClock, 55930u };
	TASK_CHECK(opm_transport::rational_compare(r15, cp_time) < 0);
	TASK_CHECK(opm_transport::rational_compare(cp_time, r16) < 0);
	TASK_CHECK(cp_at_target.sample_index == 16);
	TASK_CHECK(cp_at_target.write_cursor == 4); // the tick-1024 write is still pending
	TASK_CHECK(cp_at_target.timer_deadline[0] == 1024);
	TASK_CHECK(cp_at_target.timer_deadline[1] == 1024);

	int sel = bank.select_checkpoint(cps, 1024);
	TASK_CHECK(sel == 1);
	TASK_CHECK(opm_transport::rational_compare(bank.checkpoint_time(cps[sel]), opm_rational{ 1024, 1 }) == 0);

	// restore exactly the at-target checkpoint and let the new segment handle
	// the target moment itself
	opm_transport seeked(kClock, score);
	seeked.restore_checkpoint(cps[sel]);
	seeked.seek_to_tick(1024); // nothing strictly before target to digest
	TASK_CHECK(seeked.sample_index() == 16);
	TASK_CHECK(seeked.write_cursor() == 4);
	TASK_CHECK(seeked.timer_deadline(0) == 1024);
	TASK_CHECK(seeked.timer_deadline(1) == 1024);
	std::vector<opm_frame> seek_pcm = seeked.render(24); // samples 16..39
	TASK_CHECK(seek_pcm.size() == 24);
	// the seek segment's first four notices are the same triple order
	TASK_CHECK(seeked.notices().size() >= 4);
	TASK_CHECK(seeked.notices()[0].kind == opm_notice_kind::timer_a_expired);
	TASK_CHECK(seeked.notices()[0].tick == 1024);
	TASK_CHECK(seeked.notices()[1].kind == opm_notice_kind::irq_level_changed);
	TASK_CHECK(seeked.notices()[2].kind == opm_notice_kind::timer_b_expired);
	TASK_CHECK(seeked.notices()[3].kind == opm_notice_kind::external_write);
	// and its PCM is the continuous stream's samples 16..39 (a 40-sample ref)
	opm_transport ref40(kClock, score);
	std::vector<opm_frame> ref40_pcm = ref40.render(40);
	for (int j = 0; j < 24; ++j)
		TASK_CHECK(frame_eq(seek_pcm[j], ref40_pcm[16 + j]));

	// --- restore from an EARLIER checkpoint (after 8 samples) and digest
	opm_transport early(kClock, score);
	std::vector<opm_checkpoint> early_cps;
	early_cps.push_back(early.checkpoint());
	for (int i = 0; i < 8; ++i) early.render(1);
	opm_checkpoint cp_early = early.checkpoint();
	TASK_CHECK(cp_early.sample_index == 8);
	opm_transport via_early(kClock, score);
	via_early.restore_checkpoint(cp_early);
	via_early.seek_to_tick(1024); // replays samples 8..15 internally
	TASK_CHECK(via_early.sample_index() == 16);
	TASK_CHECK(via_early.write_cursor() == 4);
	TASK_CHECK(via_early.timer_deadline(0) == 1024);
	std::vector<opm_frame> via_early_pcm = via_early.render(24);
	TASK_CHECK(frames_eq(via_early_pcm, seek_pcm));
	TASK_CHECK(notices_eq(via_early.notices(), seeked.notices()));

	printf("  triple ordering OK; at-1024 sequence verified across long/chunk/seek\n");
	return 0;
}

int case_timer_replace_cancel(void)
{
	std::vector<opm_write_record> score = replacement_score();

	opm_transport t(kClock, score);

	// 20 samples (~tick 1216): tick-0 setup and the tick-1000 cancel processed
	std::vector<opm_frame> f1 = t.render(20);
	TASK_CHECK(f1.size() == 20);
	TASK_CHECK(!t.timer_active(0) && !t.timer_active(1));
	TASK_CHECK(t.timer_deadline(0) == OPM_TICK_NONE);
	TASK_CHECK(t.timer_deadline(1) == OPM_TICK_NONE);
	TASK_CHECK(t.notices().empty()); // cancellation and reprogramming are internal

	// checkpoint right after the cancel, for restore comparison
	opm_checkpoint cp_cancel = t.checkpoint();
	TASK_CHECK(cp_cancel.timer_active[0] == false);

	// 40 more samples (~tick 3776): tick-2000 reload schedules A at 4048,
	// but the 4048 expiry is not reached yet
	std::vector<opm_frame> f2 = t.render(40);
	TASK_CHECK(f2.size() == 40);
	TASK_CHECK(t.timer_active(0) == true);
	TASK_CHECK(t.timer_deadline(0) == 4048);
	TASK_CHECK(!t.timer_active(1));

	// 40 more samples (~tick 6336): A fires at 4048 and again at 6096; the
	// canceled old 65536 plan must never fire
	std::vector<opm_frame> f3 = t.render(40);
	TASK_CHECK(f3.size() == 40);
	std::vector<uint64_t> a_ticks;
	for (opm_notice const &n : t.notices())
		if (n.kind == opm_notice_kind::timer_a_expired) a_ticks.push_back(n.tick);
	TASK_CHECK(a_ticks.size() == 2);
	TASK_CHECK(a_ticks[0] == 4048);
	TASK_CHECK(a_ticks[1] == 6096);
	for (opm_notice const &n : t.notices())
		TASK_CHECK(n.kind != opm_notice_kind::timer_b_expired);
	// the first A expiry asserted IRQ; the second finds it already asserted
	std::vector<opm_notice> irqs;
	for (opm_notice const &n : t.notices())
		if (n.kind == opm_notice_kind::irq_level_changed) irqs.push_back(n);
	TASK_CHECK(irqs.size() == 1);
	TASK_CHECK(irqs[0].tick == 4048 && irqs[0].irq_asserted == true);

	// --- short chunks of 13 samples over the whole 100-sample span
	opm_transport chunked(kClock, score);
	std::vector<opm_frame> chunk_pcm;
	for (uint64_t done = 0; done < 100; done += 13)
	{
		uint64_t n = std::min<uint64_t>(13, 100 - done);
		std::vector<opm_frame> part = chunked.render(n);
		chunk_pcm.insert(chunk_pcm.end(), part.begin(), part.end());
	}
	std::vector<opm_frame> long_pcm;
	long_pcm.insert(long_pcm.end(), f1.begin(), f1.end());
	long_pcm.insert(long_pcm.end(), f2.begin(), f2.end());
	long_pcm.insert(long_pcm.end(), f3.begin(), f3.end());
	TASK_CHECK(frames_eq(chunk_pcm, long_pcm));
	TASK_CHECK(notices_eq(chunked.notices(), t.notices()));

	// --- restore the post-cancel checkpoint into a fresh transport and replay
	//     the remaining 80 samples; output and notices must match
	opm_transport restored(kClock, score);
	restored.restore_checkpoint(cp_cancel);
	std::vector<opm_frame> r_pcm = restored.render(80);
	std::vector<opm_frame> expect_pcm = f2;
	expect_pcm.insert(expect_pcm.end(), f3.begin(), f3.end());
	TASK_CHECK(frames_eq(r_pcm, expect_pcm));
	TASK_CHECK(notices_eq(restored.notices(), t.notices()));

	printf("  timer replacement/cancel + save/restore + chunking OK\n");
	return 0;
}

// Exact rational/integer coincidence: with C=2822400 the chip reports 44100 and
// sample k sits at integer tick 64*k, so tick 128 is simultaneously Timer A
// deadline, a score write tick and sample k=2. This proves the "timers then
// writes then the coincident PCM sample last" order end-to-end, using a key-on
// write whose effect is audible in the sample generated at that moment.
int case_timer_sample_at_same_tick_last(void)
{
	constexpr uint32_t aligned_clock = 2822400u; // 64 * 44100
	TASK_CHECK(aligned_clock / (2u * 32u) == 44100u);

	auto build_aligned = [&](uint64_t event_tick) {
		std::vector<opm_write_record> s;
		// Timer A period exactly 128 input ticks: TA=1022 -> (1024-1022)*64 = 128
		rec(s, 0, 0x10, 0xff); // TA high byte (1022 >> 2 = 255)
		rec(s, 0, 0x11, 0x02); // TA low 2 bits (1022 & 3 = 2)
		rec(s, 0, 0x14, 0x05); // load + enable Timer A
		setup_channel(s, 0, 2, 0xc0, 0x4a, 0x01); // channel 2 instrument, no keyon
		key_on(s, event_tick, 2, true);            // key-on channel 2 at the event tick
		rec(s, event_tick, 0x1b, 0x40);           // external write (CT data = 1)
		return s;
	};

	// X: key-on + external write exactly at tick 128, together with A and sample 2
	opm_transport x(aligned_clock, build_aligned(128));
	TASK_CHECK(x.sample_rate() == 44100);
	std::vector<opm_frame> fx = x.render(4); // samples at ticks 0, 64, 128, 192
	TASK_CHECK(fx.size() == 4);
	TASK_CHECK(opm_transport::rational_compare(x.current_time(), opm_rational{ 192, 1 }) == 0);

	std::vector<opm_notice> n128;
	for (opm_notice const &n : x.notices())
		if (n.tick == 128) n128.push_back(n);
	TASK_CHECK(n128.size() == 3);
	TASK_CHECK(n128[0].kind == opm_notice_kind::timer_a_expired);
	TASK_CHECK(n128[1].kind == opm_notice_kind::irq_level_changed);
	TASK_CHECK(n128[1].irq_asserted == true);
	TASK_CHECK(n128[2].kind == opm_notice_kind::external_write);
	TASK_CHECK(n128[2].data == 1);

	// channel 2 is unkeyed at samples 0 and 1 (ticks 0 and 64)
	TASK_CHECK(fx[0].left == 0 && fx[0].right == 0);
	TASK_CHECK(fx[1].left == 0 && fx[1].right == 0);
	// the tick-128 writes are applied before sample 2 is generated -> audible
	TASK_CHECK(fx[2].left != 0 || fx[2].right != 0);
	TASK_CHECK(fx[3].left != 0 || fx[3].right != 0);

	// Y: same writes one tick early (127); sample 2 must be bit-identical
	opm_transport y(aligned_clock, build_aligned(127));
	std::vector<opm_frame> fy = y.render(4);
	TASK_CHECK(frames_eq(fx, fy));

	// Z: writes one tick late (129); the coincident sample 2 at tick 128 is
	// generated before the key-on and stays silent; sample 3 at tick 192 hears it
	opm_transport z(aligned_clock, build_aligned(129));
	std::vector<opm_frame> fz = z.render(4);
	TASK_CHECK(fz[2].left == 0 && fz[2].right == 0);
	TASK_CHECK(fz[3].left != 0 || fz[3].right != 0);

	// save point exactly at tick 128 (after samples 0 and 1, target events fresh)
	opm_transport bank(aligned_clock, build_aligned(128));
	bank.render(1);
	bank.render(1);
	opm_checkpoint cp128 = bank.checkpoint();
	TASK_CHECK(opm_transport::rational_compare(bank.checkpoint_time(cp128), opm_rational{ 128, 1 }) == 0);
	TASK_CHECK(cp128.sample_index == 2);
	TASK_CHECK(cp128.timer_deadline[0] == 128);

	opm_transport seeked(aligned_clock, build_aligned(128));
	seeked.restore_checkpoint(cp128);
	seeked.seek_to_tick(128);
	std::vector<opm_frame> sp = seeked.render(2); // samples 2 and 3
	TASK_CHECK(sp.size() == 2);
	TASK_CHECK(frame_eq(sp[0], fx[2]));
	TASK_CHECK(frame_eq(sp[1], fx[3]));
	TASK_CHECK(seeked.notices().size() == 3);
	TASK_CHECK(notices_eq(seeked.notices(), n128));

	printf("  aligned tick-128 coincidence (A+B? no B, writes, sample-last) OK; frame2=%d/%d\n",
	       fx[2].left, fx[2].right);
	return 0;
}

// ---------------------------------------------------------------------------
// group seek
// ---------------------------------------------------------------------------

int case_seek_main_score_sample_exact(void)
{
	MainFixture fx = build_main_fixture();
	TASK_CHECK(fx.ref_pcm.size() == 16384);
	TASK_CHECK(!fx.ref_notices.empty());
	TASK_CHECK(fx.chunk_frames_ok);
	TASK_CHECK(fx.chunk_notices_ok);

	// a probe transport sharing the score lets us evaluate checkpoint positions
	opm_transport time_probe(kClock, fx.score);

	const uint64_t targets[] = { 0, 1, 40000, 65536, 120000, 130000, 200000 };
	const uint64_t seg_frames = 4000;

	for (uint64_t T : targets)
	{
		SeekSegment s = run_seek_segment(fx.cps, fx.score, T, seg_frames);
		TASK_CHECK(s.sel >= 0);
		TASK_CHECK(s.sample_index + seg_frames <= fx.ref_pcm.size());

		// checkpoint selection rule: chosen point resume time <= T and it is the
		// latest (greatest resume time) among all eligible save points
		opm_rational target_time{ T, 1 };
		opm_rational chosen_time = time_probe.checkpoint_time(fx.cps[s.sel]);
		TASK_CHECK(opm_transport::rational_compare(chosen_time, target_time) <= 0);
		for (size_t i = 0; i < fx.cps.size(); ++i)
		{
			opm_rational ti = time_probe.checkpoint_time(fx.cps[i]);
			if (opm_transport::rational_compare(ti, target_time) <= 0)
				TASK_CHECK(opm_transport::rational_compare(ti, chosen_time) <= 0);
		}

		// sample-by-sample PCM identity with the continuous render
		for (uint64_t j = 0; j < seg_frames; ++j)
			TASK_CHECK(frame_eq(s.pcm[j], fx.ref_pcm[s.sample_index + j]));

		// notice stream is exactly the continuous run's window for this segment
		std::vector<opm_notice> expected = window_notices(fx.ref_notices, T, s.end);
		TASK_CHECK(notices_eq(s.notices, expected));
		for (opm_notice const &n : s.notices)
			TASK_CHECK(n.tick >= T);

		// first notice after the seek matches the continuous stream's first
		// notice at or after the target
		if (!expected.empty())
			TASK_CHECK(notice_eq(s.notices.front(), expected.front()));

		// timer deadline positions converge with a from-start positioning run
		opm_transport probe(kClock, fx.score);
		probe.restore_checkpoint(fx.cps[0]);
		probe.seek_to_tick(T);
		TASK_CHECK(probe.sample_index() == s.sample_index);
		TASK_CHECK(probe.write_cursor() == s.write_cursor);
		TASK_CHECK(probe.timer_deadline(0) == s.deadline_a);
		TASK_CHECK(probe.timer_deadline(1) == s.deadline_b);
		TASK_CHECK(probe.timer_active(0) == s.active_a);
		TASK_CHECK(probe.timer_active(1) == s.active_b);
		TASK_CHECK(probe.irq_level() == s.irq);

		printf("  seek T=%llu sel=%d k0=%llu notices=%zu dA=%llu dB=%llu OK\n",
		       (unsigned long long)T, s.sel, (unsigned long long)s.sample_index,
		       s.notices.size(), (unsigned long long)s.deadline_a,
		       (unsigned long long)s.deadline_b);
	}

	// the small program really produced stereo audio with differing channels
	int nonzero = 0;
	int differ = 0;
	for (size_t i = 0; i < fx.ref_pcm.size(); ++i)
	{
		if (fx.ref_pcm[i].left != 0 || fx.ref_pcm[i].right != 0) ++nonzero;
		if (fx.ref_pcm[i].left != fx.ref_pcm[i].right) ++differ;
	}
	TASK_CHECK(nonzero > 1000);
	TASK_CHECK(differ > 1000);
	printf("  stereo content: nonzero frames=%d differing L/R frames=%d\n", nonzero, differ);
	return 0;
}

int case_seek_forward_backward_jumps(void)
{
	MainFixture fx = build_main_fixture(12000, 128);
	TASK_CHECK(fx.chunk_frames_ok);
	TASK_CHECK(fx.chunk_notices_ok);
	const uint64_t jump_order[] = { 65536, 1000, 130000, 40000, 200000, 120000, 0 };
	const uint64_t seg_frames = 1500;

	// one transport reused for repeated restores: forward then backward jumps
	opm_transport mj(kClock, fx.score);
	for (uint64_t T : jump_order)
	{
		int idx = mj.select_checkpoint(fx.cps, T);
		TASK_CHECK(idx >= 0);
		mj.restore_checkpoint(fx.cps[idx]);
		mj.seek_to_tick(T);
		uint64_t k0 = mj.sample_index();
		TASK_CHECK(k0 + seg_frames <= fx.ref_pcm.size());
		std::vector<opm_frame> pcm = mj.render(seg_frames);
		opm_rational end = mj.current_time();
		for (uint64_t j = 0; j < seg_frames; ++j)
			TASK_CHECK(frame_eq(pcm[j], fx.ref_pcm[k0 + j]));
		std::vector<opm_notice> expected = window_notices(fx.ref_notices, T, end);
		TASK_CHECK(notices_eq(mj.notices(), expected));
		printf("  jump T=%llu -> cp=%d k0=%llu notices=%zu first=%s tick=%llu\n",
		       (unsigned long long)T, idx, (unsigned long long)k0, mj.notices().size(),
		       mj.notices().empty() ? "none" : "notice",
		       mj.notices().empty() ? 0 : (unsigned long long)mj.notices().front().tick);
	}
	return 0;
}

// ---------------------------------------------------------------------------
// group notices
// ---------------------------------------------------------------------------

int case_notice_stream_semantics(void)
{
	std::vector<opm_write_record> score = notice_score();

	opm_transport ref(kClock, score);
	std::vector<opm_frame> ref_pcm = ref.render(220);
	std::vector<opm_notice> const &notes = ref.notices();
	printf("  notice-score stream (%zu notices):\n", notes.size());
	print_notices(notes);
	TASK_CHECK(ref_pcm.size() == 220);

	// exact prefix through the first post-restart A expiry at 9024
	struct Expected { uint64_t tick; opm_notice_kind kind; bool irq; uint8_t data; };
	const Expected expect_prefix[] = {
		{ 1024, opm_notice_kind::timer_a_expired, false, 0 },
		{ 1024, opm_notice_kind::irq_level_changed, true, 0 },
		{ 1024, opm_notice_kind::timer_b_expired, false, 0 },
		{ 2048, opm_notice_kind::timer_a_expired, false, 0 },
		{ 2048, opm_notice_kind::timer_b_expired, false, 0 },
		{ 3072, opm_notice_kind::timer_a_expired, false, 0 },
		{ 3072, opm_notice_kind::timer_b_expired, false, 0 },
		{ 4096, opm_notice_kind::timer_a_expired, false, 0 },
		{ 4096, opm_notice_kind::timer_b_expired, false, 0 },
		{ 5000, opm_notice_kind::irq_level_changed, false, 0 },
		{ 8500, opm_notice_kind::external_write, false, 3 },
		{ 9024, opm_notice_kind::timer_a_expired, false, 0 },
		{ 9024, opm_notice_kind::irq_level_changed, true, 0 },
	};
	size_t pi = 0;
	for (opm_notice const &n : notes)
	{
		if (n.tick > 9024) break;
		TASK_CHECK(pi < sizeof(expect_prefix) / sizeof(expect_prefix[0]));
		Expected const &e = expect_prefix[pi++];
		TASK_CHECK(n.tick == e.tick);
		TASK_CHECK(n.kind == e.kind);
		if (e.kind == opm_notice_kind::irq_level_changed) TASK_CHECK(n.irq_asserted == e.irq);
		if (e.kind == opm_notice_kind::external_write) TASK_CHECK(n.data == e.data);
	}
	TASK_CHECK(pi == sizeof(expect_prefix) / sizeof(expect_prefix[0]));

	// every 0x1b score write produced exactly one matching external notice
	for (opm_write_record const &r : score)
	{
		if (r.address != 0x1b) continue;
		uint8_t want = uint8_t(r.data >> 6);
		int hits = 0;
		for (opm_notice const &n : notes)
			if (n.kind == opm_notice_kind::external_write && n.tick == r.tick && n.data == want)
				++hits;
		TASK_CHECK(hits == 1);
	}

	// IRQ level edges in order: assert at 1024, deassert at 5000, reassert 9024
	std::vector<std::pair<uint64_t,bool>> irq_edges;
	for (opm_notice const &n : notes)
		if (n.kind == opm_notice_kind::irq_level_changed)
			irq_edges.push_back({ n.tick, n.irq_asserted });
	TASK_CHECK(irq_edges.size() >= 3);
	TASK_CHECK(irq_edges[0].first == 1024 && irq_edges[0].second == true);
	TASK_CHECK(irq_edges[1].first == 5000 && irq_edges[1].second == false);
	TASK_CHECK(irq_edges[2].first == 9024 && irq_edges[2].second == true);

	// chunked rendering (7 samples/chunk) gives the same stream and PCM
	opm_transport chunked(kClock, score);
	std::vector<opm_frame> cpcm;
	for (uint64_t done = 0; done < 220; done += 7)
	{
		uint64_t n = std::min<uint64_t>(7, 220 - done);
		std::vector<opm_frame> p = chunked.render(n);
		cpcm.insert(cpcm.end(), p.begin(), p.end());
	}
	TASK_CHECK(frames_eq(cpcm, ref_pcm));
	TASK_CHECK(notices_eq(chunked.notices(), notes));

	// seek to the tick-5000 reset moment from a per-sample checkpoint bank;
	// the first published notice after the seek must be the IRQ deassert at 5000
	opm_transport bank(kClock, score);
	std::vector<opm_checkpoint> cps;
	cps.push_back(bank.checkpoint());
	for (int i = 0; i < 79; ++i) bank.render(1);
	opm_checkpoint cp5000 = bank.checkpoint();
	cps.push_back(cp5000);
	TASK_CHECK(opm_transport::rational_compare(bank.checkpoint_time(cp5000), opm_rational{ 5000, 1 }) == 0);
	TASK_CHECK(cp5000.irq_level == true); // IRQ was asserted since tick 1024

	opm_transport seeked(kClock, score);
	int sel = seeked.select_checkpoint(cps, 5000);
	TASK_CHECK(sel == 1);
	seeked.restore_checkpoint(cps[sel]);
	seeked.seek_to_tick(5000);
	TASK_CHECK(seeked.notices().empty()); // digest is strict-before; nothing at 5000 yet
	std::vector<opm_frame> spcm = seeked.render(120);
	TASK_CHECK(spcm.size() == 120);
	TASK_CHECK(!seeked.notices().empty());
	TASK_CHECK(seeked.notices()[0].tick == 5000);
	TASK_CHECK(seeked.notices()[0].kind == opm_notice_kind::irq_level_changed);
	TASK_CHECK(seeked.notices()[0].irq_asserted == false);
	// no early (pre-5000) notice leaked, and the suffix matches the continuous run
	for (opm_notice const &n : seeked.notices())
		TASK_CHECK(n.tick >= 5000);
	std::vector<opm_notice> expected = window_notices(notes, 5000, seeked.current_time());
	TASK_CHECK(notices_eq(seeked.notices(), expected));
	// each notice published exactly once: counts match the reference window
	for (opm_notice const &n : seeked.notices())
	{
		int c1 = 0, c2 = 0;
		for (opm_notice const &m : seeked.notices()) if (notice_eq(n, m)) ++c1;
		for (opm_notice const &m : expected) if (notice_eq(n, m)) ++c2;
		TASK_CHECK(c1 == c2 && c1 == 1);
	}

	printf("  notice stream/IRQ edges/external writes/seek-first-notice OK\n");
	return 0;
}

int case_bare_chip_interface(void)
{
	// the original chip interface must keep running exactly as before; this is
	// the task_support/baseline.cpp sequence driven through a plain interface
	struct bare_interface : ymfm_interface { };
	bare_interface intf;
	ym2151 chip(intf);
	chip.reset();
	TASK_CHECK(chip.sample_rate(3579545) == 55930);
	auto write = [&](unsigned a, unsigned data) { chip.write_address(uint8_t(a)); chip.write_data(uint8_t(data)); };
	write(0x20, 0xc7); write(0x28, 0x4a);
	for (unsigned i = 0; i < 4; ++i)
	{
		write(0x40 + i * 8, 1);
		write(0x60 + i * 8, 0);
		write(0x80 + i * 8, 31);
	}
	write(0x08, 0x78);
	ym2151::output_data out[1024];
	chip.generate(out, 1024);
	int active = 0;
	for (unsigned i = 0; i < 1024; ++i)
	{
		TASK_CHECK(out[i].data[0] == out[i].data[1]);
		active += (out[i].data[0] != 0);
	}
	TASK_CHECK(active >= 100);

	// and a transport-built chip coexists in the same process with its own clock
	opm_transport transport(kClock, main_score());
	std::vector<opm_frame> f = transport.render(64);
	TASK_CHECK(f.size() == 64);
	int tactive = 0;
	for (opm_frame const &fr : f) if (fr.left != 0 || fr.right != 0) ++tactive;
	TASK_CHECK(tactive > 0);
	printf("  bare ym2151 baseline sequence active=%d; coexisting transport active=%d\n", active, tactive);
	return 0;
}

} // namespace

// ---------------------------------------------------------------------------
// case registration consumed by task_support/driver.c
// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
	{ "timer_order", "same_tick_a_b_write_order",     case_timer_same_tick_triple },
	{ "timer_order", "timer_replace_cancel_restore", case_timer_replace_cancel },
	{ "timer_order", "same_tick_sample_last_aligned", case_timer_sample_at_same_tick_last },
	{ "seek",        "main_score_sample_exact",       case_seek_main_score_sample_exact },
	{ "seek",        "forward_backward_jumps",        case_seek_forward_backward_jumps },
	{ "notices",     "irq_external_stream_and_seek",  case_notice_stream_semantics },
	{ "notices",     "bare_chip_interface",           case_bare_chip_interface },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
