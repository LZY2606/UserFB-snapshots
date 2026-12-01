// Relocate the .debug_frame section of an ELF file after fragments
// of its code have been moved.  Reads the source section through the
// regular ELF loader, builds an independent replacement section with
// dwarf::frame_table::relocate, reads that replacement back to print
// the resulting FDE coverage, and writes the raw section to a file.
//
// Usage: frame-relocate <elf-file> <out-section> [old:new:len ...]
// With no explicit mappings every source FDE is moved as one whole
// fragment to successive addresses beginning at 0x100000.

#include "elf++.hh"
#include "dwarf++.hh"
#include "frame.hh"

#include <errno.h>
#include <fcntl.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace std;

namespace {

void
usage()
{
	fprintf(stderr,
	        "usage: frame-relocate <elf-file> <out-section> "
	        "[old:new:len ...]\n");
	exit(2);
}

dwarf::taddr
parse_addr(const char *s)
{
	char *end;
	unsigned long long v = strtoull(s, &end, 0);
	if (end == s || *end != '\0')
		usage();
	return (dwarf::taddr)v;
}

// Loader that presents the produced section as .debug_frame alongside
// a minimal .debug_info/.debug_abbrev pair, so the replacement bytes
// can be parsed again by dwarf::frame_table for verification.
class produced_loader : public dwarf::loader
{
	const vector<char> &frame_bytes;
	vector<char> info = {7, 0, 0, 0, 4, 0, 0, 0, 0, 0, 8};
	vector<char> abbrev = {0};

public:
	explicit produced_loader(const vector<char> &frame_bytes)
		: frame_bytes(frame_bytes) { }

	const void *load(dwarf::section_type section, size_t *size_out) override
	{
		if (section == dwarf::section_type::info) {
			*size_out = info.size();
			return info.data();
		}
		if (section == dwarf::section_type::abbrev) {
			*size_out = abbrev.size();
			return abbrev.data();
		}
		if (section == dwarf::section_type::frame) {
			*size_out = frame_bytes.size();
			return frame_bytes.data();
		}
		*size_out = 0;
		return nullptr;
	}
};

void
print_rows(const dwarf::frame_table &ft)
{
	for (auto &fde : ft.fdes()) {
		printf("FDE covers [0x%llx, 0x%llx) in %zu rule row(s)\n",
		       (unsigned long long)fde.initial_location,
		       (unsigned long long)(fde.initial_location +
		                            fde.address_range),
		       fde.rows.size());
		for (auto &row : fde.rows) {
			if (!row.cfa_defined)
				continue;
			printf("  [0x%llx, 0x%llx) CFA = r%u %+lld",
			       (unsigned long long)row.start,
			       (unsigned long long)row.end,
			       row.cfa_register,
			       (long long)row.cfa_offset);
			for (auto &kv : row.registers) {
				using rt = dwarf::frame_reg_rule::type;
				switch (kv.second.typ) {
				case rt::undefined:
					printf(" r%u=undefined", kv.first);
					break;
				case rt::same_value:
					printf(" r%u=same", kv.first);
					break;
				case rt::offset:
					printf(" r%u=[CFA%+lld]", kv.first,
					       (long long)kv.second.offset);
					break;
				case rt::val_offset:
					printf(" r%u=CFA%+lld", kv.first,
					       (long long)kv.second.offset);
					break;
				case rt::register_:
					printf(" r%u=r%lld", kv.first,
					       (long long)kv.second.offset);
					break;
				}
			}
			printf("\n");
		}
	}
}

} // namespace

int
main(int argc, char **argv)
{
	if (argc < 3)
		usage();

	int fd = open(argv[1], O_RDONLY);
	if (fd < 0) {
		fprintf(stderr, "cannot open %s: %s\n", argv[1],
		        strerror(errno));
		return 1;
	}

	elf::elf ef(elf::create_mmap_loader(fd));
	dwarf::dwarf dw(dwarf::elf::create_loader(ef));

	// The example only deals with 32- or 64-bit target addresses;
	// take the width from the ELF class.
	unsigned address_size =
	    ef.get_hdr().ei_class == elf::elfclass::_32 ? 4 : 8;

	dwarf::frame_table source(dw, address_size);
	printf("source .debug_frame:\n");
	print_rows(source);

	vector<dwarf::frame_mapping> mappings;
	for (int i = 3; i < argc; i++) {
		char *arg = argv[i];
		char *p1 = strchr(arg, ':');
		if (!p1)
			usage();
		*p1 = '\0';
		char *p2 = strchr(p1 + 1, ':');
		if (!p2)
			usage();
		*p2 = '\0';
		dwarf::taddr old_start = parse_addr(arg);
		dwarf::taddr new_start = parse_addr(p1 + 1);
		dwarf::taddr length = parse_addr(p2 + 1);
		mappings.emplace_back(old_start, new_start, length);
	}
	if (mappings.empty()) {
		// Default: relocate each whole FDE in order, laid out at
		// 0x100000 with the original fragment sizes.
		dwarf::taddr cursor = 0x100000;
		for (auto &fde : source.fdes()) {
			mappings.emplace_back(fde.initial_location, cursor,
			                      fde.address_range);
			cursor += fde.address_range;
		}
	}

	dwarf::frame_section out = source.relocate(mappings);
	vector<char> produced((const char *)out.bytes(),
	                      (const char *)out.bytes() + out.size());

	// Verify the produced section parses and covers only the moves.
	dwarf::dwarf check_dw(make_shared<produced_loader>(produced));
	dwarf::frame_table check(check_dw, address_size);
	printf("\nrelocated .debug_frame:\n");
	print_rows(check);

	FILE *of = fopen(argv[2], "wb");
	if (!of) {
		fprintf(stderr, "cannot write %s: %s\n", argv[2],
		        strerror(errno));
		return 1;
	}
	if (fwrite(produced.data(), 1, produced.size(), of) !=
	    produced.size()) {
		fprintf(stderr, "short write to %s\n", argv[2]);
		fclose(of);
		return 1;
	}
	fclose(of);
	printf("\nwrote %zu bytes to %s\n", produced.size(), argv[2]);
	return 0;
}
