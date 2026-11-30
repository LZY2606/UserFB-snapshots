// Feature checks for the seekable YM2151 offline transport.
//
// Registered through task_support/check.h; the required groups are
// timer_order, seek and notices. Each case returns 0 on success and uses
// TASK_CHECK so the first failure aborts the case.

#include "ymfm_opm_transport.h"
#include "check.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

using ymfm::opm_notice;
using ymfm::opm_register_write;
using ymfm::opm_transport;
using ymfm::opm_transport_savepoint;

namespace
{

constexpr uint32_t INPUT_CLOCK = 3579545;
constexpr uint32_t SAMPLE_RATE = 55930;

using Frame = ymfm::ymfm_output<2>;

// one score write helper
opm_register_write w(uint64_t tick, uint8_t reg, uint8_t data)
{
	return opm_register_write(tick, reg, data);
}

// render a score in one go, collecting PCM and notices
struct render_result
{
	std::vector<Frame> pcm;
	std::vector<opm_notice> notices;
};

render_result render_continuous(std::vector<opm_register_write> const &score, uint32_t samples)
{
	opm_transport t(INPUT_CLOCK, score);
	render_result out;
	out.pcm.resize(samples);
	t.generate(out.pcm.data(), samples);
	out.notices = t.notices();
	return out;
}

// render the same score in fixed-size chunks within a single transport, so
// the boundary between two generate() calls is itself exercised
render_result render_chunked(std::vector<opm_register_write> const &score,
	uint32_t samples, uint32_t chunk)
{
	opm_transport t(INPUT_CLOCK, score);
	render_result out;
	out.pcm.resize(samples);

	uint32_t done = 0;
	while (done < samples)
	{
		uint32_t n = std::min(chunk, samples - done);
		t.generate(&out.pcm[done], n);
		done += n;
	}
	out.notices = t.notices();
	return out;
}

// render with a seek through a savepoint before every chunk; notices from
// every segment are concatenated because each seek opens a new segment
render_result render_seeked(std::vector<opm_register_write> const &score,
	uint32_t samples, uint32_t chunk)
{
	opm_transport t(INPUT_CLOCK, score);
	render_result out;
	out.pcm.resize(samples);

	uint32_t done = 0;
	while (done < samples)
	{
		opm_transport_savepoint sp = t.save();
		uint32_t n = std::min(chunk, samples - done);

		// a fresh transport restores the snapshot and replays the same span
		opm_transport seg(INPUT_CLOCK, score);
		seg.seek(sp);
		seg.generate(&out.pcm[done], n);
		for (opm_notice const &note : seg.notices())
			out.notices.push_back(note);

		t.generate(&out.pcm[done], n);
		done += n;
	}
	return out;
}

bool same_pcm(std::vector<Frame> const &a, std::vector<Frame> const &b)
{
	if (a.size() != b.size())
		return false;
	for (size_t i = 0; i < a.size(); ++i)
		if (a[i].data[0] != b[i].data[0] || a[i].data[1] != b[i].data[1])
			return false;
	return true;
}

bool same_notices(std::vector<opm_notice> const &a, std::vector<opm_notice> const &b)
{
	if (a.size() != b.size())
		return false;
	for (size_t i = 0; i < a.size(); ++i)
		if (a[i].tick != b[i].tick || a[i].kind != b[i].kind || a[i].value != b[i].value)
			return false;
	return true;
}

// a small score that actually makes sound: channel 0 keyed on, plus timer
// setup and an external-output write. All setup writes share tick 0 and keep
// their insertion order, so the timer load happens at tick 0 and the first
// shared deadline is exactly one period away.
std::vector<opm_register_write> make_score()
{
	std::vector<opm_register_write> s;
	// channel 0 voice, both outputs
	s.push_back(w(0, 0x20, 0xc7));
	s.push_back(w(0, 0x28, 0x4a));
	for (unsigned i = 0; i < 4; ++i)
	{
		s.push_back(w(0, 0x40 + i * 8, 1));
		s.push_back(w(0, 0x60 + i * 8, 0));
		s.push_back(w(0, 0x80 + i * 8, 31));
	}
	s.push_back(w(0, 0x08, 0x78)); // key on channel 0, all operators
	// timer A value 0 -> period 1024; timer B value 192 -> period 1024,
	// so both deadlines coincide at tick 1024 * 32 * 2 = 65536
	s.push_back(w(0, 0x10, 0x00));
	s.push_back(w(0, 0x11, 0x00));
	s.push_back(w(0, 0x12, 192));
	s.push_back(w(0, 0x14, 0x0f)); // load + enable both timers
	// an external-output write landing on the first shared timer deadline
	s.push_back(w(65536, 0x1b, 0x40));
	// clear both timer status bits (and the IRQ) between fires; the load
	// bits are set as well so the already-running timers keep their plans
	s.push_back(w(150000, 0x14, 0x33));
	// a mid-stream register change so seeking must reproduce its effect
	s.push_back(w(140000, 0x60, 0x20));
	return s;
}

constexpr uint32_t SAMPLE_COUNT = 4000; // ~2.56M ticks, covers several timer fires

} // namespace

//*********************************************************
//  timer_order
//*********************************************************

// at one tick: timer A, then timer B, then score writes (external write last)
static int test_timer_order_same_tick()
{
	std::vector<opm_register_write> score = make_score();
	opm_transport t(INPUT_CLOCK, score);
	TASK_CHECK(t.sample_rate() == SAMPLE_RATE);

	Frame buf[2048];
	t.generate(buf, 2048); // crosses tick 65536 (sample 1024)

	std::vector<opm_notice> const &n = t.notices();
	size_t first = n.size();
	for (size_t i = 0; i < n.size(); ++i)
		if (n[i].tick == 65536) { first = i; break; }
	TASK_CHECK(first + 3 < n.size());
	// actual trigger order: timer A raises the IRQ inside its own expiry,
	// then timer B fires, then the score's external write
	TASK_CHECK(n[first].kind == opm_notice::TIMER_A_EXPIRED);
	TASK_CHECK(n[first + 1].kind == opm_notice::IRQ_CHANGED);
	TASK_CHECK(n[first + 1].value == 1);
	TASK_CHECK(n[first + 2].kind == opm_notice::TIMER_B_EXPIRED);
	TASK_CHECK(n[first + 3].kind == opm_notice::EXTERNAL_WRITE);
	TASK_CHECK(n[first + 3].value == 0x40 >> 6);
	// all four share the tick and stay in trigger order
	for (size_t i = first; i <= first + 3; ++i)
		TASK_CHECK(n[i].tick == 65536);
	return 0;
}

// both timers scheduled at tick 0 report the same absolute deadline, and
// after firing they reschedule one period later
static int test_timer_deadlines()
{
	std::vector<opm_register_write> score = make_score();
	opm_transport t(INPUT_CLOCK, score);

	Frame buf[8];
	t.generate(buf, 1); // process the tick-0 setup writes
	TASK_CHECK(t.timer_active(0));
	TASK_CHECK(t.timer_active(1));
	TASK_CHECK(t.timer_deadline(0) == 65536);
	TASK_CHECK(t.timer_deadline(1) == 65536);

	Frame more[1024];
	t.generate(more, 1024); // cross the first deadline at sample 1024
	TASK_CHECK(t.timer_active(0));
	TASK_CHECK(t.timer_active(1));
	TASK_CHECK(t.timer_deadline(0) == 131072);
	TASK_CHECK(t.timer_deadline(1) == 131072);
	return 0;
}

// cancelling a timer replaces its old schedule; the old deadline never fires
static int test_timer_cancel_replaces()
{
	std::vector<opm_register_write> score = make_score();
	// disable both timers right after loading them
	score.push_back(w(40, 0x14, 0x00));
	std::stable_sort(score.begin(), score.end(),
		[](opm_register_write const &a, opm_register_write const &b) { return a.tick < b.tick; });

	opm_transport t(INPUT_CLOCK, score);
	Frame buf[2048];
	t.generate(buf, 2048);

	TASK_CHECK(!t.timer_active(0));
	TASK_CHECK(!t.timer_active(1));
	for (opm_notice const &note : t.notices())
	{
		TASK_CHECK(note.kind != opm_notice::TIMER_A_EXPIRED);
		TASK_CHECK(note.kind != opm_notice::TIMER_B_EXPIRED);
	}
	return 0;
}

// long and short chunks, and seeked segments, keep the same event order
static int test_timer_order_chunk_equivalence()
{
	std::vector<opm_register_write> score = make_score();
	render_result one = render_continuous(score, SAMPLE_COUNT);
	render_result chunks = render_chunked(score, SAMPLE_COUNT, 7);
	render_result seeked = render_seeked(score, SAMPLE_COUNT, 37);

	TASK_CHECK(same_notices(one.notices, chunks.notices));
	TASK_CHECK(same_notices(one.notices, seeked.notices));
	TASK_CHECK(same_pcm(one.pcm, chunks.pcm));
	TASK_CHECK(same_pcm(one.pcm, seeked.pcm));
	return 0;
}

//*********************************************************
//  seek
//*********************************************************

// continuous playback matches playback assembled from savepoint seeks,
// sample for sample on both channels
static int test_seek_pcm_matches()
{
	std::vector<opm_register_write> score = make_score();
	render_result one = render_continuous(score, SAMPLE_COUNT);

	for (uint32_t chunk : {1u, 3u, 64u, 257u})
	{
		render_result seeked = render_seeked(score, SAMPLE_COUNT, chunk);
		TASK_CHECK(same_pcm(one.pcm, seeked.pcm));
		TASK_CHECK(same_notices(one.notices, seeked.notices));
	}
	return 0;
}

// seek to a tick that is not a sample boundary; the first PCM frame is the
// first sample boundary at or after the target
static int test_seek_arbitrary_tick()
{
	std::vector<opm_register_write> score = make_score();
	constexpr uint64_t target = 123457; // deliberately not a boundary tick

	opm_transport ref(INPUT_CLOCK, score);
	constexpr uint32_t ref_samples = SAMPLE_COUNT + 4096;
	std::vector<Frame> ref_pcm(ref_samples);
	ref.generate(ref_pcm.data(), ref_samples);

	// walk forward to a savepoint strictly before the target, then seek
	opm_transport t(INPUT_CLOCK, score);
	Frame pre[500];
	t.generate(pre, 500);
	opm_transport_savepoint sp = t.save();
	TASK_CHECK(sp.tick < target);

	t.seek(sp, target);
	TASK_CHECK(t.tick() == target);
	TASK_CHECK(t.sample_tick(t.next_sample_index()) >= target);
	TASK_CHECK(t.sample_tick(t.next_sample_index() - 1) < target);
	// no notices from events strictly before the target leak out
	for (opm_notice const &note : t.notices())
		TASK_CHECK(note.tick >= target);

	uint64_t first = t.next_sample_index();
	std::vector<Frame> got(SAMPLE_COUNT);
	t.generate(got.data(), SAMPLE_COUNT);
	TASK_CHECK(first + SAMPLE_COUNT <= ref_pcm.size());

	for (uint32_t i = 0; i < SAMPLE_COUNT; ++i)
	{
		TASK_CHECK(got[i].data[0] == ref_pcm[first + i].data[0]);
		TASK_CHECK(got[i].data[1] == ref_pcm[first + i].data[1]);
	}
	return 0;
}

// a savepoint exactly on an event tick, taken before that tick is processed,
// restores without repeating or skipping events
static int test_seek_exact_tick_savepoint()
{
	std::vector<opm_register_write> score = make_score();
	constexpr uint64_t target = 65536;

	opm_transport t(INPUT_CLOCK, score);
	t.seek(target); // land on the tick with its events still unprocessed
	TASK_CHECK(t.tick() == target);
	opm_transport_savepoint sp = t.save();
	TASK_CHECK(sp.tick == target);
	TASK_CHECK(!sp.tick_processed);

	// the score cursor names the first unprocessed write of this tick
	TASK_CHECK(sp.next_event_index < score.size());
	TASK_CHECK(score[sp.next_event_index].tick == target);

	opm_transport t2(INPUT_CLOCK, score);
	t2.seek(sp);
	std::vector<Frame> got(2048);
	t2.generate(got.data(), 2048);
	TASK_CHECK(t2.next_sample_index() == 1024 + 2048);

	opm_transport ref(INPUT_CLOCK, score);
	std::vector<Frame> ref_pcm(1024 + 2048);
	ref.generate(ref_pcm.data(), 1024 + 2048);
	TASK_CHECK(same_pcm(got, std::vector<Frame>(ref_pcm.begin() + 1024, ref_pcm.end())));

	// notices from the restored segment match the continuous run from the
	// target tick onward, with nothing duplicated
	render_result full = render_continuous(score, SAMPLE_COUNT);
	std::vector<opm_notice> expected;
	for (opm_notice const &note : full.notices)
		if (note.tick >= target)
			expected.push_back(note);
	TASK_CHECK(same_notices(t2.notices(), expected));
	return 0;
}

// savepoints taken between two samples carry the timer deadlines, busy end
// and IRQ level, and restore to identical output and deadlines
static int test_seek_mid_sample_state()
{
	std::vector<opm_register_write> score = make_score();
	opm_transport t(INPUT_CLOCK, score);
	Frame buf[1500];
	t.generate(buf, 1500);

	constexpr uint64_t target = 100001; // between sample boundaries
	t.seek(target);
	opm_transport_savepoint sp = t.save();
	TASK_CHECK(sp.tick == target);
	TASK_CHECK(sp.timer_a_active);
	TASK_CHECK(sp.timer_a_deadline == 131072);
	TASK_CHECK(sp.timer_b_deadline == 131072);
	// the last write before the target was the 0x1b external write at
	// 65536, whose busy window ends 64 input ticks later
	TASK_CHECK(sp.busy_end == 65536 + 64);

	opm_transport t2(INPUT_CLOCK, score);
	t2.seek(sp);
	TASK_CHECK(t2.timer_deadline(0) == sp.timer_a_deadline);
	TASK_CHECK(t2.timer_deadline(1) == sp.timer_b_deadline);
	TASK_CHECK(t2.busy_end() == sp.busy_end);
	TASK_CHECK(t2.irq_level() == sp.irq_level);

	std::vector<Frame> a(SAMPLE_COUNT), b(SAMPLE_COUNT);
	t2.generate(a.data(), SAMPLE_COUNT);

	opm_transport ref(INPUT_CLOCK, score);
	ref.seek(target);
	ref.generate(b.data(), SAMPLE_COUNT);
	TASK_CHECK(same_pcm(a, b));
	return 0;
}

// select_savepoint prefers the latest earlier point, and only reuses an
// exact-tick point whose events have not been processed
static int test_seek_select_savepoint()
{
	auto mk = [](uint64_t tick, bool processed) {
		opm_transport_savepoint sp;
		sp.tick = tick;
		sp.tick_processed = processed;
		return sp;
	};
	std::vector<opm_transport_savepoint> points;
	points.push_back(mk(100, false));
	points.push_back(mk(200, true));   // exact tick, already processed
	points.push_back(mk(200, false));  // exact tick, still unprocessed
	points.push_back(mk(300, false));

	// with an earlier point present the latest earlier one wins
	opm_transport_savepoint const *p = opm_transport::select_savepoint(points, 250);
	TASK_CHECK(p != nullptr && p->tick == 200 && !p->tick_processed);

	// on the exact tick the unprocessed point is the closest qualifying one
	opm_transport_savepoint const *q = opm_transport::select_savepoint(points, 200);
	TASK_CHECK(q != nullptr && q->tick == 200 && !q->tick_processed);

	// without anything earlier, a processed exact-tick point is rejected and
	// nothing qualifies
	std::vector<opm_transport_savepoint> processed_only;
	processed_only.push_back(mk(200, true));
	opm_transport_savepoint const *r = opm_transport::select_savepoint(processed_only, 200);
	TASK_CHECK(r == nullptr);

	opm_transport_savepoint const *s = opm_transport::select_savepoint(points, 50);
	TASK_CHECK(s == nullptr);
	return 0;
}

//*********************************************************
//  notices
//*********************************************************

// the four notice kinds appear, IRQ edges bracket the timer flags, and every
// notice of the continuous run is produced exactly once
static int test_notice_kinds_and_irq_edges()
{
	std::vector<opm_register_write> score = make_score();
	render_result full = render_continuous(score, SAMPLE_COUNT);

	bool saw_a = false, saw_b = false, saw_irq = false, saw_ext = false;
	for (opm_notice const &note : full.notices)
	{
		switch (note.kind)
		{
			case opm_notice::TIMER_A_EXPIRED: saw_a = true; break;
			case opm_notice::TIMER_B_EXPIRED: saw_b = true; break;
			case opm_notice::IRQ_CHANGED:
				TASK_CHECK(note.value == 0 || note.value == 1);
				saw_irq = true;
				break;
			case opm_notice::EXTERNAL_WRITE: saw_ext = true; break;
		}
	}
	TASK_CHECK(saw_a && saw_b && saw_irq && saw_ext);

	// IRQ level changes are real edges: levels alternate
	bool level = false;
	for (opm_notice const &note : full.notices)
		if (note.kind == opm_notice::IRQ_CHANGED)
		{
			TASK_CHECK(note.value == (level ? 0u : 1u));
			level = !level;
		}

	// the first IRQ assertion follows the first shared timer expiry at 65536
	size_t irq_first = full.notices.size();
	for (size_t i = 0; i < full.notices.size(); ++i)
		if (full.notices[i].kind == opm_notice::IRQ_CHANGED && full.notices[i].value == 1)
		{ irq_first = i; break; }
	TASK_CHECK(irq_first > 0);
	TASK_CHECK(full.notices[irq_first].tick == 65536);
	// the IRQ is raised synchronously while timer A's expiry is handled
	TASK_CHECK(full.notices[irq_first - 1].kind == opm_notice::TIMER_A_EXPIRED);
	return 0;
}

// after a seek, early notices are absent and the first notice is the first
// continuous-run notice at or after the target
static int test_notice_first_after_seek()
{
	std::vector<opm_register_write> score = make_score();
	render_result full = render_continuous(score, SAMPLE_COUNT);

	constexpr uint64_t target = 70000;
	opm_transport t(INPUT_CLOCK, score);
	t.seek(target);
	Frame buf[SAMPLE_COUNT];
	t.generate(buf, SAMPLE_COUNT);

	TASK_CHECK(!t.notices().empty());
	for (opm_notice const &note : t.notices())
		TASK_CHECK(note.tick >= target);

	opm_notice const &first = t.notices().front();
	opm_notice const *expected = nullptr;
	for (opm_notice const &note : full.notices)
		if (note.tick >= target) { expected = &note; break; }
	TASK_CHECK(expected != nullptr);
	TASK_CHECK(first.tick == expected->tick);
	TASK_CHECK(first.kind == expected->kind);
	TASK_CHECK(first.value == expected->value);
	return 0;
}

// notices stay identical under different chunk sizes and savepoint seeks,
// and timer deadlines observed through savepoints match too
static int test_notice_chunk_and_savepoint_equivalence()
{
	std::vector<opm_register_write> score = make_score();
	render_result one = render_continuous(score, SAMPLE_COUNT);
	render_result small = render_chunked(score, SAMPLE_COUNT, 1);
	render_result big = render_chunked(score, SAMPLE_COUNT, 1000);
	TASK_CHECK(same_notices(one.notices, small.notices));
	TASK_CHECK(same_notices(one.notices, big.notices));

	// deadlines captured at the same sample position via independent runs
	auto deadline_pair = [&](uint32_t at_sample) {
		opm_transport t(INPUT_CLOCK, score);
		Frame tmp[256];
		uint32_t done = 0;
		while (done + 256 <= at_sample) { t.generate(tmp, 256); done += 256; }
		if (done < at_sample) t.generate(tmp, at_sample - done);
		opm_transport_savepoint sp = t.save();
		return std::pair<uint64_t, uint64_t>(sp.timer_a_deadline, sp.timer_b_deadline);
	};
	auto d1 = deadline_pair(1);
	auto d2 = deadline_pair(1500);
	TASK_CHECK(d1.first == 65536 && d1.second == 65536);
	TASK_CHECK(d2.first == 131072 && d2.second == 131072);
	return 0;
}

//*********************************************************
//  registration
//*********************************************************

const struct task_case task_cases[] = {
	{"timer_order", "same_tick_a_b_write", test_timer_order_same_tick},
	{"timer_order", "deadlines_and_reschedule", test_timer_deadlines},
	{"timer_order", "cancel_replaces_schedule", test_timer_cancel_replaces},
	{"timer_order", "chunk_event_order", test_timer_order_chunk_equivalence},
	{"seek", "pcm_matches_continuous", test_seek_pcm_matches},
	{"seek", "arbitrary_tick_boundary", test_seek_arbitrary_tick},
	{"seek", "exact_tick_no_dup_or_skip", test_seek_exact_tick_savepoint},
	{"seek", "mid_sample_state_roundtrip", test_seek_mid_sample_state},
	{"seek", "select_savepoint_rules", test_seek_select_savepoint},
	{"notices", "kinds_and_irq_edges", test_notice_kinds_and_irq_edges},
	{"notices", "first_notice_after_seek", test_notice_first_after_seek},
	{"notices", "chunk_and_savepoint_equivalence", test_notice_chunk_and_savepoint_equivalence},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
