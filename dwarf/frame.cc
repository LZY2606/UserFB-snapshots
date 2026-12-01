// Copyright (c) 2013 Austin T. Clements. All rights reserved.
// Use of this source code is governed by an MIT license
// that can be found in the LICENSE file.

#include "internal.hh"
#include "frame.hh"

#include <algorithm>
#include <deque>
#include <limits>
#include <set>

using namespace std;

DWARFPP_BEGIN_NAMESPACE

//////////////////////////////////////////////////////////////////
// Call frame instruction opcodes (DWARF4 section 7.24, figure 41)
//
enum class DW_CFA : ubyte
{
	nop                   = 0x00,
	set_loc               = 0x01,
	advance_loc1          = 0x02,
	advance_loc2          = 0x03,
	advance_loc4          = 0x04,
	offset_extended       = 0x05,
	restore_extended      = 0x06,
	undefined             = 0x07,
	same_value            = 0x08,
	register_             = 0x09,
	remember_state        = 0x0a,
	restore_state         = 0x0b,
	def_cfa               = 0x0c,
	def_cfa_register      = 0x0d,
	def_cfa_offset        = 0x0e,
	def_cfa_expression    = 0x0f,
	expression            = 0x10,
	offset_extended_sf    = 0x11,
	def_cfa_sf            = 0x12,
	def_cfa_offset_sf     = 0x13,
	val_offset            = 0x14,
	val_offset_sf         = 0x15,
	val_expression        = 0x16,
};

//////////////////////////////////////////////////////////////////
// Bounds-checked reader for a single .debug_frame record (or the
// whole section).  Every malformed read reports the section offset.
//
struct frame_reader
{
	const char *base_p;
	const char *pos;
	const char *end;
	section_offset base;
	unsigned addr_size;

	frame_reader(const section &sec, section_offset off,
	             section_length len, unsigned addr_size)
		: addr_size(addr_size)
	{
		if (off > (section_offset)sec.size() ||
		    len > (section_length)sec.size() - off)
			throw format_error(".debug_frame truncated record at section "
			                   "offset 0x" + to_hex(off));
		base_p = sec.begin + off;
		pos = base_p;
		end = base_p + len;
		base = off;
	}

	section_offset here() const
	{
		return base + (section_offset)(pos - base_p);
	}

	bool eof() const
	{
		return pos == end;
	}

	void seek(section_offset off)
	{
		if (off < base || off > base + (end - base_p))
			throw format_error(".debug_frame seek past record at section "
			                   "offset 0x" + to_hex(off));
		pos = base_p + (off - base);
	}

	void need(size_t n) const
	{
		if (n > (size_t)(end - pos))
			throw format_error(".debug_frame truncated record at section "
			                   "offset 0x" + to_hex(here()));
	}

	uint8_t u8()
	{
		need(1);
		return (uint8_t)*pos++;
	}

	uint16_t u16()
	{
		need(2);
		uint16_t v = (uint8_t)pos[0] | ((uint16_t)(uint8_t)pos[1] << 8);
		pos += 2;
		return v;
	}

	uint32_t u32()
	{
		need(4);
		uint32_t v = (uint8_t)pos[0] | ((uint32_t)(uint8_t)pos[1] << 8) |
		             ((uint32_t)(uint8_t)pos[2] << 16) |
		             ((uint32_t)(uint8_t)pos[3] << 24);
		pos += 4;
		return v;
	}

	uint64_t u64()
	{
		need(8);
		uint64_t v = 0;
		for (unsigned i = 0; i < 8; i++)
			v |= (uint64_t)(uint8_t)pos[i] << (i * 8);
		pos += 8;
		return v;
	}

	uint64_t uleb()
	{
		uint64_t result = 0;
		unsigned shift = 0;
		while (true) {
			need(1);
			uint8_t byte = (uint8_t)*pos++;
			if (shift >= 64)
				throw format_error(".debug_frame ULEB128 overflow at section "
				                   "offset 0x" + to_hex(here()));
			result |= (uint64_t)(byte & 0x7f) << shift;
			if (!(byte & 0x80))
				return result;
			shift += 7;
		}
	}

	int64_t sleb()
	{
		uint64_t result = 0;
		unsigned shift = 0;
		uint8_t byte = 0;
		while (true) {
			need(1);
			byte = (uint8_t)*pos++;
			if (shift >= 64)
				throw format_error(".debug_frame SLEB128 overflow at section "
				                   "offset 0x" + to_hex(here()));
			result |= (uint64_t)(byte & 0x7f) << shift;
			shift += 7;
			if (!(byte & 0x80))
				break;
		}
		if (shift < 64 && (byte & 0x40))
			result |= ~uint64_t(0) << shift;
		return (int64_t)result;
	}

	taddr address()
	{
		return addr_size == 4 ? u32() : u64();
	}
};

static void
frame_fail(const frame_reader &r, const string &msg)
{
	throw format_error(".debug_frame at section offset 0x" +
	                   to_hex(r.here()) + ": " + msg);
}

static bool
add_u64_overflow(uint64_t a, uint64_t b, uint64_t *out)
{
	return __builtin_add_overflow(a, b, out);
}

static bool
mul_u64_overflow(uint64_t a, uint64_t b, uint64_t *out)
{
	return __builtin_mul_overflow(a, b, out);
}

static bool
mul_i64_overflow(int64_t a, int64_t b, int64_t *out)
{
	return __builtin_mul_overflow(a, b, out);
}

//////////////////////////////////////////////////////////////////
// Decoded call frame state
//
struct cfa_state
{
	bool cfa_defined;
	unsigned cfa_register;
	int64_t cfa_offset;
	map<unsigned, frame_reg_rule> registers;

	cfa_state()
		: cfa_defined(false), cfa_register(0), cfa_offset(0) { }
};

/**
 * Interpreter for one CIE initial-instruction sequence or one FDE
 * instruction sequence.  Rows are recorded with locations relative to
 * the FDE start (CIE programs cannot advance the location).
 */
struct cfi_interpreter
{
	frame_reader &r;
	const int64_t code_align;
	const int64_t data_align;
	const cfa_state initial;
	const taddr fde_base;
	const taddr range;
	const bool allow_loc;

	cfa_state cur;
	deque<cfa_state> saved;
	taddr loc;
	vector<frame_rule_row> rows;

	cfi_interpreter(frame_reader &r, int64_t code_align, int64_t data_align,
	                const cfa_state &initial, taddr fde_base, taddr range,
	                bool allow_loc)
		: r(r), code_align(code_align), data_align(data_align),
		  initial(initial), fde_base(fde_base), range(range),
		  allow_loc(allow_loc), cur(initial), loc(0)
	{
		frame_rule_row first;
		first.start = 0;
		rows.push_back(first);
	}

	void fail(const string &msg)
	{
		frame_fail(r, msg);
	}

	void open_row(taddr at)
	{
		frame_rule_row row;
		row.start = at;
		rows.push_back(row);
	}

	void close_row(taddr end)
	{
		frame_rule_row &row = rows.back();
		row.end = end;
		row.cfa_defined = cur.cfa_defined;
		row.cfa_register = cur.cfa_register;
		row.cfa_offset = cur.cfa_offset;
		row.registers = cur.registers;
	}

	void advance(taddr delta)
	{
		if (!allow_loc)
			fail("location advance in CIE instructions");
		uint64_t next;
		if (add_u64_overflow((uint64_t)loc, (uint64_t)delta, &next))
			fail("address arithmetic overflow in location advance");
		if (next >= range)
			fail("frame instruction address out of bounds or backwards");
		close_row((taddr)next);
		loc = (taddr)next;
		open_row(loc);
	}

	void set_loc(taddr addr)
	{
		if (!allow_loc)
			fail("DW_CFA_set_loc in CIE instructions");
		uint64_t limit;
		if (add_u64_overflow((uint64_t)fde_base, (uint64_t)range, &limit))
			fail("FDE address range overflow");
		if (addr < fde_base || addr >= limit)
			fail("DW_CFA_set_loc address out of FDE range");
		taddr rel = addr - fde_base;
		if (rel <= loc)
			fail("DW_CFA_set_loc moved location backwards");
		close_row(rel);
		loc = rel;
		open_row(loc);
	}

	int64_t uleb_signed()
	{
		uint64_t v = r.uleb();
		if (v > (uint64_t)INT64_MAX)
			fail("frame offset does not fit in a signed constant");
		return (int64_t)v;
	}

	int64_t factored_offset(int64_t factor)
	{
		int64_t out;
		if (mul_i64_overflow(factor, data_align, &out))
			fail("offset arithmetic overflow");
		return out;
	}

	void set_offset_rule(unsigned reg, int64_t byte_offset,
	                     frame_reg_rule::type typ)
	{
		cur.registers[reg] = frame_reg_rule(typ, byte_offset);
	}

	void run()
	{
		while (!r.eof()) {
			uint8_t op = r.u8();
			if (op >= 0x40 && op < 0x80) {
				// DW_CFA_advance_loc primary (no register rule)
				uint64_t delta;
				if (mul_u64_overflow(op & 0x3f, (uint64_t)code_align, &delta))
					fail("location arithmetic overflow");
				advance((taddr)delta);
			} else if (op >= 0x80 && op < 0xc0) {
				// DW_CFA_restore primary
				unsigned reg = op & 0x3f;
				auto it = initial.registers.find(reg);
				if (it == initial.registers.end())
					cur.registers.erase(reg);
				else
					cur.registers[reg] = it->second;
			} else if (op >= 0xc0) {
				// DW_CFA_def_cfa primary
				unsigned reg = (unsigned)r.uleb();
				int64_t off = uleb_signed();
				cur.cfa_defined = true;
				cur.cfa_register = reg;
				cur.cfa_offset = off;
			} else {
				switch ((DW_CFA)op) {
				case DW_CFA::nop:
					break;
				case DW_CFA::set_loc:
					set_loc(r.address());
					break;
				case DW_CFA::advance_loc1: {
					uint64_t delta;
					if (mul_u64_overflow(r.u8(), (uint64_t)code_align, &delta))
						fail("location arithmetic overflow");
					advance((taddr)delta);
					break;
				}
				case DW_CFA::advance_loc2: {
					uint64_t delta;
					if (mul_u64_overflow(r.u16(), (uint64_t)code_align, &delta))
						fail("location arithmetic overflow");
					advance((taddr)delta);
					break;
				}
				case DW_CFA::advance_loc4: {
					uint64_t delta;
					if (mul_u64_overflow(r.u32(), (uint64_t)code_align, &delta))
						fail("location arithmetic overflow");
					advance((taddr)delta);
					break;
				}
				case DW_CFA::offset_extended: {
					unsigned reg = (unsigned)r.uleb();
					int64_t off = factored_offset(uleb_signed());
					set_offset_rule(reg, off, frame_reg_rule::type::offset);
					break;
				}
				case DW_CFA::offset_extended_sf: {
					unsigned reg = (unsigned)r.uleb();
					int64_t off = factored_offset(r.sleb());
					set_offset_rule(reg, off, frame_reg_rule::type::offset);
					break;
				}
				case DW_CFA::restore_extended: {
					unsigned reg = (unsigned)r.uleb();
					auto it = initial.registers.find(reg);
					if (it == initial.registers.end())
						cur.registers.erase(reg);
					else
						cur.registers[reg] = it->second;
					break;
				}
				case DW_CFA::undefined:
					cur.registers[(unsigned)r.uleb()] =
						frame_reg_rule(frame_reg_rule::type::undefined);
					break;
				case DW_CFA::same_value:
					cur.registers[(unsigned)r.uleb()] =
						frame_reg_rule(frame_reg_rule::type::same_value);
					break;
				case DW_CFA::register_: {
					unsigned reg = (unsigned)r.uleb();
					unsigned other = (unsigned)r.uleb();
					cur.registers[reg] =
						frame_reg_rule(frame_reg_rule::type::register_, other);
					break;
				}
				case DW_CFA::remember_state:
					saved.push_back(cur);
					break;
				case DW_CFA::restore_state:
					if (saved.empty())
						fail("DW_CFA_restore_state underflowed the state stack");
					cur = saved.back();
					saved.pop_back();
					break;
				case DW_CFA::def_cfa:
					cur.cfa_defined = true;
					cur.cfa_register = (unsigned)r.uleb();
					cur.cfa_offset = uleb_signed();
					break;
				case DW_CFA::def_cfa_register:
					if (!cur.cfa_defined)
						fail("DW_CFA_def_cfa_register without a defined CFA");
					cur.cfa_register = (unsigned)r.uleb();
					break;
				case DW_CFA::def_cfa_offset:
					if (!cur.cfa_defined)
						fail("DW_CFA_def_cfa_offset without a defined CFA");
					cur.cfa_offset = uleb_signed();
					break;
				case DW_CFA::def_cfa_sf: {
					unsigned reg = (unsigned)r.uleb();
					int64_t off = factored_offset(r.sleb());
					cur.cfa_defined = true;
					cur.cfa_register = reg;
					cur.cfa_offset = off;
					break;
				}
				case DW_CFA::def_cfa_offset_sf:
					if (!cur.cfa_defined)
						fail("DW_CFA_def_cfa_offset_sf without a defined CFA");
					cur.cfa_offset = factored_offset(r.sleb());
					break;
				case DW_CFA::val_offset: {
					unsigned reg = (unsigned)r.uleb();
					int64_t off = factored_offset(uleb_signed());
					set_offset_rule(reg, off, frame_reg_rule::type::val_offset);
					break;
				}
				case DW_CFA::val_offset_sf: {
					unsigned reg = (unsigned)r.uleb();
					int64_t off = factored_offset(r.sleb());
					set_offset_rule(reg, off, frame_reg_rule::type::val_offset);
					break;
				}
				case DW_CFA::def_cfa_expression:
				case DW_CFA::expression:
				case DW_CFA::val_expression:
					fail("expression frame rules are not supported");
					break;
				}
			}
		}
		close_row(range);
	}

	vector<frame_rule_row> take_rows(taddr base)
	{
		uint64_t hi;
		if (add_u64_overflow((uint64_t)base, (uint64_t)range, &hi))
			fail("FDE address range overflow");
		vector<frame_rule_row> out;
		out.reserve(rows.size());
		for (auto &row : rows) {
			frame_rule_row fixed = row;
			uint64_t s, e;
			if (add_u64_overflow((uint64_t)base, (uint64_t)row.start, &s))
				fail("FDE address range overflow");
			if (add_u64_overflow((uint64_t)base, (uint64_t)row.end, &e))
				fail("FDE address range overflow");
			fixed.start = (taddr)s;
			fixed.end = (taddr)e;
			out.push_back(fixed);
		}
		return out;
	}
};

//////////////////////////////////////////////////////////////////
// frame_table
//
struct frame_table::impl
{
	struct parsed_cie
	{
		section_offset offset;
		uint64_t code_align;
		int64_t data_align;
		unsigned return_reg;
		cfa_state initial;
	};

	struct parsed_fde
	{
		frame_fde fde;
		shared_ptr<parsed_cie> cie;
	};

	map<section_offset, shared_ptr<parsed_cie> > cies;
	set<section_offset> fde_offsets;
	vector<parsed_fde> fdes;
};

frame_table::frame_table(const dwarf &file, unsigned address_size)
	: m(make_shared<impl>()), m_addr_size(address_size)
{
	if (address_size != 4 && address_size != 8)
		throw format_error(".debug_frame: unsupported address size " +
		                   std::to_string(address_size));

	// A file without a .debug_frame section simply has an empty
	// frame table; this also lets a zero-length relocation result be
	// parsed back without special casing.
	shared_ptr<section> sec;
	try {
		sec = file.get_section(section_type::frame);
	} catch (const format_error &) {
		return;
	}
	if (sec->ord != byte_order::lsb)
		throw format_error(".debug_frame: only little-endian sections are "
		                   "supported");

	frame_reader whole(*sec, 0, sec->size(), address_size);
	while (!whole.eof()) {
		section_offset rec_off = whole.here();
		uint32_t length = whole.u32();
		if (length >= 0xfffffff0)
			frame_fail(whole, "DWARF64 and .eh_frame length values are not "
			           "supported");
		if (length < 4)
			frame_fail(whole, "frame record too small for its CIE pointer");

		frame_reader r(*sec, rec_off + 4, length, address_size);
		uint32_t cid = r.u32();

		if (cid == 0xffffffff) {
			// CIE
			uint8_t version = r.u8();
			if (version != 3)
				frame_fail(r, "only CIE version 3 is supported");
			uint8_t aug = r.u8();
			if (aug != 0)
				frame_fail(r, "only the empty augmentation string is "
				           "supported");
			uint64_t code_align = r.uleb();
			if (code_align == 0)
				frame_fail(r, "CIE code alignment factor must be non-zero");
			if (code_align > (uint64_t)INT64_MAX)
				frame_fail(r, "CIE code alignment factor is too large");
			int64_t data_align = r.sleb();
			if (data_align == 0)
				frame_fail(r, "CIE data alignment factor must be non-zero");
			unsigned return_reg = r.u8();

			auto cie = make_shared<impl::parsed_cie>();
			cie->offset = rec_off;
			cie->code_align = code_align;
			cie->data_align = data_align;
			cie->return_reg = return_reg;

			cfi_interpreter interp(r, (int64_t)code_align, data_align,
			                       cfa_state(), 0, 0, false);
			interp.run();
			cie->initial = interp.cur;
			m->cies[rec_off] = cie;
		} else {
			// FDE
			section_offset cie_off = cid;
			if (m->fde_offsets.count(cie_off))
				frame_fail(r, "FDE CIE pointer refers to another FDE");
			auto it = m->cies.find(cie_off);
			if (it == m->cies.end())
				frame_fail(r, "FDE has invalid CIE reference 0x" +
				           to_hex(cie_off));
			shared_ptr<impl::parsed_cie> cie = it->second;

			taddr initial_location = r.address();
			taddr address_range = r.address();
			if (address_range == 0)
				frame_fail(r, "FDE with zero address range");
			uint64_t range_end;
			if (add_u64_overflow((uint64_t)initial_location,
			                     (uint64_t)address_range, &range_end))
				frame_fail(r, "FDE address range overflow");
			if (m_addr_size == 4 && range_end > UINT32_MAX)
				frame_fail(r, "FDE address range exceeds 32-bit address "
				           "width");

			cfi_interpreter interp(r, (int64_t)cie->code_align,
			                       cie->data_align, cie->initial,
			                       initial_location, address_range, true);
			interp.run();

			impl::parsed_fde pf;
			pf.cie = cie;
			pf.fde.initial_location = initial_location;
			pf.fde.address_range = address_range;
			pf.fde.rows = interp.take_rows(initial_location);
			m->fde_offsets.insert(rec_off);
			m->fdes.push_back(std::move(pf));
		}

		if (!r.eof())
			frame_fail(r, "trailing bytes after frame instructions");
		uint64_t next_off;
		if (add_u64_overflow((uint64_t)rec_off, 4 + (uint64_t)length,
		                     &next_off))
			frame_fail(whole, "frame record offset overflow");
		whole.seek((section_offset)next_off);
	}

	for (auto &pf : m->fdes)
		m_fdes.push_back(pf.fde);
}

bool
frame_rule_row::same_rules(const frame_rule_row &o) const
{
	if (cfa_defined != o.cfa_defined)
		return false;
	if (cfa_defined &&
	    (cfa_register != o.cfa_register || cfa_offset != o.cfa_offset))
		return false;
	// Registers without an explicit rule are undefined, so compare
	// by effective rule over the union of both register sets rather
	// than by raw map representation.
	set<unsigned> regs;
	for (auto &kv : registers)
		regs.insert(kv.first);
	for (auto &kv : o.registers)
		regs.insert(kv.first);
	for (unsigned reg : regs)
		if (rule_for(reg) != o.rule_for(reg))
			return false;
	return true;
}

//////////////////////////////////////////////////////////////////
// Relocation output
//
struct frame_writer
{
	vector<char> buf;

	void put(size_t n, uint64_t v)
	{
		for (size_t i = 0; i < n; i++)
			buf.push_back((char)((v >> (i * 8)) & 0xff));
	}

	void u8(uint8_t v) { put(1, v); }
	void u16(uint16_t v) { put(2, v); }
	void u32(uint32_t v) { put(4, v); }
	void addr(taddr v, unsigned size) { put(size, v); }

	void uleb(uint64_t v)
	{
		do {
			uint8_t byte = v & 0x7f;
			v >>= 7;
			if (v)
				byte |= 0x80;
			buf.push_back((char)byte);
		} while (v);
	}

	void sleb(int64_t value)
	{
		int64_t v = value;
		bool more = true;
		while (more) {
			uint8_t byte = v & 0x7f;
			v >>= 7; // arithmetic shift on a signed value
			bool sign = byte & 0x40;
			if ((v == 0 && !sign) || (v == -1 && sign))
				more = false;
			else
				byte |= 0x80;
			buf.push_back((char)byte);
		}
	}

	size_t mark()
	{
		return buf.size();
	}

	void patch_u32(size_t pos, uint32_t v)
	{
		for (unsigned i = 0; i < 4; i++)
			buf[pos + i] = (char)((v >> (i * 8)) & 0xff);
	}
};

static void
emit_cfa(frame_writer &w, const frame_rule_row *prev,
         const frame_rule_row &target)
{
	if (!target.cfa_defined)
		return;
	// The output CIEs use code and data alignment factors of 1, so
	// every offset below is a plain byte offset.
	bool full = !prev || !prev->cfa_defined ||
	            prev->cfa_register != target.cfa_register;
	if (full) {
		if (target.cfa_offset >= 0) {
			w.u8((uint8_t)DW_CFA::def_cfa);
			w.uleb(target.cfa_register);
			w.uleb((uint64_t)target.cfa_offset);
		} else {
			w.u8((uint8_t)DW_CFA::def_cfa_sf);
			w.uleb(target.cfa_register);
			w.sleb(target.cfa_offset);
		}
	} else if (prev->cfa_offset != target.cfa_offset) {
		if (target.cfa_offset >= 0) {
			w.u8((uint8_t)DW_CFA::def_cfa_offset);
			w.uleb((uint64_t)target.cfa_offset);
		} else {
			w.u8((uint8_t)DW_CFA::def_cfa_offset_sf);
			w.sleb(target.cfa_offset);
		}
	}
}

static void
emit_register_rule(frame_writer &w, unsigned reg,
                   const frame_reg_rule &rr)
{
	switch (rr.typ) {
	case frame_reg_rule::type::undefined:
		w.u8((uint8_t)DW_CFA::undefined);
		w.uleb(reg);
		break;
	case frame_reg_rule::type::same_value:
		w.u8((uint8_t)DW_CFA::same_value);
		w.uleb(reg);
		break;
	case frame_reg_rule::type::register_:
		w.u8((uint8_t)DW_CFA::register_);
		w.uleb(reg);
		w.uleb((uint64_t)rr.offset);
		break;
	case frame_reg_rule::type::offset:
	case frame_reg_rule::type::val_offset:
		// With data alignment 1 the signed factor is the byte offset.
		w.u8((uint8_t)(rr.typ == frame_reg_rule::type::offset ?
		               DW_CFA::offset_extended_sf :
		               DW_CFA::val_offset_sf));
		w.uleb(reg);
		w.sleb(rr.offset);
		break;
	}
}

static void
emit_state(frame_writer &w, const frame_rule_row *prev,
           const frame_rule_row &target)
{
	emit_cfa(w, prev, target);

	// Emit a rule for every register that differs from the previous
	// state.  Registers without an explicit rule are undefined.
	set<unsigned> regs;
	for (auto &kv : target.registers)
		regs.insert(kv.first);
	if (prev)
		for (auto &kv : prev->registers)
			regs.insert(kv.first);
	for (unsigned reg : regs) {
		const frame_reg_rule &want = target.rule_for(reg);
		if (prev && prev->rule_for(reg) == want)
			continue;
		emit_register_rule(w, reg, want);
	}
}

static void
emit_location(frame_writer &w, taddr delta, taddr new_abs,
              unsigned addr_size)
{
	// The output CIE has code alignment 1, so the advance factor is
	// the raw byte delta.  Non-aligned source cuts are fine because
	// the factor need not match the source's alignment.
	if (delta <= UINT8_MAX) {
		w.u8((uint8_t)DW_CFA::advance_loc1);
		w.u8((uint8_t)delta);
		return;
	}
	if (delta <= UINT16_MAX) {
		w.u8((uint8_t)DW_CFA::advance_loc2);
		w.u16((uint16_t)delta);
		return;
	}
	if (delta <= UINT32_MAX) {
		w.u8((uint8_t)DW_CFA::advance_loc4);
		w.u32((uint32_t)delta);
		return;
	}
	// Too large for an advance: set_loc takes the absolute address
	// and has no alignment requirement.
	w.u8((uint8_t)DW_CFA::set_loc);
	w.addr(new_abs, addr_size);
}

frame_section
frame_table::relocate(const vector<frame_mapping> &mappings) const
{
	const uint64_t addr_max = m_addr_size == 4 ? UINT32_MAX : UINT64_MAX;

	// Validate the mapping set before producing any output.
	for (auto &mp : mappings) {
		if (mp.length == 0)
			throw format_error(".debug_frame relocate: zero-length "
			                   "fragment");
		uint64_t old_end, new_end;
		if (add_u64_overflow(mp.old_start, mp.length, &old_end) ||
		    add_u64_overflow(mp.new_start, mp.length, &new_end) ||
		    old_end - 1 > addr_max || new_end - 1 > addr_max)
			throw format_error(".debug_frame relocate: fragment address "
			                   "overflows the address width");
	}
	vector<size_t> order(mappings.size());
	for (size_t i = 0; i < order.size(); i++)
		order[i] = i;
	auto check_disjoint = [&](bool source) {
		vector<size_t> o = order;
		sort(o.begin(), o.end(), [&](size_t a, size_t b) {
			return source ? mappings[a].old_start < mappings[b].old_start
			              : mappings[a].new_start < mappings[b].new_start;
		});
		for (size_t i = 1; i < o.size(); i++) {
			const frame_mapping &p = mappings[o[i - 1]];
			const frame_mapping &q = mappings[o[i]];
			taddr pstart = source ? p.old_start : p.new_start;
			taddr qstart = source ? q.old_start : q.new_start;
			if (qstart < pstart + p.length)
				throw format_error(".debug_frame relocate: " +
				                   string(source ? "source" : "destination") +
				                   " fragments overlap");
		}
	};
	check_disjoint(true);
	check_disjoint(false);

	// Resolve each fragment to exactly one source FDE.
	struct fragment
	{
		size_t mapping;
		const impl::parsed_fde *pf;
		const frame_rule_row *first_row;
		vector<const frame_rule_row *> boundaries;
	};
	vector<fragment> fragments;
	for (size_t i = 0; i < mappings.size(); i++) {
		const frame_mapping &mp = mappings[i];
		uint64_t old_end;
		if (add_u64_overflow(mp.old_start, mp.length, &old_end))
			throw format_error(".debug_frame relocate: fragment address "
			                   "overflows the address width");
		const impl::parsed_fde *found = nullptr;
		for (auto &pf : m->fdes) {
			taddr il = pf.fde.initial_location;
			uint64_t fde_end;
			if (add_u64_overflow((uint64_t)il,
			                     (uint64_t)pf.fde.address_range, &fde_end))
				throw format_error(".debug_frame relocate: source FDE range "
				                   "overflows the address width");
			if (il <= mp.old_start && old_end <= fde_end) {
				if (found)
					throw format_error(".debug_frame relocate: fragment is "
					                   "covered by more than one FDE");
				found = &pf;
			}
		}
		if (!found)
			throw format_error(".debug_frame relocate: fragment at 0x" +
			                   to_hex(mp.old_start) +
			                   " is not fully inside one FDE");

		fragment frag;
		frag.mapping = i;
		frag.pf = found;
		for (auto &row : found->fde.rows) {
			if (row.start <= mp.old_start && mp.old_start < row.end)
				frag.first_row = &row;
			if (row.start > mp.old_start && row.start < old_end)
				frag.boundaries.push_back(&row);
		}
		if (!frag.first_row)
			throw format_error(".debug_frame relocate: fragment start has "
			                   "no frame rule row");
		fragments.push_back(frag);
	}

	frame_writer w;

	// One CIE per distinct source CIE, emitted in first-use order.
	// The output CIEs normalize both alignment factors to 1 so the
	// re-emitted rules use plain byte offsets and can represent cuts
	// at addresses that are not multiples of the source code
	// alignment.
	map<const impl::parsed_cie *, uint32_t> cie_output_off;
	for (auto &frag : fragments) {
		const impl::parsed_cie *cie = frag.pf->cie.get();
		if (!cie_output_off.count(cie)) {
			cie_output_off[cie] = (uint32_t)w.buf.size();

			size_t len_pos = w.mark();
			w.u32(0);
			w.u32(0xffffffff);
			w.u8(3);
			w.u8(0); // empty augmentation string
			w.uleb(1); // code alignment factor
			w.sleb(1); // data alignment factor
			w.u8((uint8_t)cie->return_reg);

			frame_rule_row initial;
			initial.cfa_defined = cie->initial.cfa_defined;
			initial.cfa_register = cie->initial.cfa_register;
			initial.cfa_offset = cie->initial.cfa_offset;
			initial.registers = cie->initial.registers;
			emit_state(w, nullptr, initial);

			uint32_t body = (uint32_t)(w.buf.size() - len_pos - 4);
			if (body >= 0xfffffff0)
				throw format_error(".debug_frame relocate: output CIE too "
				                   "large for DWARF32");
			w.patch_u32(len_pos, body);
		}
	}

	// One FDE per fragment, covering only the moved bytes.
	for (auto &frag : fragments) {
		const frame_mapping &mp = mappings[frag.mapping];
		const impl::parsed_cie *cie = frag.pf->cie.get();

		size_t len_pos = w.mark();
		w.u32(0);
		w.u32(cie_output_off[cie]);
		w.addr(mp.new_start, m_addr_size);
		w.addr(mp.length, m_addr_size);

		// Materialize the rules already in effect at the cut.  The
		// remember_state stack starts empty: saved states do not cross
		// fragment boundaries, though later restore_extended still
		// returns to the CIE initial rules because those live in the
		// CIE.
		emit_state(w, nullptr, *frag.first_row);
		const frame_rule_row *prev = frag.first_row;

		// Location instructions advance relative to the current
		// location, so each boundary emits the step from the previous
		// one; set_loc instead takes the absolute new address.
		taddr emitted_loc = 0;
		for (const frame_rule_row *row : frag.boundaries) {
			taddr delta = row->start - mp.old_start;
			taddr step = delta - emitted_loc;
			taddr new_abs = mp.new_start + delta;
			emit_location(w, step, new_abs, m_addr_size);
			emitted_loc = delta;
			emit_state(w, prev, *row);
			prev = row;
		}

		uint32_t body = (uint32_t)(w.buf.size() - len_pos - 4);
		if (body >= 0xfffffff0)
			throw format_error(".debug_frame relocate: output record too "
			                   "large for DWARF32");
		w.patch_u32(len_pos, body);
	}

	if (w.buf.size() > UINT32_MAX)
		throw format_error(".debug_frame relocate: output section exceeds "
		                   "the DWARF32 offset range");

	return frame_section(std::move(w.buf));
}

DWARFPP_END_NAMESPACE
