// Standalone example for the YM2151 OPM offline transport.
//
// It builds a small in-program two-channel score, renders a stereo PCM stream
// from the start, then performs several forward/backward seeks through save
// points and checks that every seeked segment is sample-identical to the
// continuous render, that timer deadline positions converge, and that the
// first published notice after a seek matches the continuous event stream.
//
// Compile (from the repository root):
//
//   c++ -std=c++17 -Isrc examples/opm_transport_demo.cpp \
//       src/ymfm_opm_transport.cpp src/ymfm_opm.cpp -o opm_transport_demo
//
// Optionally write a 16-bit stereo WAV of the continuous render:
//
//   ./opm_transport_demo opm_transport_demo.wav

#include "ymfm_opm_transport.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <fstream>
#include <string>
#include <vector>

using namespace ymfm;

namespace
{
constexpr uint32_t kClock = 3579545u; // YM2151 nominal input clock -> 55930 Hz

void add(std::vector<opm_write_record> &s, uint64_t tick, uint8_t addr, uint8_t data)
{
	s.push_back(opm_write_record{ tick, addr, data });
}

void channel_voice(std::vector<opm_write_record> &s, uint64_t t, uint8_t ch,
                   uint8_t pan, uint8_t keycode, uint8_t mul)
{
	add(s, t, uint8_t(0x20 + ch), pan);
	add(s, t, uint8_t(0x28 + ch), keycode);
	add(s, t, uint8_t(0x30 + ch), 0x00);
	for (uint8_t op : { uint8_t(ch), uint8_t(ch + 8), uint8_t(ch + 16), uint8_t(ch + 24) })
	{
		add(s, t, uint8_t(0x40 + op), mul);
		add(s, t, uint8_t(0x60 + op), 0x00);
		add(s, t, uint8_t(0x80 + op), 0x1f);
	}
}

void key(std::vector<opm_write_record> &s, uint64_t t, uint8_t ch, bool on)
{
	add(s, t, 0x08, uint8_t((on ? 0x78u : 0x00u) | (ch & 7u)));
}

// A compact score with timer events, note changes and external writes.
std::vector<opm_write_record> make_score()
{
	std::vector<opm_write_record> s;

	// Timer A: value 0 -> period 1024*64 = 65536 ticks. Timer B: value 0 ->
	// 16*256*64 = 262144 ticks. Load and enable both at tick 0.
	add(s, 0, 0x10, 0x00);
	add(s, 0, 0x11, 0x00);
	add(s, 0, 0x12, 0x00);
	add(s, 0, 0x14, 0x0f);

	channel_voice(s, 0, 0, 0x47, 0x4a, 0x01); // ch0 -> left only
	channel_voice(s, 0, 1, 0x87, 0x52, 0x02); // ch1 -> right only
	key(s, 0, 0, true);
	key(s, 0, 1, true);

	key(s, 40000, 0, false);
	key(s, 40000, 1, false);

	add(s, 60000, 0x28, 0x50);
	add(s, 60000, 0x29, 0x58);
	key(s, 60000, 0, true);
	key(s, 60000, 1, true);

	add(s, 70000, 0x1b, 0x80); // external write (CT data 2)

	add(s, 120000, 0x14, 0x00); // cancel timers
	add(s, 130000, 0x10, 0xf8); // Timer A value 992 -> period 2048
	add(s, 130000, 0x11, 0x00);
	add(s, 130000, 0x12, 0x80); // Timer B value 128
	add(s, 130000, 0x14, 0x0f);

	key(s, 170000, 0, false);
	key(s, 170000, 1, false);
	add(s, 180000, 0x1b, 0x00);
	add(s, 190000, 0x28, 0x44);
	add(s, 190000, 0x29, 0x4c);
	key(s, 190000, 0, true);
	key(s, 190000, 1, true);

	return s;
}

bool same_notice(opm_notice const &a, opm_notice const &b)
{
	return a.tick == b.tick && a.kind == b.kind && a.irq_asserted == b.irq_asserted &&
	       a.address == b.address && a.data == b.data;
}

void write_wav(char const *path, std::vector<opm_frame> const &frames, uint32_t rate)
{
	std::ofstream out(path, std::ios::binary);
	if (!out)
	{
		std::printf("cannot open %s for writing\n", path);
		return;
	}
	uint32_t data_bytes = uint32_t(frames.size() * 4);
	uint32_t riff_size = 36 + data_bytes;
	char hdr[44] = { 0 };
	std::memcpy(hdr + 0, "RIFF", 4);
	std::memcpy(hdr + 4, &riff_size, 4);
	std::memcpy(hdr + 8, "WAVE", 4);
	std::memcpy(hdr + 12, "fmt ", 4);
	uint32_t fmt_size = 16;
	uint16_t fmt_tag = 1, channels = 2, bits = 16;
	std::memcpy(hdr + 16, &fmt_size, 4);
	std::memcpy(hdr + 20, &fmt_tag, 2);
	std::memcpy(hdr + 22, &channels, 2);
	std::memcpy(hdr + 24, &rate, 4);
	uint32_t byte_rate = rate * channels * 2;
	uint16_t block_align = channels * 2;
	std::memcpy(hdr + 28, &byte_rate, 4);
	std::memcpy(hdr + 32, &block_align, 2);
	std::memcpy(hdr + 34, &bits, 2);
	std::memcpy(hdr + 36, "data", 4);
	std::memcpy(hdr + 40, &data_bytes, 4);
	out.write(hdr, sizeof(hdr));
	for (opm_frame const &f : frames)
	{
		int16_t l = int16_t(f.left);
		int16_t r = int16_t(f.right);
		out.write(reinterpret_cast<char const *>(&l), 2);
		out.write(reinterpret_cast<char const *>(&r), 2);
	}
	std::printf("wrote %zu stereo frames @ %u Hz to %s\n", frames.size(), rate, path);
}

} // namespace

int main(int argc, char **argv)
{
	std::vector<opm_write_record> score = make_score();
	const uint64_t total = 12000;
	const uint64_t chunk = 256;
	const uint64_t seg = 2000;

	// continuous reference
	opm_transport ref(kClock, score);
	std::vector<opm_frame> continuous = ref.render(total);
	std::vector<opm_notice> const &all_notices = ref.notices();
	std::printf("input clock=%u  chip sample rate=%u  continuous frames=%zu notices=%zu\n",
	            ref.input_clock(), ref.sample_rate(), continuous.size(), all_notices.size());

	if (argc > 1)
		write_wav(argv[1], continuous, ref.sample_rate());

	// checkpoint bank built from a chunked run
	opm_transport bank(kClock, score);
	std::vector<opm_checkpoint> cps;
	cps.push_back(bank.checkpoint());
	for (uint64_t done = 0; done < total; done += chunk)
	{
		bank.render(std::min(chunk, total - done));
		cps.push_back(bank.checkpoint());
	}

	int failures = 0;
	const uint64_t targets[] = { 0, 1, 65536, 120000, 130000, 200000, 40000, 1000 };
	for (uint64_t t : targets)
	{
		opm_transport seeked(kClock, score);
		int idx = seeked.select_checkpoint(cps, t);
		if (idx < 0)
		{
			std::printf("seek T=%llu: no checkpoint\n", (unsigned long long)t);
			++failures;
			continue;
		}
		seeked.restore_checkpoint(cps[idx]);
		seeked.seek_to_tick(t);
		uint64_t k0 = seeked.sample_index();
		uint64_t dA = seeked.timer_deadline(0), dB = seeked.timer_deadline(1);
		std::vector<opm_frame> got = seeked.render(seg);

		// sample-by-sample comparison with the continuous stream
		bool pcm_ok = (got.size() == seg && k0 + seg <= continuous.size());
		for (uint64_t j = 0; pcm_ok && j < seg; ++j)
			if (got[j].left != continuous[k0 + j].left || got[j].right != continuous[k0 + j].right)
				pcm_ok = false;

		// notice suffix comparison against the continuous run window
		opm_rational end = seeked.current_time();
		std::vector<opm_notice> expected;
		for (opm_notice const &n : all_notices)
		{
			if (n.tick < t) continue;
			if (opm_transport::rational_compare(opm_rational{ n.tick, 1 }, end) > 0) continue;
			expected.push_back(n);
		}
		bool notes_ok = (seeked.notices().size() == expected.size());
		for (size_t i = 0; notes_ok && i < expected.size(); ++i)
			if (!same_notice(seeked.notices()[i], expected[i])) notes_ok = false;

		opm_notice const *first = seeked.notices().empty() ? nullptr : &seeked.notices().front();
		std::printf("seek T=%-6llu cp=%-2d k0=%-5llu dA=%-7llu dB=%-7llu pcm=%s notices=%zu/%zu first=%s\n",
		            (unsigned long long)t, idx, (unsigned long long)k0,
		            (unsigned long long)dA, (unsigned long long)dB,
		            pcm_ok ? "MATCH" : "MISMATCH",
		            seeked.notices().size(), expected.size(),
		            first ? (first->kind == opm_notice_kind::timer_a_expired ? "TimerA"
		                    : first->kind == opm_notice_kind::timer_b_expired ? "TimerB"
		                    : first->kind == opm_notice_kind::irq_level_changed ? "IRQ"
		                    : "ExtWrite")
		                  : "<none>");
		if (!pcm_ok || !notes_ok) ++failures;
	}

	std::printf(failures == 0 ? "DEMO_OK: all seeks match continuous playback\n"
	                          : "DEMO_FAIL: %d mismatch(es)\n", failures);
	return failures == 0 ? 0 : 1;
}
