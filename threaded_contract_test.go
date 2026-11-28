package macho_test

// Contract tests for legacy arm64e THREADED fixup chains carried in
// LC_DYLD_INFO_ONLY (no LC_DYLD_CHAINED_FIXUPS). The fixtures are data-only
// Mach-O images: nothing is executed and no dependency is loaded.

import (
	"bytes"
	"encoding/binary"
	"testing"

	"github.com/blacktop/go-macho"
	"github.com/blacktop/go-macho/pkg/fixupchains"
	"github.com/blacktop/go-macho/task_support/fixture"
	"github.com/blacktop/go-macho/task_support/taskcheck"
	"github.com/blacktop/go-macho/types"
)

const (
	tcBase     uint64 = 0x100000000
	tcDataOff  uint64 = 0x1000 // __DATA file offset
	tcData2Off uint64 = 0x3000 // __DATA2 file offset
)

// Segment offsets of the chain slots inside __DATA. The category_t record at
// 0x800 owns its name/class slots; the chain jumps over its zero fields.
const (
	slotCatlist    uint64 = 0x100 // A: plain rebase -> category_t
	slotCategory   uint64 = 0x800 // B: plain rebase -> cstring (category name)
	slotClass      uint64 = 0x808 // C: external plain bind _OBJC_CLASS_$_Host
	slotAuthRebase uint64 = 0x900 // D: authenticated rebase
	slotSelfBind   uint64 = 0x908 // E: self plain bind, negative inline addend
	slotAuthBind   uint64 = 0x910 // F: authenticated bind
	slotNlCatlist  uint64 = 0x300 // unregistered plain pointer
	categoryVMOff  uint64 = 0x800 // category_t segment offset
	cstringVMOff   uint64 = 0x400 // cstring segment offset
)

func uleb(v uint64) []byte {
	var out []byte
	for {
		b := byte(v & 0x7f)
		v >>= 7
		if v == 0 {
			return append(out, b)
		}
		out = append(out, b|0x80)
	}
}

func sleb(v int64) []byte {
	var out []byte
	for {
		b := byte(v & 0x7f)
		v >>= 7
		if (v == 0 && b&0x40 == 0) || (v == -1 && b&0x40 != 0) {
			return append(out, b)
		}
		out = append(out, b|0x80)
	}
}

// tcPlainRebase encodes a legacy arm64e plain rebase slot. Every target here
// fits in the low 43 bits, so the high-8 target field is zero.
func tcPlainRebase(target, next uint64) uint64 {
	return (target & ((uint64(1) << 43) - 1)) | (next << 51)
}

func tcAuthRebase(targetOff, diversity, addrDiv, key, next uint64) uint64 {
	return (targetOff & 0xffffffff) |
		(diversity << 32) |
		(addrDiv << 48) |
		(key << 49) |
		(next << 51) |
		(1 << 63)
}

func tcPlainBind(ordinal uint64, addend int64, next uint64) uint64 {
	return ordinal |
		((uint64(addend) & 0x7ffff) << 32) |
		(next << 51) |
		(1 << 62)
}

func tcAuthBind(ordinal, diversity, addrDiv, key, next uint64) uint64 {
	return ordinal |
		(diversity << 32) |
		(addrDiv << 48) |
		(key << 49) |
		(next << 51) |
		(1 << 62) |
		(1 << 63)
}

// tcBindStream builds a threaded bind opcode stream with three ordinal
// templates and two THREADED APPLY walks: one in __DATA, a second in __DATA2
// reusing the same ordinal table.
func tcBindStream() []byte {
	var b []byte
	put := func(x ...byte) { b = append(b, x...) }

	// SET_SEGMENT_AND_OFFSET_ULEB: segment 1 (__DATA), offset 0x100.
	put(0x71)
	b = append(b, uleb(slotCatlist)...)
	// THREADED SET_BIND_ORDINAL_TABLE_SIZE_ULEB = 3. The sub-opcode lives in
	// the low nibble of 0xD0 and is immediately followed by the size ULEB.
	put(0xd0)
	b = append(b, uleb(3)...)

	// ordinal 0: external dylib 1, _OBJC_CLASS_$_Host, no addend.
	put(0x11) // SET_DYLIB_ORDINAL_IMM 1
	put(0x40) // SET_SYMBOL_TRAILING_FLAGS_IMM flags=0
	b = append(b, "_OBJC_CLASS_$_Host\x00"...)
	put(0x90) // DO_BIND -> ordinal table entry 0

	// ordinal 1: special ordinal SELF, _self_symbol, template addend +7.
	put(0x30) // SET_DYLIB_SPECIAL_IMM 0 (SELF)
	put(0x40)
	b = append(b, "_self_symbol\x00"...)
	put(0x60) // SET_ADDEND_SLEB
	b = append(b, sleb(7)...)
	put(0x90) // ordinal table entry 1

	// ordinal 2: external dylib 1, _auth_target, template addend +11.
	put(0x11)
	put(0x40)
	b = append(b, "_auth_target\x00"...)
	put(0x60)
	b = append(b, sleb(11)...)
	put(0x90) // ordinal table entry 2

	put(0xd1) // THREADED APPLY (__DATA chain)

	// Reuse the table from another segment: SET_SEGMENT 2 (__DATA2) offset 0.
	put(0x72)
	b = append(b, uleb(0)...)
	put(0xd1) // THREADED APPLY (__DATA2 chain)

	put(0x00) // BIND_OPCODE_DONE
	return b
}

func tcSegName(name string) [16]byte {
	var n [16]byte
	copy(n[:], name)
	return n
}

// tcImage builds the data-only threaded fixture image.
func tcImage() []byte {
	var (
		segSize    = binary.Size(types.Segment64{})
		sectSize   = binary.Size(types.Section64{})
		dySize     = binary.Size(types.DyldInfoCmd{})
		libSize    = uint32(40)
		bindOff    = uint32(0x4000)
		fileLength = 0x5000
	)

	data := make([]byte, fileLength)
	var h bytes.Buffer
	write := func(v any) {
		if err := binary.Write(&h, binary.LittleEndian, v); err != nil {
			panic(err)
		}
	}

	nCommands := uint32(5)
	sizeCommands := uint32(segSize + (segSize + 4*sectSize) + segSize + dySize + int(libSize))
	write(types.FileHeader{
		Magic: types.Magic64, CPU: types.CPUArm64, SubCPU: types.CPUSubtypeArm64E,
		Type: types.MH_DYLIB, NCommands: nCommands, SizeCommands: sizeCommands,
	})

	segment := func(name string, addr, off, filesz uint64, nsect uint32) {
		write(types.Segment64{
			LoadCmd: types.LC_SEGMENT_64,
			Len:     uint32(segSize) + nsect*uint32(sectSize),
			Addr:    addr, Memsz: 0x1000, Offset: off, Filesz: filesz, Nsect: nsect,
			Name: tcSegName(name),
		})
	}
	section := func(name string, segOff, size uint64) {
		s := types.Section64{Addr: tcBase + tcDataOff + segOff, Size: size, Offset: uint32(tcDataOff + segOff)}
		copy(s.Name[:], name)
		copy(s.Seg[:], "__DATA")
		write(s)
	}

	segment("__TEXT", tcBase, 0, 0x1000, 0)
	segment("__DATA", tcBase+tcDataOff, tcDataOff, 0x2000, 4)
	section("__objc_catlist", slotCatlist, 8)
	section("__objc_const", categoryVMOff, 0x100)
	section("__objc_nlcatlist", slotNlCatlist, 8)
	section("__cstring", cstringVMOff, 0x80)
	segment("__DATA2", tcBase+0x5000, tcData2Off, 0x1000, 0)

	bindStream := tcBindStream()
	write(types.DyldInfoCmd{
		LoadCmd: types.LC_DYLD_INFO_ONLY, Len: uint32(dySize),
		BindOff: bindOff, BindSize: uint32(len(bindStream)),
	})
	write(types.DylibCmd{LoadCmd: types.LC_LOAD_DYLIB, Len: libSize, NameOffset: 24})
	h.WriteString("/fixture/lib\x00")
	for h.Len()%8 != 0 {
		h.WriteByte(0)
	}

	copy(data, h.Bytes())
	copy(data[bindOff:], bindStream)

	set := func(segOff uint64, v uint64) {
		binary.LittleEndian.PutUint64(data[tcDataOff+segOff:], v)
	}
	categoryVM := tcBase + tcDataOff + categoryVMOff
	cstringVM := tcBase + tcDataOff + cstringVMOff
	// __DATA chain. A reaches the category_t, B/C are its name and class
	// fields, then the chain steps over the record's zero fields to D/E/F.
	set(slotCatlist, tcPlainRebase(categoryVM, 224))          // A -> category_t
	set(slotCategory, tcPlainRebase(cstringVM, 1))            // B -> cstring
	set(slotClass, tcPlainBind(0, 0, 31))                     // C external class
	set(slotAuthRebase, tcAuthRebase(0x500, 0x1234, 1, 2, 1)) // D auth rebase
	set(slotSelfBind, tcPlainBind(1, -5, 1))                  // E self bind, -5 inline
	set(slotAuthBind, tcAuthBind(2, 0x0ABCD, 0, 1, 0))        // F auth bind
	// Unregistered plain pointer (ordinary read), not part of any chain.
	set(slotNlCatlist, categoryVM)
	// category_t at 0x800: name field (0x800) and class field (0x808) are the
	// chain slots above; the remaining fields are zero and skipped by the chain.
	copy(data[tcDataOff+cstringVMOff:], "Extras\x00")

	// __DATA2 chain reusing the ordinal table (file offset 0x3000).
	set2 := func(segOff uint64, v uint64) {
		binary.LittleEndian.PutUint64(data[tcData2Off+segOff:], v)
	}
	set2(0x0, tcPlainBind(1, 3, 1))        // G self symbol, +3 inline
	set2(0x8, tcPlainRebase(cstringVM, 0)) // H plain rebase, chain end

	return data
}

func tcOpen(t *testing.T, data []byte) *macho.File {
	t.Helper()
	f, err := macho.NewFile(bytes.NewReader(data))
	if err != nil {
		t.Fatalf("NewFile: %v", err)
	}
	return f
}

func TestThreadedRecords(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		f := tcOpen(t, tcImage())

		// Rebases first, then binds: both streams are parsed together once.
		rebases, err := f.GetRebaseInfo()
		c.Check(err == nil, "GetRebaseInfo error: %v", err)
		binds, err := f.GetBindInfo()
		c.Check(err == nil, "GetBindInfo error: %v", err)
		c.Check(len(rebases) == 4, "want 4 threaded rebases, got %d", len(rebases))
		c.Check(len(binds) == 4, "want 4 threaded binds, got %d", len(binds))

		// Repeated reads must not grow the record sets.
		rebases2, _ := f.GetRebaseInfo()
		binds2, _ := f.GetBindInfo()
		c.Check(len(rebases2) == len(rebases), "rebase count changed on re-read: %d vs %d", len(rebases2), len(rebases))
		c.Check(len(binds2) == len(binds), "bind count changed on re-read: %d vs %d", len(binds2), len(binds))

		// Plain rebase A: source slot coordinates, decoded target, no faked auth.
		var plainRebase *types.Rebase
		for i := range rebases {
			if rebases[i].Start+rebases[i].Offset == tcBase+tcDataOff+slotCatlist {
				plainRebase = &rebases[i]
			}
		}
		c.Check(plainRebase != nil, "missing plain rebase at catlist slot")
		if plainRebase != nil {
			plainTarget := tcBase + tcDataOff + categoryVMOff
			c.Check(plainRebase.Segment == "__DATA", "plain rebase segment = %q", plainRebase.Segment)
			c.Check(plainRebase.Section == "__objc_catlist", "plain rebase section = %q", plainRebase.Section)
			c.Check(plainRebase.Value == tcPlainRebase(plainTarget, 224), "Value keeps raw slot bits")
			c.Check(plainRebase.Threaded != nil, "plain rebase missing Threaded info")
			if plainRebase.Threaded != nil {
				c.Check(plainRebase.Threaded.Target == plainTarget, "plain rebase target = %#x", plainRebase.Threaded.Target)
				c.Check(plainRebase.Threaded.Ordinal == 0, "rebase ordinal must be 0, got %d", plainRebase.Threaded.Ordinal)
				c.Check(!plainRebase.Threaded.Authenticated, "plain rebase must not report auth")
				c.Check(plainRebase.Threaded.Key == 0 && plainRebase.Threaded.Diversity == 0,
					"plain rebase must not fabricate auth provenance")
			}
		}

		// Authenticated rebase D: image-base-relative target and auth source.
		var authRebase *types.Rebase
		for i := range rebases {
			if rebases[i].Start+rebases[i].Offset == tcBase+tcDataOff+slotAuthRebase {
				authRebase = &rebases[i]
			}
		}
		c.Check(authRebase != nil, "missing authenticated rebase")
		if authRebase != nil {
			c.Check(authRebase.Value == tcAuthRebase(0x500, 0x1234, 1, 2, 1), "auth rebase Value keeps raw bits")
			c.Check(authRebase.Threaded != nil, "auth rebase missing Threaded info")
			if authRebase.Threaded != nil {
				c.Check(authRebase.Threaded.Authenticated, "auth rebase must report Authenticated")
				c.Check(authRebase.Threaded.Target == tcBase+0x500, "auth rebase target = %#x", authRebase.Threaded.Target)
				c.Check(authRebase.Threaded.Key == 2, "auth rebase key = %d", authRebase.Threaded.Key)
				c.Check(authRebase.Threaded.Diversity == 0x1234, "auth rebase diversity = %#x", authRebase.Threaded.Diversity)
				c.Check(authRebase.Threaded.AddressDiversity, "auth rebase address diversity")
			}
		}

		// Binds: slot coordinates come from APPLY, not the ordinal template.
		var extBind *types.Bind
		var selfBind *types.Bind
		var authBind *types.Bind
		var reusedBind *types.Bind
		for i := range binds {
			addr := binds[i].Start + binds[i].SegOffset
			switch addr {
			case tcBase + tcDataOff + slotClass:
				extBind = &binds[i]
			case tcBase + tcDataOff + slotSelfBind:
				selfBind = &binds[i]
			case tcBase + tcDataOff + slotAuthBind:
				authBind = &binds[i]
			case tcBase + 0x5000:
				reusedBind = &binds[i]
			}
		}
		c.Check(extBind != nil && selfBind != nil && authBind != nil && reusedBind != nil,
			"missing bind records (ext=%v self=%v auth=%v reused=%v)",
			extBind != nil, selfBind != nil, authBind != nil, reusedBind != nil)
		if extBind != nil {
			c.Check(extBind.Name == "_OBJC_CLASS_$_Host", "external bind name = %q", extBind.Name)
			c.Check(extBind.Dylib == "lib", "external bind dylib = %q", extBind.Dylib)
			c.Check(extBind.Segment == "__DATA", "bind segment resolved from APPLY slot, got %q", extBind.Segment)
			c.Check(extBind.Offset() == tcDataOff+slotClass, "bind file offset = %#x", extBind.Offset())
			c.Check(extBind.Value == tcPlainBind(0, 0, 31), "bind Value keeps raw slot bits")
			c.Check(extBind.Threaded != nil && extBind.Threaded.Ordinal == 0, "bind ordinal 0")
			c.Check(extBind.Addend == 0, "external bind addend = %d", extBind.Addend)
		}
		if selfBind != nil {
			// template +7 plus signed 19-bit slot addend -5 => +2.
			c.Check(selfBind.Addend == 2, "self bind combined addend = %d, want 2", selfBind.Addend)
			c.Check(selfBind.Dylib == "this-image", "self bind dylib = %q", selfBind.Dylib)
			c.Check(selfBind.Threaded != nil && selfBind.Threaded.Ordinal == 1, "self bind ordinal 1")
		}
		if authBind != nil {
			// Authenticated bind ignores inline addend; template +11 stands.
			c.Check(authBind.Addend == 11, "auth bind keeps template addend, got %d", authBind.Addend)
			c.Check(authBind.Threaded != nil && authBind.Threaded.Authenticated, "auth bind flag")
			if authBind.Threaded != nil {
				c.Check(authBind.Threaded.Key == 1, "auth bind key = %d", authBind.Threaded.Key)
				c.Check(authBind.Threaded.Diversity == 0x0ABCD, "auth bind diversity = %#x", authBind.Threaded.Diversity)
				c.Check(!authBind.Threaded.AddressDiversity, "auth bind addr diversity false")
				c.Check(authBind.Threaded.Ordinal == 2, "auth bind ordinal = %d", authBind.Threaded.Ordinal)
			}
		}
		if reusedBind != nil {
			// Same ordinal-1 symbol applied in __DATA2 with a positive slot addend.
			c.Check(reusedBind.Segment == "__DATA2", "reused bind segment = %q", reusedBind.Segment)
			c.Check(reusedBind.Start == tcBase+0x5000, "reused bind segment start = %#x", reusedBind.Start)
			c.Check(reusedBind.Name == "_self_symbol", "reused bind symbol = %q", reusedBind.Name)
			c.Check(reusedBind.Addend == 10, "reused bind addend = %d, want 10 (7+3)", reusedBind.Addend)
		}

		// next advances eight bytes per unit: B is 0x700 after A (a 224-slot
		// jump over the category record), then each remaining slot is eight
		// bytes on.
		c.Check(rebases[0].Start+rebases[0].Offset == tcBase+tcDataOff+slotCatlist, "first chain slot")
		c.Check(rebases[1].Start+rebases[1].Offset == tcBase+tcDataOff+slotCategory, "second chain slot +0x700")

		// Truncated chain data must return an error, not a partial walk.
		truncated := tcImage()[:tcData2Off+8] // __DATA2 second slot unreadable
		tf := tcOpen(t, truncated)
		if _, err := tf.GetRebaseInfo(); err == nil {
			c.Check(false, "expected error reading truncated threaded chain")
		} else {
			c.Check(true, "")
		}

		// An out-of-range bind ordinal is rejected.
		bad := tcImage()
		binary.LittleEndian.PutUint64(bad[tcDataOff+slotAuthBind:], tcPlainBind(99, 0, 0))
		bf := tcOpen(t, bad)
		if _, err := bf.GetBindInfo(); err == nil {
			c.Check(false, "expected error for out-of-range bind ordinal")
		} else {
			c.Check(true, "")
		}
	})
}

func TestThreadedConsumers(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		data := tcImage()
		f := tcOpen(t, data)
		// Local definition for the self ordinal.
		f.Symtab = &macho.Symtab{Syms: []macho.Symbol{{
			Name: "_self_symbol", Type: types.N_SECT | types.N_EXT, Value: tcBase + 0x3000,
		}}}

		categoryVM := tcBase + tcDataOff + categoryVMOff
		cstringVM := tcBase + tcDataOff + cstringVMOff
		// Rebase slots read back as their decoded target VM address.
		got, err := f.GetSlidPointerAtAddress(tcBase + tcDataOff + slotCatlist)
		c.Check(err == nil && got == categoryVM, "catlist rebase read = %#x, %v", got, err)
		got, err = f.GetSlidPointerAtAddress(tcBase + tcDataOff + slotCategory)
		c.Check(err == nil && got == cstringVM, "name rebase read = %#x, %v", got, err)
		got, err = f.GetSlidPointerAtAddress(tcBase + tcDataOff + slotAuthRebase)
		c.Check(err == nil && got == tcBase+0x500, "auth rebase read = %#x, %v", got, err)

		// External bind keeps the raw slot value.
		classSlot := tcBase + tcDataOff + slotClass
		got, err = f.GetSlidPointerAtAddress(classSlot)
		c.Check(err == nil && got == tcPlainBind(0, 0, 31), "external bind keeps raw value, got %#x", got)

		// Self bind resolves through the local symbol plus combined addend.
		got, err = f.GetSlidPointerAtAddress(tcBase + tcDataOff + slotSelfBind)
		c.Check(err == nil && got == tcBase+0x3000+2, "self bind read = %#x, %v", got, err)

		// Legacy GetBindName is keyed by the slot VM address.
		name, err := f.GetBindName(classSlot)
		c.Check(err == nil && name == "_OBJC_CLASS_$_Host", "GetBindName = %q, %v", name, err)

		// An unregistered plain pointer is read ordinarily.
		got, err = f.GetSlidPointerAtAddress(tcBase + tcDataOff + slotNlCatlist)
		c.Check(err == nil && got == categoryVM, "unregistered plain pointer = %#x, %v", got, err)

		// Category metadata: external Host class and local category name.
		cats, err := f.GetObjCCategories()
		c.Check(err == nil && len(cats) == 1, "GetObjCCategories = %d, %v", len(cats), err)
		if len(cats) == 1 {
			c.Check(cats[0].Name == "Extras", "category name = %q", cats[0].Name)
			c.Check(cats[0].Class != nil && cats[0].Class.Name == "Host",
				"category class = %+v", cats[0].Class)
		}

		nlCats, err := f.GetObjCNonLazyCategories()
		c.Check(err == nil && len(nlCats) == 1, "GetObjCNonLazyCategories = %d, %v", len(nlCats), err)
		if len(nlCats) == 1 {
			c.Check(nlCats[0].Name == "Extras", "non-lazy category name = %q", nlCats[0].Name)
			c.Check(nlCats[0].Class != nil && nlCats[0].Class.Name == "Host",
				"non-lazy category class = %+v", nlCats[0].Class)
		}

		// The supplied small legacy fixture must resolve the same way.
		ff := tcOpen(t, fixture.Image(true))
		fc, err := ff.GetObjCCategories()
		c.Check(err == nil && len(fc) == 1, "fixture categories = %d, %v", len(fc), err)
		if len(fc) == 1 {
			c.Check(fc[0].Name == "Extras", "fixture category name = %q", fc[0].Name)
			c.Check(fc[0].Class != nil && fc[0].Class.Name == "Host", "fixture class = %+v", fc[0].Class)
		}
	})
}

func TestThreadedCompatibility(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// Reversed call order: address read first, then the info streams.
		f := tcOpen(t, tcImage())
		got, err := f.GetSlidPointerAtAddress(tcBase + tcDataOff + slotCatlist)
		c.Check(err == nil && got == tcBase+tcDataOff+categoryVMOff,
			"address-first rebase read = %#x, %v", got, err)
		rebases, err := f.GetRebaseInfo()
		c.Check(err == nil && len(rebases) == 4, "address-first rebases = %d, %v", len(rebases), err)
		binds, err := f.GetBindInfo()
		c.Check(err == nil && len(binds) == 4, "address-first binds = %d, %v", len(binds), err)
		// Repeated reads after the cache is warm stay stable.
		rebasesAgain, _ := f.GetRebaseInfo()
		bindsAgain, _ := f.GetBindInfo()
		c.Check(len(rebasesAgain) == 4 && len(bindsAgain) == 4, "warm re-read changed counts")

		// Classic dyld-info rebase stream (no threaded opcodes) still works.
		plain := tcOpen(t, fixture.Image(false))
		pr, err := plain.GetRebaseInfo()
		c.Check(err == nil && len(pr) == 1, "classic rebases = %d, %v", len(pr), err)
		if len(pr) == 1 {
			c.Check(pr[0].Start+pr[0].Offset == fixture.Base+0x1100, "classic rebase slot = %#x", pr[0].Start+pr[0].Offset)
			c.Check(pr[0].Threaded == nil, "classic rebase must not carry Threaded info")
		}

		// Chained fixups images keep their own decoding path.
		chainedData := chainedPointerImage(t, fixupchains.DYLD_CHAINED_PTR_64_OFFSET)
		cf := tcOpen(t, chainedData)
		c.Check(cf.HasDyldChainedFixups(), "chained image still reports chained fixups")
		cgot, err := cf.GetSlidPointerAtAddress(chainedVMBase + 0x1100)
		c.Check(err == nil && cgot == chainedVMBase+0x1200, "chained rebase read = %#x, %v", cgot, err)

		// A custom pointer converter keeps precedence over image fixups.
		custom, err := macho.NewFile(bytes.NewReader(chainedData), macho.FileConfig{
			VMAddrConverter: types.VMAddrConverter{
				Converter: func(value uint64) uint64 { return value + 0x1000 },
			},
		})
		c.Check(err == nil, "custom converter open: %v", err)
		c.Check(custom.SlidePointer(0x1200) == 0x2200, "custom converter SlidePointer = %#x", custom.SlidePointer(0x1200))

		// GetBindName on a non-bind slot still reports an error.
		if _, err := f.GetBindName(tcBase + tcDataOff + slotNlCatlist); err == nil {
			c.Check(false, "expected GetBindName error for a non-bind slot")
		} else {
			c.Check(true, "")
		}
	})
}
