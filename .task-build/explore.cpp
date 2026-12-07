#include "ymfm_opm_transport.h"
#include <cstdio>
#include <cstdint>
#include <vector>
#include <string>

using namespace ymfm;

static const char *kindname(opm_notice_kind k) {
	switch (k) {
		case opm_notice_kind::timer_a_expired: return "TIMA";
		case opm_notice_kind::timer_b_expired: return "TIMB";
		case opm_notice_kind::irq_level_changed: return "IRQ ";
		case opm_notice_kind::external_write: return "EXTW";
	}
	return "????";
}

static void dump_notices(const std::vector<opm_notice>& ns) {
	for (auto const& n : ns) {
		printf("  tick=%8llu %s", (unsigned long long)n.tick, kindname(n.kind));
		if (n.kind == opm_notice_kind::irq_level_changed) printf(" level=%d", n.irq_asserted ? 1 : 0);
		if (n.kind == opm_notice_kind::external_write) printf(" addr=%u data=%u", n.address, n.data);
		printf("\n");
	}
}

static std::vector<opm_write_record> triple_score() {
	std::vector<opm_write_record> r;
	auto W = [&](uint64_t t, uint8_t a, uint8_t d){ r.push_back({t,a,d}); };
	// timers both period 1024 ticks from tick 0
	W(0, 0x10, 0xFC); // TA high 8: timer_a_value = (0xFC<<2)|0 = 1008 -> period (1024-1008)*64 = 1024
	W(0, 0x11, 0x00); // TA low 2
	W(0, 0x12, 0xFF); // TB = 255 -> 16*(256-255)*64 = 1024
	W(0, 0x14, 0x0F); // load+enable A/B
	// one external write at exactly tick 1024
	W(1024, 0x1B, 0x40); // CT bits = 1 -> external data 1
	return r;
}

int main() {
	const uint32_t C = 3579545;
	printf("reported sample rate = %u\n", opm_transport(C, {}).sample_rate());

	{
		printf("=== triple score long run (40 samples) ===\n");
		opm_transport t(C, triple_score());
		auto frames = t.render(40);
		printf("frames=%zu first=(%d,%d) last=(%d,%d)\n", frames.size(),
			frames[0].left, frames[0].right, frames.back().left, frames.back().right);
		printf("deadlines A=%llu active=%d  B=%llu active=%d  busy=%llu irq=%d\n",
			(unsigned long long)t.timer_deadline(0), (int)t.timer_active(0),
			(unsigned long long)t.timer_deadline(1), (int)t.timer_active(1),
			(unsigned long long)t.busy_deadline(), (int)t.irq_level());
		dump_notices(t.notices());
	}

	{
		printf("=== triple score chunk=1 with checkpoints ===\n");
		opm_transport t(C, triple_score());
		std::vector<opm_checkpoint> bank;
		bank.push_back(t.checkpoint());
		std::vector<opm_frame> all;
		for (int i = 0; i < 24; ++i) {
			auto f = t.render(1);
			all.insert(all.end(), f.begin(), f.end());
			bank.push_back(t.checkpoint());
		}
		printf("notices after 24 one-sample steps (count=%zu):\n", t.notices().size());
		dump_notices(t.notices());
		printf("all frames=%zu\n", all.size());
		for (size_t i = 0; i < bank.size(); ++i) {
			auto tm = t.checkpoint_time(bank[i]);
			printf("cp[%zu] wc=%llu si=%llu time=%llu/%llu dA=%llu dB=%llu\n", i,
				(unsigned long long)bank[i].write_cursor, (unsigned long long)bank[i].sample_index,
				(unsigned long long)tm.num, (unsigned long long)tm.den,
				(unsigned long long)bank[i].timer_deadline[0], (unsigned long long)bank[i].timer_deadline[1]);
		}
		int sel = t.select_checkpoint(bank, 1024);
		printf("select(1024) -> %d\n", sel);
		if (sel >= 0) {
			opm_transport s(C, triple_score());
			s.restore_checkpoint(bank[sel]);
			s.seek_to_tick(1024);
			printf("after seek: si=%llu wc=%llu dA=%llu dB=%llu irq=%d\n",
				(unsigned long long)s.sample_index(), (unsigned long long)s.write_cursor(),
				(unsigned long long)s.timer_deadline(0), (unsigned long long)s.timer_deadline(1),
				(int)s.irq_level());
			auto f = s.render(24);
			printf("seek render frames=%zu first=(%d,%d) match-long?\n", f.size(), f[0].left, f[0].right);
			dump_notices(s.notices());
		}
	}
	return 0;
}
