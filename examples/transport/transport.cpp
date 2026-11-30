//
// Standalone demo of the seekable YM2151 offline transport.
//
// It builds a small in-program score, renders stereo PCM in one pass and
// again through several forward/backward jumps, and checks that:
//   * every render produces sample-identical stereo PCM,
//   * the timer deadlines land on the same absolute ticks,
//   * the first notice after a seek is the same notice in every run,
//   * with both timer deadlines and a register write on one tick, saving,
//     restoring and long/short chunking all keep the same event order.
//
// Compile with:
//
//   c++ -std=c++17 -Isrc transport.cpp ../../src/ymfm_opm_transport.cpp \
//       ../../src/ymfm_opm.cpp -o transport
//

#include "ymfm_opm_transport.h"

#include <algorithm>
#include <cstdio>
#include <vector>

using ymfm::opm_notice;
using ymfm::opm_register_write;
using ymfm::opm_transport;
using ymfm::opm_transport_savepoint;
using ymfm::ym2151;

namespace
{

constexpr uint32_t INPUT_CLOCK = 3579545;
constexpr uint32_t SAMPLE_COUNT = 4000;
using Frame = ymfm::ymfm_output<2>;

opm_register_write wr(uint64_t tick, uint8_t reg, uint8_t data)
{
	return opm_register_write(tick, reg, data);
}

// the score: a keyed-on channel 0 voice, both timers started at tick 0 with
// matching periods, and an external-output write on the first shared deadline
std::vector<opm_register_write> make_score()
{
	std::vector<opm_register_write> s;
	s.push_back(wr(0, 0x20, 0xc7));
	s.push_back(wr(0, 0x28, 0x4a));
	for (unsigned i = 0; i < 4; ++i)
	{
		s.push_back(wr(0, 0x40 + i * 8, 1));
		s.push_back(wr(0, 0x60 + i * 8, 0));
		s.push_back(wr(0, 0x80 + i * 8, 31));
	}
	s.push_back(wr(0, 0x08, 0x78));
	s.push_back(wr(0, 0x10, 0x00));
	s.push_back(wr(0, 0x11, 0x00));
	s.push_back(wr(0, 0x12, 192));
	s.push_back(wr(0, 0x14, 0x0f));
	// both timers first expire at tick 65536; put a register write there too
	s.push_back(wr(65536, 0x1b, 0x40));
	s.push_back(wr(150000, 0x14, 0x33));
	s.push_back(wr(140000, 0x60, 0x20));
	return s;
}

bool pcm_equal(std::vector<Frame> const &a, std::vector<Frame> const &b)
{
	if (a.size() != b.size())
		return false;
	for (size_t i = 0; i < a.size(); ++i)
		if (a[i].data[0] != b[i].data[0] || a[i].data[1] != b[i].data[1])
			return false;
	return true;
}

bool notices_equal(std::vector<opm_notice> const &a, std::vector<opm_notice> const &b)
{
	if (a.size() != b.size())
		return false;
	for (size_t i = 0; i < a.size(); ++i)
		if (a[i].tick != b[i].tick || a[i].kind != b[i].kind || a[i].value != b[i].value)
			return false;
	return true;
}

char const *kind_name(opm_notice::kind_t kind)
{
	switch (kind)
	{
		case opm_notice::TIMER_A_EXPIRED: return "timer A";
		case opm_notice::TIMER_B_EXPIRED: return "timer B";
		case opm_notice::IRQ_CHANGED:     return "irq";
		case opm_notice::EXTERNAL_WRITE:  return "external write";
	}
	return "?";
}

} // namespace

int main()
{
	std::vector<opm_register_write> score = make_score();

	// ---- reference: one continuous render --------------------------------
	opm_transport ref(INPUT_CLOCK, score);
	std::vector<Frame> ref_pcm(SAMPLE_COUNT);
	ref.generate(ref_pcm.data(), SAMPLE_COUNT);
	std::vector<opm_notice> ref_notices = ref.notices();
	std::printf("sample rate            : %u Hz\n", ref.sample_rate());
	std::printf("continuous notices     : %zu\n", ref_notices.size());

	// ---- same render in different chunk sizes ----------------------------
	for (uint32_t chunk : {1u, 7u, 64u, 1000u})
	{
		opm_transport t(INPUT_CLOCK, score);
		std::vector<Frame> pcm(SAMPLE_COUNT);
		for (uint32_t done = 0; done < SAMPLE_COUNT; )
		{
			uint32_t n = std::min(chunk, SAMPLE_COUNT - done);
			t.generate(&pcm[done], n);
			done += n;
		}
		if (!pcm_equal(pcm, ref_pcm) || !notices_equal(t.notices(), ref_notices))
		{
			std::printf("FAIL: chunk size %u differs\n", chunk);
			return 1;
		}
	}
	std::printf("chunk equivalence      : ok\n");

	// ---- forward and backward jumps through savepoints -------------------
	// capture points along the continuous run, then rebuild each span from a
	// fresh transport that seeks to the saved state (backward in time)
	std::vector<opm_transport_savepoint> points;
	opm_transport walker(INPUT_CLOCK, score);
	constexpr uint32_t stride = 333;
	for (uint32_t at = 0; at < SAMPLE_COUNT; at += stride)
	{
		// snapshot at the start of the span, then walk past it
		points.push_back(walker.save());
		Frame tmp[stride];
		walker.generate(tmp, std::min(stride, SAMPLE_COUNT - at));
	}

	std::vector<Frame> jumped_pcm(SAMPLE_COUNT);
	std::vector<opm_notice> jumped_notices;
	for (size_t seg = 0; seg < points.size(); ++seg)
	{
		opm_transport t(INPUT_CLOCK, score);
		t.seek(points[seg]); // restore: may be a jump backward relative to t
		uint32_t start = uint32_t(seg * stride);
		uint32_t n = std::min(stride, SAMPLE_COUNT - start);
		t.generate(&jumped_pcm[start], n);
		for (opm_notice const &note : t.notices())
			jumped_notices.push_back(note);
	}
	if (!pcm_equal(jumped_pcm, ref_pcm) || !notices_equal(jumped_notices, ref_notices))
	{
		std::printf("FAIL: seeked render differs\n");
		return 1;
	}
	std::printf("seek equivalence       : ok (%zu savepoints)\n", points.size());

	// ---- timer deadline positions are identical after a seek -------------
	opm_transport dl(INPUT_CLOCK, score);
	Frame tmp[1];
	dl.generate(tmp, 1);
	opm_transport_savepoint dl_sp = dl.save();
	if (dl_sp.timer_a_deadline != 65536 || dl_sp.timer_b_deadline != 65536)
	{
		std::printf("FAIL: unexpected initial deadlines\n");
		return 1;
	}
	opm_transport dl2(INPUT_CLOCK, score);
	dl2.seek(dl_sp);
	if (dl2.timer_deadline(0) != 65536 || dl2.timer_deadline(1) != 65536)
	{
		std::printf("FAIL: deadlines not restored\n");
		return 1;
	}
	std::printf("timer deadlines        : A=B=%llu, preserved across seek\n",
		(unsigned long long)65536);

	// ---- first notice after an arbitrary-tick seek -----------------------
	constexpr uint64_t target = 70000;
	opm_transport after(INPUT_CLOCK, score);
	after.seek(target);
	Frame buf[SAMPLE_COUNT];
	after.generate(buf, SAMPLE_COUNT);
	if (after.notices().empty() || after.notices().front().tick < target)
	{
		std::printf("FAIL: wrong first notice after seek\n");
		return 1;
	}
	opm_notice const &first = after.notices().front();
	opm_notice const *expected = nullptr;
	for (opm_notice const &note : ref_notices)
		if (note.tick >= target) { expected = &note; break; }
	if (expected == nullptr || first.tick != expected->tick ||
		first.kind != expected->kind || first.value != expected->value)
	{
		std::printf("FAIL: first notice mismatch\n");
		return 1;
	}
	std::printf("first notice after seek: tick=%llu %s value=%u\n",
		(unsigned long long)first.tick, kind_name(first.kind), first.value);

	// ---- collision tick: save/restore and chunking keep the event order ---
	auto order_at = [&](uint64_t tick) {
		opm_transport t(INPUT_CLOCK, score);
		Frame b[2048];
		t.generate(b, 2048);
		std::vector<opm_notice> out;
		for (opm_notice const &note : t.notices())
			if (note.tick == tick)
				out.push_back(note);
		return out;
	};
	std::vector<opm_notice> direct = order_at(65536);

	// via save/restore to the collision tick itself
	opm_transport restored(INPUT_CLOCK, score);
	restored.seek(65536);
	opm_transport_savepoint sp = restored.save();
	opm_transport replayed(INPUT_CLOCK, score);
	replayed.seek(sp);
	Frame rb[2048];
	replayed.generate(rb, 2048);
	std::vector<opm_notice> via_restore;
	for (opm_notice const &note : replayed.notices())
		if (note.tick == 65536)
			via_restore.push_back(note);
	if (!notices_equal(direct, via_restore))
	{
		std::printf("FAIL: save/restore reordered the collision tick\n");
		return 1;
	}
	std::printf("collision tick order   :");
	for (opm_notice const &note : direct)
		std::printf(" %s", kind_name(note.kind));
	std::printf("\n");

	std::printf("TRANSPORT_DEMO_OK\n");
	return 0;
}
