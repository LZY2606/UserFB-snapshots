// Copyright (c) 2013 Austin T. Clements. All rights reserved.
// Use of this source code is governed by an MIT license
// that can be found in the LICENSE file.

#ifndef _DWARFPP_FRAME_HH_
#define _DWARFPP_FRAME_HH_

#include "dwarf++.hh"

DWARFPP_BEGIN_NAMESPACE

// XXX Only little-endian DWARF32 .debug_frame, CIE version 3, with an
// empty augmentation string is supported.  .eh_frame and DWARF64 are
// rejected rather than guessed at.

/**
 * The rule that describes how to recover a single register's value.
 * Rules are stored in their decoded form: offset-class rules carry
 * byte offsets relative to the CFA (the data alignment factor has
 * already been applied).
 */
struct frame_reg_rule
{
	enum class type
	{
		undefined,   /**< No value is available (DW_CFA_undefined). */
		same_value,  /**< The register was not modified (DW_CFA_same_value). */
		offset,      /**< Saved at CFA + offset (DW_CFA_offset*). */
		val_offset,  /**< Holds CFA + offset (DW_CFA_val_offset*). */
		register_    /**< Holds register "offset" (DW_CFA_register). */
	};

	type typ;
	/**< For offset and val_offset, the byte offset from the CFA.
	 * For register_, the number of the other register.  Unused
	 * otherwise. */
	int64_t offset;

	frame_reg_rule()
		: typ(type::undefined), offset(0) { }
	frame_reg_rule(type typ, int64_t offset = 0)
		: typ(typ), offset(offset) { }

	bool operator==(const frame_reg_rule &o) const
	{
		return typ == o.typ && offset == o.offset;
	}
	bool operator!=(const frame_reg_rule &o) const
	{
		return !(*this == o);
	}
};

/**
 * The call-frame rules in effect over a half-open address range
 * [start, end).  Rows are produced in increasing address order; the
 * final row of an FDE runs to the end of the FDE's range.
 */
struct frame_rule_row
{
	taddr start;
	taddr end;

	/** False until a DW_CFA_def_cfa* instruction establishes a CFA. */
	bool cfa_defined;
	unsigned cfa_register;
	int64_t cfa_offset;

	/** Registers with an explicit rule.  A register absent from this
	 * map has the undefined rule. */
	std::map<unsigned, frame_reg_rule> registers;

	frame_rule_row()
		: start(0), end(0), cfa_defined(false),
		  cfa_register(0), cfa_offset(0) { }

	/** Return the rule for reg, defaulting to undefined. */
	const frame_reg_rule &rule_for(unsigned reg) const
	{
		static const frame_reg_rule undefined_rule;
		auto it = registers.find(reg);
		if (it == registers.end())
			return undefined_rule;
		return it->second;
	}

	bool same_rules(const frame_rule_row &o) const;
};

/**
 * A parsed Frame Description Entry and the rule rows derived from its
 * CIE's initial instructions followed by the FDE's own instructions.
 */
struct frame_fde
{
	taddr initial_location;
	taddr address_range;
	std::vector<frame_rule_row> rows;

	frame_fde() : initial_location(0), address_range(0) { }

	/**
	 * Return the row containing pc, or nullptr if pc is outside of
	 * this FDE's half-open range.
	 */
	const frame_rule_row *row_for(taddr pc) const
	{
		for (auto &r : rows)
			if (r.start <= pc && pc < r.end)
				return &r;
		return nullptr;
	}
};

/**
 * One relocation of a contiguous code fragment.  The fragment at
 * [old_start, old_start + length) is moved to
 * [new_start, new_start + length); the fragment length is unchanged.
 */
struct frame_mapping
{
	taddr old_start;
	taddr new_start;
	taddr length;

	frame_mapping()
		: old_start(0), new_start(0), length(0) { }
	frame_mapping(taddr old_start, taddr new_start, taddr length)
		: old_start(old_start), new_start(new_start), length(length) { }
};

/**
 * An independently owned .debug_frame section produced by
 * frame_table::relocate.  The bytes do not reference the loader or
 * DWARF file the source table was read from.
 */
class frame_section
{
public:
	frame_section() = default;
	explicit frame_section(std::vector<char> data)
		: m_data(std::move(data)) { }

	const void *bytes() const
	{
		return m_data.empty() ? nullptr : &m_data[0];
	}
	size_t size() const
	{
		return m_data.size();
	}

private:
	std::vector<char> m_data;
};

/**
 * A parsed .debug_frame section.  Construction interprets every CIE
 * and FDE and materializes their rule rows, after which the object no
 * longer depends on the underlying section data.
 */
class frame_table
{
public:
	/**
	 * Parse the .debug_frame section of file.  address_size selects
	 * the target address width and must be either 4 or 8.  Throws
	 * dwarf::format_error (with the offending section offset) on any
	 * malformed record or unsupported feature.
	 */
	frame_table(const dwarf &file, unsigned address_size);

	frame_table(frame_table &&o) = default;
	frame_table &operator=(frame_table &&o) = default;

	/** The parsed table is reference counted, so copies are cheap and
	 * share the immutable parsed records. */
	frame_table(const frame_table &o) = default;
	frame_table &operator=(const frame_table &o) = default;

	unsigned address_size() const
	{
		return m_addr_size;
	}

	const std::vector<frame_fde> &fdes() const
	{
		return m_fdes;
	}

	/**
	 * Return the rule row in effect at pc across every FDE, or
	 * nullptr if pc falls outside of all FDE ranges.
	 */
	const frame_rule_row *row_for(taddr pc) const
	{
		for (auto &fde : m_fdes) {
			const frame_rule_row *r = fde.row_for(pc);
			if (r)
				return r;
		}
		return nullptr;
	}

	/**
	 * Build a new .debug_frame section covering exactly the mapped
	 * fragments.  Each fragment must lie fully within a single source
	 * FDE; source and destination fragments must not overlap.  Rules
	 * at a new address equal the rules at the corresponding old
	 * address, including across cuts in the middle of a prologue.
	 * Throws dwarf::format_error on any invalid mapping; no partial
	 * result is returned.
	 */
	frame_section relocate(const std::vector<frame_mapping> &mappings) const;

private:
	struct impl;
	std::shared_ptr<impl> m;
	unsigned m_addr_size;
	std::vector<frame_fde> m_fdes;
};

DWARFPP_END_NAMESPACE

#endif
