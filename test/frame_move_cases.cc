// Hand-written .debug_frame relocation cases.  Every CIE/FDE here is
// assembled byte by byte in the test and the expected rule rows are
// listed independently rather than derived from the parser.

#include "support/cases.h"
#include "dwarf/frame.hh"
#include "elf/elf++.hh"

#include <cstring>
#include <functional>
#include <initializer_list>
#include <map>
#include <vector>

using dwarf::format_error;
using dwarf::frame_fde;
using dwarf::frame_mapping;
using dwarf::frame_reg_rule;
using dwarf::frame_rule_row;
using dwarf::frame_section;
using dwarf::frame_table;
using dwarf::loader;
using dwarf::section_type;
using dwarf::taddr;
using std::map;
using std::string;
using std::vector;

namespace {

//////////////////////////////////////////////////////////////////
// Little-endian byte builder
//
struct bbuf
{
	vector<char> v;

	void u8(uint8_t x) { v.push_back((char)x); }
	void u16(uint16_t x)
	{
		u8(x & 0xff);
		u8((x >> 8) & 0xff);
	}
	void u32(uint32_t x)
	{
		for (int i = 0; i < 4; i++)
			u8((x >> (i * 8)) & 0xff);
	}
	void u64(uint64_t x)
	{
		for (int i = 0; i < 8; i++)
			u8((x >> (i * 8)) & 0xff);
	}
	void uleb(uint64_t x)
	{
		do {
			uint8_t b = x & 0x7f;
			x >>= 7;
			if (x)
				b |= 0x80;
			u8(b);
		} while (x);
	}
	void sleb(int64_t value)
	{
		int64_t x = value;
		for (;;) {
			uint8_t b = x & 0x7f;
			x >>= 7; // arithmetic shift on a signed value
			bool sign = b & 0x40;
			if ((x == 0 && !sign) || (x == -1 && sign)) {
				u8(b);
				return;
			}
			u8(b | 0x80);
		}
	}
	void prog(std::initializer_list<uint8_t> insn)
	{
		for (uint8_t b : insn)
			u8(b);
	}
	size_t size() const { return v.size(); }
};

void
patch_u32(bbuf &b, size_t pos, uint32_t value)
{
	for (int i = 0; i < 4; i++)
		b.v[pos + i] = (char)((value >> (i * 8)) & 0xff);
}

size_t
begin_record(bbuf &b)
{
	size_t pos = b.size();
	b.u32(0);
	return pos;
}

void
end_record(bbuf &b, size_t length_pos)
{
	patch_u32(b, length_pos, (uint32_t)(b.size() - length_pos - 4));
}

// DWARF32, little-endian, CIE version 3, empty augmentation.
size_t
emit_cie(bbuf &b, uint64_t code_align, int64_t data_align,
         uint8_t return_reg, const vector<uint8_t> &initial)
{
	size_t rec = begin_record(b);
	b.u32(0xffffffff);
	b.u8(3);
	b.u8(0);
	b.uleb(code_align);
	b.sleb(data_align);
	b.u8(return_reg);
	for (uint8_t insn : initial)
		b.u8(insn);
	end_record(b, rec);
	return rec;
}

void
emit_fde(bbuf &b, size_t cie_off, unsigned addr_size, taddr base,
         taddr range, const vector<uint8_t> &insns)
{
	size_t rec = begin_record(b);
	b.u32((uint32_t)cie_off);
	if (addr_size == 4) {
		b.u32((uint32_t)base);
		b.u32((uint32_t)range);
	} else {
		b.u64(base);
		b.u64(range);
	}
	for (uint8_t insn : insns)
		b.u8(insn);
	end_record(b, rec);
}

//////////////////////////////////////////////////////////////////
// DWARF loader backed by plain buffers, with the same minimal
// .debug_info/.debug_abbrev shim used by the baseline fixture.
//
struct mem_loader : public loader
{
	vector<char> info = {7, 0, 0, 0, 4, 0, 0, 0, 0, 0, 8};
	vector<char> abbrev = {0};
	vector<char> frame;

	const void *load(section_type s, size_t *n) override
	{
		if (s == section_type::info) {
			*n = info.size();
			return info.data();
		}
		if (s == section_type::abbrev) {
			*n = abbrev.size();
			return abbrev.data();
		}
		if (s == section_type::frame) {
			*n = frame.size();
			return frame.data();
		}
		*n = 0;
		return nullptr;
	}
};

frame_table
parse(const vector<char> &frame_bytes, unsigned addr_size)
{
	auto l = std::make_shared<mem_loader>();
	l->frame = frame_bytes;
	dwarf::dwarf file(l);
	return frame_table(file, addr_size);
}

frame_table
reparse(const frame_section &out, unsigned addr_size)
{
	vector<char> bytes((const char *)out.bytes(),
	                   (const char *)out.bytes() + out.size());
	return parse(bytes, addr_size);
}

//////////////////////////////////////////////////////////////////
// Independently written expected rule rows
//
frame_reg_rule
r_undefined()
{
	return frame_reg_rule(frame_reg_rule::type::undefined);
}
frame_reg_rule
r_same()
{
	return frame_reg_rule(frame_reg_rule::type::same_value);
}
frame_reg_rule
r_offset(int64_t off)
{
	return frame_reg_rule(frame_reg_rule::type::offset, off);
}
frame_reg_rule
r_val_offset(int64_t off)
{
	return frame_reg_rule(frame_reg_rule::type::val_offset, off);
}
frame_reg_rule
r_register(unsigned other)
{
	return frame_reg_rule(frame_reg_rule::type::register_, other);
}

struct expected_row
{
	taddr start;
	bool cfa_defined;
	unsigned cfa_register;
	int64_t cfa_offset;
	map<unsigned, frame_reg_rule> registers;
};

void
check_row(const frame_rule_row &row, const expected_row &want,
          const char *what)
{
	TASK_CHECK(row.start == want.start);
	TASK_CHECK(row.cfa_defined == want.cfa_defined);
	if (want.cfa_defined) {
		TASK_CHECK(row.cfa_register == want.cfa_register);
		TASK_CHECK(row.cfa_offset == want.cfa_offset);
	}
	for (auto &kv : want.registers)
		TASK_CHECK(row.rule_for(kv.first) == kv.second);
	// Registers absent from the expected table must be undefined.
	for (auto &kv : row.registers) {
		auto it = want.registers.find(kv.first);
		if (it == want.registers.end())
			TASK_CHECK(kv.second == r_undefined());
		(void)what;
	}
}

// Verify the rules at every boundary (and the byte just before each
// boundary) of a mapped fragment match between source and output.
void
check_correspondence(const frame_table &src, const frame_table &out,
                     const frame_mapping &m)
{
	const frame_fde *owner = nullptr;
	for (auto &fde : src.fdes()) {
		if (fde.initial_location <= m.old_start &&
		    m.old_start + m.length <=
		        fde.initial_location + fde.address_range)
			owner = &fde;
	}
	TASK_CHECK(owner != nullptr);

	vector<taddr> probes;
	probes.push_back(m.old_start);
	probes.push_back(m.old_start + m.length - 1);
	for (auto &row : owner->rows) {
		if (row.start > m.old_start &&
		    row.start < m.old_start + m.length) {
			probes.push_back(row.start);
			if (row.start - 1 >= m.old_start)
				probes.push_back(row.start - 1);
		}
	}

	for (taddr old_pc : probes) {
		taddr new_pc = m.new_start + (old_pc - m.old_start);
		const frame_rule_row *a = src.row_for(old_pc);
		const frame_rule_row *b = out.row_for(new_pc);
		TASK_CHECK(a != nullptr);
		TASK_CHECK(b != nullptr);
		TASK_CHECK(a->same_rules(*b));
	}

	// The output covers exactly the moved bytes, no more.
	TASK_CHECK(out.row_for(m.new_start - 1) == nullptr);
	TASK_CHECK(out.row_for(m.new_start + m.length) == nullptr);
	TASK_CHECK(out.row_for(m.new_start) != nullptr);
	TASK_CHECK(out.row_for(m.new_start + m.length - 1) != nullptr);
}

bool
throws_format_error(const std::function<void()> &fn, bool need_offset)
{
	try {
		fn();
	} catch (const format_error &e) {
		if (!need_offset)
			return true;
		return string(e.what()).find("section offset 0x") != string::npos;
	} catch (...) {
		return false;
	}
	return false;
}

//////////////////////////////////////////////////////////////////
// Source table used by the basic cases
//
struct basic_fixture
{
	bbuf bytes;
	static const taddr base = 0x1000;
	static const taddr range = 0x40;

	basic_fixture()
	{
		// CIE: code alignment 1, data alignment -8, return reg 8.
		vector<uint8_t> cie_prog = {
			0x0c, 0x07, 0x08,       // def_cfa r7, 8
			0x07, 0x05,            // undefined r5
			0x08, 0x06,            // same_value r6
			0x05, 0x10, 0x01,      // offset r16, factor 1 -> -8
			0x15, 0x11, 0x7e,      // val_offset_sf r17, factor -2 -> +16
			0x09, 0x03, 0x02       // register r3 holds r2
		};
		size_t cie = emit_cie(bytes, 1, -8, 8, cie_prog);

		vector<uint8_t> fde_prog = {
			0x44,                  // advance_loc 4
			0x0e, 0x10,            // def_cfa_offset 16
			0x05, 0x10, 0x02,      // offset r16, factor 2 -> -16
			0x02, 0x04,            // advance_loc1 4 (loc 8)
			0x0a,                  // remember_state
			0x0c, 0x07, 0x18,      // def_cfa r7, 24
			0x07, 0x06,            // undefined r6
			0x44,                  // advance 4 (loc 12)
			0x0b,                  // restore_state
			0x44,                  // advance 4 (loc 16)
			0x06, 0x10,            // restore_extended r16
			0x15, 0x12, 0x7f,      // val_offset_sf r18, factor -1 -> +8
			0x0d, 0x09             // def_cfa_register r9
		};
		emit_fde(bytes, cie, 4, base, range, fde_prog);
	}
};

//////////////////////////////////////////////////////////////////
// Cases
//
void
case_parse_rule_rows()
{
	basic_fixture fx;
	frame_table ft = parse(fx.bytes.v, 4);

	TASK_CHECK(ft.address_size() == 4);
	TASK_CHECK(ft.fdes().size() == 1);
	const frame_fde &fde = ft.fdes().front();
	TASK_CHECK(fde.initial_location == basic_fixture::base);
	TASK_CHECK(fde.address_range == basic_fixture::range);
	TASK_CHECK(fde.rows.size() == 5);

	map<unsigned, frame_reg_rule> initial = {
		{5, r_undefined()}, {6, r_same()},
		{16, r_offset(-8)}, {17, r_val_offset(16)},
		{3, r_register(2)}
	};
	map<unsigned, frame_reg_rule> at4 = initial;
	at4[16] = r_offset(-16);
	map<unsigned, frame_reg_rule> at8 = at4;
	at8[6] = r_undefined();
	map<unsigned, frame_reg_rule> at12 = at4;
	map<unsigned, frame_reg_rule> at16 = initial;
	at16[18] = r_val_offset(8);

	expected_row rows[] = {
		{0x1000, true, 7, 8, initial},
		{0x1004, true, 7, 16, at4},
		{0x1008, true, 7, 24, at8},
		{0x100c, true, 7, 16, at12},
		{0x1010, true, 9, 16, at16},
	};
	for (size_t i = 0; i < 5; i++)
		check_row(fde.rows[i], rows[i], "basic row");
	TASK_CHECK(fde.rows.back().end == 0x1040);

	// Default rule for an untouched register is undefined.
	TASK_CHECK(ft.row_for(0x1000)->rule_for(31) == r_undefined());
}

void
case_mid_cut_inherits_state()
{
	basic_fixture fx;
	frame_table ft = parse(fx.bytes.v, 4);

	// Cut at 0x1004: the prologue has already changed the CFA and
	// r16, so the fragment must start with those rules in effect.
	frame_mapping m(0x1004, 0x8003, 12);
	frame_section out = ft.relocate({m});
	frame_table rt = reparse(out, 4);

	TASK_CHECK(rt.fdes().size() == 1);
	TASK_CHECK(rt.fdes().front().initial_location == 0x8003);
	TASK_CHECK(rt.fdes().front().address_range == 12);

	const frame_rule_row *first = rt.row_for(0x8003);
	TASK_CHECK(first != nullptr);
	TASK_CHECK(first->cfa_defined && first->cfa_register == 7 &&
	           first->cfa_offset == 16);
	TASK_CHECK(first->rule_for(16) == r_offset(-16));
	TASK_CHECK(first->rule_for(6) == r_same());
	TASK_CHECK(first->rule_for(17) == r_val_offset(16));

	check_correspondence(ft, rt, m);
}

void
case_nested_remember_and_restore()
{
	bbuf b;
	vector<uint8_t> cie_prog = {
		0x0c, 0x07, 0x08,       // def_cfa r7, 8
		0x05, 0x10, 0x01        // offset r16, factor 1 -> -8
	};
	size_t cie = emit_cie(b, 1, -8, 8, cie_prog);
	vector<uint8_t> fde_prog = {
		0x0a,                  // remember (outer)
		0x44,                  // advance 4
		0x0e, 0x10,            // def_cfa_offset 16
		0x05, 0x10, 0x02,      // offset r16 -> -16
		0x44,                  // advance 4 (loc 8)
		0x0a,                  // remember (inner, nested)
		0x0c, 0x07, 0x20,      // def_cfa r7, 32
		0x08, 0x05,            // same_value r5
		0x44,                  // advance 4 (loc 12)
		0x0b,                  // restore_state -> loc 4 state
		0x44,                  // advance 4 (loc 16)
		0x0b,                  // restore_state -> initial state
		0x44,                  // advance 4 (loc 20)
		0x02, 0x08             // advance_loc1 8 (loc 28)
	};
	emit_fde(b, cie, 4, 0x2000, 0x20, fde_prog);
	frame_table ft = parse(b.v, 4);

	// Fragment starts while the source still has two remembered
	// states on its stack.  The output must not share that stack, yet
	// every later restore must still produce the right rules.
	frame_mapping m(0x2006, 0x3001, 16);
	frame_table rt = reparse(ft.relocate({m}), 4);

	TASK_CHECK(rt.row_for(0x3001)->cfa_offset == 16);
	TASK_CHECK(rt.row_for(0x3001)->rule_for(16) == r_offset(-16));
	TASK_CHECK(rt.row_for(0x3003)->cfa_offset == 32);
	TASK_CHECK(rt.row_for(0x3003)->rule_for(5) == r_same());
	TASK_CHECK(rt.row_for(0x3007)->cfa_offset == 16);
	TASK_CHECK(rt.row_for(0x3007)->rule_for(5) == r_undefined());
	TASK_CHECK(rt.row_for(0x300b)->cfa_offset == 8);
	TASK_CHECK(rt.row_for(0x300b)->rule_for(16) == r_offset(-8));

	check_correspondence(ft, rt, m);
}

void
case_restore_returns_to_cie_rules()
{
	basic_fixture fx;
	frame_table ft = parse(fx.bytes.v, 4);

	// This fragment begins exactly where restore_extended r16 takes
	// effect.  r16 must return to the CIE initial rule (-8), not to
	// whatever rule was in force at the fragment start instruction.
	frame_mapping m(0x1010, 0x9007, 16);
	frame_table rt = reparse(ft.relocate({m}), 4);

	const frame_rule_row *first = rt.row_for(0x9007);
	TASK_CHECK(first != nullptr);
	TASK_CHECK(first->rule_for(16) == r_offset(-8));
	TASK_CHECK(first->rule_for(18) == r_val_offset(8));
	TASK_CHECK(first->cfa_register == 9);
	TASK_CHECK(first->cfa_offset == 16);

	check_correspondence(ft, rt, m);
}

void
case_reordered_fragments()
{
	basic_fixture fx;
	frame_table ft = parse(fx.bytes.v, 4);

	frame_mapping m1(0x1004, 0x8003, 12);
	frame_mapping m2(0x1010, 0x9007, 16);
	frame_mapping m3(0x1020, 0x5005, 32);

	// Hand the mappings over in shuffled order; destination order
	// differs from source order and destinations are unaligned.
	frame_table rt = reparse(ft.relocate({m3, m1, m2}), 4);
	TASK_CHECK(rt.fdes().size() == 3);

	TASK_CHECK(rt.fdes()[0].initial_location == 0x5005);
	TASK_CHECK(rt.fdes()[1].initial_location == 0x8003);
	TASK_CHECK(rt.fdes()[2].initial_location == 0x9007);
	for (auto m : {m1, m2, m3})
		check_correspondence(ft, rt, m);

	// Unmapped middle of the original FDE is absent from the output.
	TASK_CHECK(rt.row_for(0x1000) == nullptr);
	TASK_CHECK(rt.row_for(0x8003 + 12) == nullptr);
}

void
case_code_align_four_unaligned_cut()
{
	bbuf b;
	vector<uint8_t> cie_prog = {
		0x0c, 0x07, 0x10        // def_cfa r7, 16
	};
	size_t cie = emit_cie(b, 4, -4, 8, cie_prog);
	vector<uint8_t> fde_prog = {
		0x41,                  // advance factor 1 -> 4 bytes
		0x0e, 0x10,            // def_cfa_offset 16
		0x02, 0x01,            // advance_loc1 factor 1 (loc 8)
		0x05, 0x10, 0x02,      // offset r16, factor 2 -> -8
		0x41,                  // loc 12
		0x41,                  // loc 16
		0x41,                  // loc 20
		0x04, 0x02, 0x00, 0x00, 0x00 // advance_loc4 factor 2 (loc 28)
	};
	emit_fde(b, cie, 4, 0x3000, 0x20, fde_prog);
	frame_table ft = parse(b.v, 4);

	// Neither cut address is a multiple of the source code alignment.
	frame_mapping m(0x3006, 0x4003, 10);
	frame_table rt = reparse(ft.relocate({m}), 4);

	TASK_CHECK(rt.row_for(0x4003)->cfa_offset == 16);
	TASK_CHECK(rt.row_for(0x4003)->rule_for(16) == r_undefined());
	TASK_CHECK(rt.row_for(0x4005)->rule_for(16) == r_offset(-8));
	TASK_CHECK(rt.row_for(0x400d) == nullptr);

	check_correspondence(ft, rt, m);
}

void
case_address_size_eight()
{
	bbuf b;
	vector<uint8_t> cie_prog = {
		0x0c, 0x07, 0x08,
		0x05, 0x10, 0x01        // r16 at CFA-8
	};
	size_t cie = emit_cie(b, 1, -8, 16, cie_prog);
	vector<uint8_t> fde_prog = {
		0x44,                  // advance 4
		0x0e, 0x20,            // def_cfa_offset 32
		0x02, 0x14             // advance 20 (loc 24)
	};
	emit_fde(b, cie, 8, 0x100000000ULL, 0x30, fde_prog);
	frame_table ft = parse(b.v, 8);

	TASK_CHECK(ft.fdes().front().initial_location == 0x100000000ULL);
	TASK_CHECK(ft.row_for(0x100000004ULL)->cfa_offset == 32);

	frame_mapping m(0x100000002ULL, 0x200000005ULL, 0x20);
	frame_section out = ft.relocate({m});
	frame_table rt = reparse(out, 8);

	TASK_CHECK(rt.fdes().size() == 1);
	TASK_CHECK(rt.fdes().front().initial_location == 0x200000005ULL);
	TASK_CHECK(rt.fdes().front().address_range == 0x20);
	TASK_CHECK(rt.row_for(0x200000007ULL)->cfa_offset == 32);
	TASK_CHECK(rt.row_for(0x200000007ULL)->rule_for(16) == r_offset(-8));
	TASK_CHECK(rt.row_for(0x200000025ULL) == nullptr);

	check_correspondence(ft, rt, m);
}

void
case_remaining_opcodes()
{
	bbuf b;
	// CIE with code alignment 2, data alignment -4.  Exercises nop,
	// the primary def_cfa opcode and offset_extended_sf.
	vector<uint8_t> cie_prog = {
		0x00,                  // nop
		0xc7, 0x07, 0x10,      // primary def_cfa r7, 16
		0x11, 0x0f, 0x02       // offset_extended_sf r15, factor 2 -> -8
	};
	size_t cie = emit_cie(b, 2, -4, 16, cie_prog);
	vector<uint8_t> fde_prog = {
		0x03, 0x01, 0x00,      // advance_loc2 factor 1 (loc 2)
		0x12, 0x07, 0x7e,      // def_cfa_sf r7, factor -2 -> offset 8
		0x14, 0x0e, 0x01,      // val_offset r14, factor 1 -> -4
		0x05, 0x0f, 0x04,      // offset_extended r15, factor 4 -> -16
		0x41,                  // primary advance factor 1 (loc 4)
		0x13, 0x7c,            // def_cfa_offset_sf factor -4 -> 16
		0x01, 0x08, 0x40, 0x00, 0x00, // set_loc 0x4008 (loc 8)
		0x8f,                  // primary restore r15 -> CIE rule (-8)
		0x04, 0x02, 0x00, 0x00, 0x00, // advance_loc4 factor 2 (loc 12)
		0x11, 0x0e, 0x03,      // offset_extended_sf r14, factor 3 -> -12
		0x42,                  // primary advance factor 2 (loc 16)
		0x00                   // nop
	};
	emit_fde(b, cie, 4, 0x4000, 0x20, fde_prog);
	frame_table ft = parse(b.v, 4);

	const frame_fde &fde = ft.fdes().front();
	TASK_CHECK(fde.rows.size() == 6);
	map<unsigned, frame_reg_rule> r0 = {{15, r_offset(-8)}};
	map<unsigned, frame_reg_rule> r1 = {
		{15, r_offset(-16)}, {14, r_val_offset(-4)}};
	map<unsigned, frame_reg_rule> r3 = {
		{15, r_offset(-8)}, {14, r_val_offset(-4)}};
	map<unsigned, frame_reg_rule> r4 = {
		{15, r_offset(-8)}, {14, r_offset(-12)}};
	expected_row rows[] = {
		{0x4000, true, 7, 16, r0},
		{0x4002, true, 7, 8, r1},
		{0x4004, true, 7, 16, r1},
		{0x4008, true, 7, 16, r3},
		{0x400c, true, 7, 16, r4},
		{0x4010, true, 7, 16, r4},
	};
	for (size_t i = 0; i < 6; i++)
		check_row(fde.rows[i], rows[i], "opcode coverage row");
	TASK_CHECK(fde.rows.back().end == 0x4020);

	// Unaligned cut in the middle of a row, with the cut not a
	// multiple of the source code alignment (2).
	frame_mapping m(0x4003, 0x7001, 0x10);
	frame_table rt = reparse(ft.relocate({m}), 4);
	TASK_CHECK(rt.row_for(0x7001)->cfa_offset == 8);
	TASK_CHECK(rt.row_for(0x7001)->rule_for(15) == r_offset(-16));
	TASK_CHECK(rt.row_for(0x7006)->rule_for(15) == r_offset(-8));
	TASK_CHECK(rt.row_for(0x700a)->rule_for(14) == r_offset(-12));
	check_correspondence(ft, rt, m);
}

void
case_two_ci_each_with_fragment()
{
	bbuf b;

	// CIE A: data alignment -8, r16 initially at CFA-8.
	vector<uint8_t> cie_a_prog = {
		0x0c, 0x07, 0x08,
		0x05, 0x10, 0x01
	};
	size_t cie_a = emit_cie(b, 1, -8, 8, cie_a_prog);
	// CIE B: data alignment -4, different return register, r16
	// initially at CFA-16.
	vector<uint8_t> cie_b_prog = {
		0x0c, 0x07, 0x20,
		0x05, 0x10, 0x04
	};
	size_t cie_b = emit_cie(b, 1, -4, 16, cie_b_prog);

	vector<uint8_t> empty;
	emit_fde(b, cie_a, 4, 0x5000, 0x20, empty);
	vector<uint8_t> fde_b_prog = {
		0x44,                  // advance 4
		0x0e, 0x28             // def_cfa_offset 40
	};
	emit_fde(b, cie_b, 4, 0x6000, 0x20, fde_b_prog);

	frame_table ft = parse(b.v, 4);
	TASK_CHECK(ft.fdes().size() == 2);

	frame_mapping ma(0x5004, 0x7100, 8);
	frame_mapping mb(0x6002, 0x7200, 8);
	frame_table rt = reparse(ft.relocate({ma, mb}), 4);

	TASK_CHECK(rt.fdes().size() == 2);
	TASK_CHECK(rt.fdes()[0].initial_location == 0x7100);
	TASK_CHECK(rt.fdes()[1].initial_location == 0x7200);

	// Each fragment keeps its own CIE's initial rules.
	const frame_rule_row *a = rt.row_for(0x7100);
	const frame_rule_row *brow = rt.row_for(0x7200);
	TASK_CHECK(a != nullptr && brow != nullptr);
	TASK_CHECK(a->rule_for(16) == r_offset(-8));
	TASK_CHECK(a->cfa_offset == 8);
	TASK_CHECK(brow->rule_for(16) == r_offset(-16));
	TASK_CHECK(brow->cfa_offset == 32); // cut inside row [0x6000,0x6004)
	TASK_CHECK(rt.row_for(0x7202)->cfa_offset == 40);

	check_correspondence(ft, rt, ma);
	check_correspondence(ft, rt, mb);
}

void
case_cie_rule_overridden_in_fragment()
{
	bbuf b;
	// The CIE gives r6 a same_value rule and r16 an offset rule.
	vector<uint8_t> cie_prog = {
		0x0c, 0x07, 0x08,
		0x08, 0x06,            // same_value r6
		0x05, 0x10, 0x01       // offset r16 -> -8
	};
	size_t cie = emit_cie(b, 1, -8, 8, cie_prog);
	vector<uint8_t> fde_prog = {
		0x44,                  // advance 4
		0x07, 0x06,            // undefined r6, overriding the CIE rule
		0x07, 0x10             // undefined r16, overriding the CIE rule
	};
	emit_fde(b, cie, 4, 0xa000, 0x10, fde_prog);
	frame_table ft = parse(b.v, 4);

	// Cut inside the row where both registers were explicitly made
	// undefined.  The output FDE starts from the output CIE's state
	// (which still carries the original rules), so it must emit
	// explicit undefined rules to override them.
	frame_mapping m(0xa006, 0xb001, 8);
	frame_table rt = reparse(ft.relocate({m}), 4);

	const frame_rule_row *first = rt.row_for(0xb001);
	TASK_CHECK(first != nullptr);
	TASK_CHECK(first->rule_for(6) == r_undefined());
	TASK_CHECK(first->rule_for(16) == r_undefined());
	// An untouched register stays undefined by default.
	TASK_CHECK(first->rule_for(7) == r_undefined());

	check_correspondence(ft, rt, m);
}

void
case_malformed_inputs_rejected()
{
	// Truncated record: claims 0x20 bytes but the section ends.
	{
		bbuf b;
		b.u32(0x20);
		b.u32(0xffffffff);
		b.u8(3);
		TASK_CHECK(throws_format_error([&] { parse(b.v, 4); }, true));
	}
	// FDE with a CIE reference that does not point at a CIE.
	{
		bbuf b;
		vector<uint8_t> empty;
		size_t cie = emit_cie(b, 1, -8, 8, empty);
		emit_fde(b, cie + 0x100, 4, 0x1000, 0x10, empty);
		TASK_CHECK(throws_format_error([&] { parse(b.v, 4); }, true));
	}
	// FDE whose CIE reference points at another FDE.
	{
		bbuf b;
		vector<uint8_t> empty;
		size_t cie = emit_cie(b, 1, -8, 8, empty);
		size_t fde_pos = b.size();
		emit_fde(b, cie, 4, 0x1000, 0x10, empty);
		emit_fde(b, fde_pos, 4, 0x2000, 0x10, empty);
		TASK_CHECK(throws_format_error([&] { parse(b.v, 4); }, true));
	}
	// Location advancing past the FDE range.
	{
		bbuf b;
		vector<uint8_t> empty;
		size_t cie = emit_cie(b, 1, -8, 8, empty);
		vector<uint8_t> prog = {0x44}; // advance 4, range is only 2
		emit_fde(b, cie, 4, 0x1000, 2, prog);
		TASK_CHECK(throws_format_error([&] { parse(b.v, 4); }, true));
	}
	// set_loc outside the FDE.
	{
		bbuf b;
		vector<uint8_t> empty;
		size_t cie = emit_cie(b, 1, -8, 8, empty);
		vector<uint8_t> prog = {0x01, 0x10, 0x20, 0x00, 0x00};
		emit_fde(b, cie, 4, 0x1000, 0x10, prog);
		TASK_CHECK(throws_format_error([&] { parse(b.v, 4); }, true));
	}
	// set_loc moving backwards.
	{
		bbuf b;
		vector<uint8_t> empty;
		size_t cie = emit_cie(b, 1, -8, 8, empty);
		vector<uint8_t> prog = {
			0x44,
			0x01, 0x00, 0x10, 0x00, 0x00
		};
		emit_fde(b, cie, 4, 0x1000, 0x10, prog);
		TASK_CHECK(throws_format_error([&] { parse(b.v, 4); }, true));
	}
	// State stack underflow.
	{
		bbuf b;
		vector<uint8_t> empty;
		size_t cie = emit_cie(b, 1, -8, 8, empty);
		vector<uint8_t> prog = {0x0b};
		emit_fde(b, cie, 4, 0x1000, 0x10, prog);
		TASK_CHECK(throws_format_error([&] { parse(b.v, 4); }, true));
	}
	// Address arithmetic wrapping the 32-bit address width.
	{
		bbuf b;
		vector<uint8_t> empty;
		size_t cie = emit_cie(b, 1, -8, 8, empty);
		emit_fde(b, cie, 4, 0xfffffff0ULL, 0x20, empty);
		TASK_CHECK(throws_format_error([&] { parse(b.v, 4); }, true));
	}
	// Unsupported CIE version.
	{
		bbuf b;
		size_t rec = begin_record(b);
		b.u32(0xffffffff);
		b.u8(1);
		b.u8(0);
		end_record(b, rec);
		TASK_CHECK(throws_format_error([&] { parse(b.v, 4); }, true));
	}
	// Non-empty augmentation string.
	{
		bbuf b;
		size_t rec = begin_record(b);
		b.u32(0xffffffff);
		b.u8(3);
		b.u8('z');
		b.u8(0);
		end_record(b, rec);
		TASK_CHECK(throws_format_error([&] { parse(b.v, 4); }, true));
	}
	// DWARF64 initial length marker.
	{
		bbuf b;
		b.u32(0xffffffff);
		b.u64(0);
		TASK_CHECK(throws_format_error([&] { parse(b.v, 4); }, true));
	}
	// Expression rule (explicitly unsupported).
	{
		bbuf b;
		vector<uint8_t> cie_prog = {0x10, 0x05, 0x00};
		emit_cie(b, 1, -8, 8, cie_prog);
		TASK_CHECK(throws_format_error([&] { parse(b.v, 4); }, true));
	}
	// Bad address width.
	{
		basic_fixture fx;
		auto l = std::make_shared<mem_loader>();
		l->frame = fx.bytes.v;
		dwarf::dwarf file(l);
		TASK_CHECK(throws_format_error([&] { frame_table ft(file, 2); },
		                              false));
	}
	// Record too small to hold its CIE pointer.
	{
		bbuf b;
		b.u32(2);
		b.u8(0xff);
		b.u8(0xff);
		TASK_CHECK(throws_format_error([&] { parse(b.v, 4); }, true));
	}
	// Instruction truncated in the middle of its operands.
	{
		bbuf b;
		size_t rec = begin_record(b);
		b.u32(0xffffffff);
		b.u8(3);
		b.u8(0);
		b.uleb(1);
		b.sleb(-8);
		b.u8(8);
		b.u8(0x0c);      // def_cfa needs two ULEBs, none follow
		end_record(b, rec);
		TASK_CHECK(throws_format_error([&] { parse(b.v, 4); }, true));
	}
	// set_loc targeting the first byte past the FDE range.
	{
		bbuf b;
		vector<uint8_t> empty;
		size_t cie = emit_cie(b, 1, -8, 8, empty);
		vector<uint8_t> prog = {0x01, 0x10, 0x10, 0x00, 0x00};
		emit_fde(b, cie, 4, 0x1000, 0x10, prog);
		TASK_CHECK(throws_format_error([&] { parse(b.v, 4); }, true));
	}
	// Advance landing exactly on the FDE end leaves no final row.
	{
		bbuf b;
		vector<uint8_t> empty;
		size_t cie = emit_cie(b, 1, -8, 8, empty);
		vector<uint8_t> prog = {0x44}; // advance 4 with a range of 4
		emit_fde(b, cie, 4, 0x1000, 4, prog);
		TASK_CHECK(throws_format_error([&] { parse(b.v, 4); }, true));
	}
	// def_cfa_register before any CFA was established.
	{
		bbuf b;
		vector<uint8_t> empty;
		size_t cie = emit_cie(b, 1, -8, 8, empty);
		vector<uint8_t> prog = {0x0d, 0x09};
		emit_fde(b, cie, 4, 0x1000, 0x10, prog);
		TASK_CHECK(throws_format_error([&] { parse(b.v, 4); }, true));
	}
	// Zero code alignment factor.
	{
		bbuf b;
		vector<uint8_t> empty;
		emit_cie(b, 0, -8, 8, empty);
		TASK_CHECK(throws_format_error([&] { parse(b.v, 4); }, true));
	}
	// Zero data alignment factor.
	{
		bbuf b;
		vector<uint8_t> empty;
		emit_cie(b, 1, 0, 8, empty);
		TASK_CHECK(throws_format_error([&] { parse(b.v, 4); }, true));
	}
	// Stray bytes after a complete record cannot start another one.
	{
		bbuf b;
		vector<uint8_t> empty;
		emit_cie(b, 1, -8, 8, empty);
		b.u8(0x42);
		TASK_CHECK(throws_format_error([&] { parse(b.v, 4); }, true));
	}
}

void
case_invalid_mappings_rejected()
{
	basic_fixture fx;
	frame_table ft = parse(fx.bytes.v, 4);

	TASK_CHECK(throws_format_error([&] {
		ft.relocate({frame_mapping(0x1000, 0x8000, 0)});
	}, false));
	TASK_CHECK(throws_format_error([&] {
		// Extends past the source FDE end (0x1040).
		ft.relocate({frame_mapping(0x1030, 0x8000, 0x20)});
	}, false));
	TASK_CHECK(throws_format_error([&] {
		// No FDE covers this address at all.
		ft.relocate({frame_mapping(0x9000, 0x8000, 4)});
	}, false));
	TASK_CHECK(throws_format_error([&] {
		ft.relocate({
			frame_mapping(0x1000, 0x8000, 0x10),
			frame_mapping(0x1008, 0x9000, 0x10)});
	}, false)); // overlapping sources
	TASK_CHECK(throws_format_error([&] {
		ft.relocate({
			frame_mapping(0x1000, 0x8000, 0x10),
			frame_mapping(0x1020, 0x8008, 0x10)});
	}, false)); // overlapping destinations
	TASK_CHECK(throws_format_error([&] {
		ft.relocate({frame_mapping(0x1000, 0xfffffff0ULL, 0x40)});
	}, false)); // destination wraps the address width
}

void
case_source_bytes_untouched()
{
	basic_fixture fx;
	vector<char> before = fx.bytes.v;
	frame_table ft = parse(fx.bytes.v, 4);
	(void)ft.relocate({frame_mapping(0x1004, 0x8003, 12)});
	TASK_CHECK(fx.bytes.v == before);
}

//////////////////////////////////////////////////////////////////
// Minimal in-memory ELF64 object exercising the ELF loader path
//
struct mem_elf_loader : public ::elf::loader
{
	vector<char> image;

	const void *load(off_t offset, size_t size) override
	{
		if (offset < 0 || (size_t)offset + size > image.size())
			throw std::range_error("ELF read past end of image");
		return image.data() + offset;
	}
};

void
put16(vector<char> &v, uint16_t x)
{
	v.push_back((char)(x & 0xff));
	v.push_back((char)((x >> 8) & 0xff));
}
void
put32(vector<char> &v, uint32_t x)
{
	for (int i = 0; i < 4; i++)
		v.push_back((char)((x >> (i * 8)) & 0xff));
}
void
put64(vector<char> &v, uint64_t x)
{
	for (int i = 0; i < 8; i++)
		v.push_back((char)((x >> (i * 8)) & 0xff));
}

size_t
append_string_table(vector<char> &shstr, const char *s)
{
	size_t off = shstr.size();
	do {
		shstr.push_back(*s);
	} while (*s++);
	return off;
}

void
write_shdr(vector<char> &v, uint32_t name, uint32_t type, uint64_t flags,
           uint64_t addr, uint64_t offset, uint64_t size, uint32_t link,
           uint32_t info, uint64_t addralign, uint64_t entsize)
{
	put32(v, name);
	put32(v, type);
	put64(v, flags);
	put64(v, addr);
	put64(v, offset);
	put64(v, size);
	put32(v, link);
	put32(v, info);
	put64(v, addralign);
	put64(v, entsize);
}

void
case_elf_loader_roundtrip()
{
	basic_fixture fx;

	// Section name string table.
	vector<char> shstr(1, '\0');
	uint32_t n_shstr = (uint32_t)append_string_table(shstr, ".shstrtab");
	uint32_t n_info = (uint32_t)append_string_table(shstr, ".debug_info");
	uint32_t n_abbrev = (uint32_t)append_string_table(shstr, ".debug_abbrev");
	uint32_t n_frame = (uint32_t)append_string_table(shstr, ".debug_frame");

	vector<char> info = {7, 0, 0, 0, 4, 0, 0, 0, 0, 0, 8};
	vector<char> abbrev = {0};

	const uint64_t data_base = 0x100;
	uint64_t shstr_off = data_base;
	uint64_t info_off = shstr_off + shstr.size();
	uint64_t abbrev_off = info_off + info.size();
	uint64_t frame_off = abbrev_off + abbrev.size();
	uint64_t frame_end = frame_off + fx.bytes.v.size();
	uint64_t shoff = (frame_end + 7) & ~uint64_t(7);

	mem_elf_loader ml;
	ml.image.resize((size_t)(shoff + 5 * 64));
	auto copy_at = [&](uint64_t off, const vector<char> &src) {
		memcpy(ml.image.data() + off, src.data(), src.size());
	};
	copy_at(shstr_off, shstr);
	copy_at(info_off, info);
	copy_at(abbrev_off, abbrev);
	copy_at(frame_off, fx.bytes.v);

	// ELF64 header, little-endian, no program headers.
	vector<char> eh;
	eh.insert(eh.end(), {0x7f, 'E', 'L', 'F', 2, 1, 1, 0});
	eh.resize(16, 0);
	put16(eh, 1);              // ET_REL
	put16(eh, 0x3e);           // EM_X86_64
	put32(eh, 1);              // version
	put64(eh, 0);              // entry
	put64(eh, 0);              // phoff
	put64(eh, shoff);
	put32(eh, 0);              // flags
	put16(eh, 64);             // ehsize
	put16(eh, 0);              // phentsize
	put16(eh, 0);              // phnum
	put16(eh, 64);             // shentsize
	put16(eh, 5);              // shnum
	put16(eh, 1);              // shstrndx
	memcpy(ml.image.data(), eh.data(), eh.size());

	auto sh = ml.image.data() + shoff;
	// Section 0 is the null header (image was zero-initialized).
	vector<char> headers;
	write_shdr(headers, n_shstr, 3 /*SHT_STRTAB*/, 0, 0, shstr_off,
	           shstr.size(), 0, 0, 1, 0);
	write_shdr(headers, n_info, 1 /*SHT_PROGBITS*/, 0, 0, info_off,
	           info.size(), 0, 0, 1, 0);
	write_shdr(headers, n_abbrev, 1, 0, 0, abbrev_off, abbrev.size(),
	           0, 0, 1, 0);
	write_shdr(headers, n_frame, 1, 0, 0, frame_off, fx.bytes.v.size(),
	           0, 0, 1, 0);
	memcpy(sh + 64, headers.data(), headers.size());

	auto el = std::make_shared<mem_elf_loader>(std::move(ml));
	::elf::elf ef(el);
	TASK_CHECK(ef.get_section(".debug_frame").valid());
	dwarf::dwarf dw(dwarf::elf::create_loader(ef));
	TASK_CHECK(dw.compilation_units().size() == 1);

	frame_table ft(dw, 4);
	TASK_CHECK(ft.fdes().size() == 1);
	TASK_CHECK(ft.fdes().front().initial_location == basic_fixture::base);

	frame_mapping m(0x1004, 0x8003, 12);
	frame_table rt = reparse(ft.relocate({m}), 4);
	TASK_CHECK(rt.fdes().size() == 1);
	check_correspondence(ft, rt, m);
}

} // namespace

void
case_independent_of_loader()
{
	basic_fixture fx;
	auto l = std::make_shared<mem_loader>();
	l->frame = fx.bytes.v;
	dwarf::dwarf file(l);
	frame_table ft(file, 4);

	// Drop every reference to the backing loader and its buffers.
	l.reset();
	file = dwarf::dwarf();

	frame_mapping m(0x1004, 0x8003, 12);
	frame_section out = ft.relocate({m});
	TASK_CHECK(out.size() > 0);

	// The produced bytes are self-owned and still parse cleanly.
	frame_table rt = reparse(out, 4);
	TASK_CHECK(rt.fdes().size() == 1);
	check_correspondence(ft, rt, m);
}

void
case_empty_mapping_set()
{
	basic_fixture fx;
	frame_table ft = parse(fx.bytes.v, 4);
	frame_section out = ft.relocate({});
	TASK_CHECK(out.size() == 0);
	TASK_CHECK(out.bytes() == nullptr);
	frame_table rt = reparse(out, 4);
	TASK_CHECK(rt.fdes().empty());
}

void
register_cases(std::vector<OfflineCase> &cases)
{
	cases.push_back({"parse rule rows", case_parse_rule_rows});
	cases.push_back({"mid-cut inherits prologue state",
	                 case_mid_cut_inherits_state});
	cases.push_back({"nested remember/restore across a cut",
	                 case_nested_remember_and_restore});
	cases.push_back({"restore returns to CIE rules",
	                 case_restore_returns_to_cie_rules});
	cases.push_back({"reordered fragments at unaligned targets",
	                 case_reordered_fragments});
	cases.push_back({"non-aligned cut with code alignment 4",
	                 case_code_align_four_unaligned_cut});
	cases.push_back({"DWARF32 8-byte addresses", case_address_size_eight});
	cases.push_back({"remaining CFI opcodes", case_remaining_opcodes});
	cases.push_back({"two CIEs each with a fragment",
	                 case_two_ci_each_with_fragment});
	cases.push_back({"CIE rule overridden inside a fragment",
	                 case_cie_rule_overridden_in_fragment});
	cases.push_back({"malformed frame inputs rejected",
	                 case_malformed_inputs_rejected});
	cases.push_back({"invalid mappings rejected",
	                 case_invalid_mappings_rejected});
	cases.push_back({"source frame bytes untouched",
	                 case_source_bytes_untouched});
	cases.push_back({"results independent of loader lifetime",
	                 case_independent_of_loader});
	cases.push_back({"empty mapping set", case_empty_mapping_set});
	cases.push_back({"ELF loader round trip", case_elf_loader_roundtrip});
}
