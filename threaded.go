package macho

// Legacy arm64e THREADED fixup chains, carried in an LC_DYLD_INFO_ONLY bind
// opcode stream (BIND_OPCODE_THREADED) when the image has no
// LC_DYLD_CHAINED_FIXUPS. Everything here only interprets file bytes: it never
// loads dependent dylibs, executes the image, or computes/verifies PAC.

import (
	"bytes"
	"encoding/binary"
	"fmt"

	"github.com/blacktop/go-macho/types"
)

// Slot layout for the legacy arm64e threaded format (matches the arm64e
// chained-pointer bit fields, but walks are driven by BIND_OPCODE_THREADED).
const (
	threadedBindBit                uint64 = 1 << 62 // 0 => rebase, 1 => bind
	threadedAuthBit                uint64 = 1 << 63 // 1 => authenticated encoding
	threadedNextFieldMask          uint64 = 0x7FF
	threadedNextFieldShift                = 51
	threadedOrdinalMask            uint64 = 0xFFFF
	threadedPlainBindAddendMask    uint64 = 0x7FFFF // 19 signed bits at offset 32
	threadedPlainBindAddendSign    uint64 = 1 << 18
	threadedAuthDiversityShift            = 32
	threadedAuthAddrDivBit         uint64 = 1 << 48
	threadedAuthKeyMask            uint64 = 0x3
	threadedAuthKeyShift                  = 49
	threadedRebaseLow43Mask        uint64 = (1 << 43) - 1
	threadedRebaseHigh8Mask        uint64 = 0xFF
	threadedRebaseHigh8Shift              = 43
	threadedRebaseHigh8TargetShift        = 56
	threadedAuthRebaseTargetMask   uint64 = 0xFFFFFFFF
)

// threadedNext decodes the chain delta, measured in pointer-sized (8-byte)
// slots. The delta advances by eight bytes per unit regardless of whether the
// slot is plain or authenticated.
func threadedNext(raw uint64) uint64 {
	return (raw >> threadedNextFieldShift) & threadedNextFieldMask
}

// threadedSigned19 sign-extends the 19-bit addend carried by a plain bind slot.
func threadedSigned19(raw uint64) int64 {
	addend := (raw >> 32) & threadedPlainBindAddendMask
	if addend&threadedPlainBindAddendSign != 0 {
		addend |= ^threadedPlainBindAddendMask
	}
	return int64(addend)
}

// decodeThreadedAuth extracts the authentication provenance bits. It does not
// authenticate anything: the fields are reported as encoded in the slot.
func decodeThreadedAuth(raw uint64) (key uint8, diversity uint16, addressDiversity bool) {
	key = uint8((raw >> threadedAuthKeyShift) & threadedAuthKeyMask)
	diversity = uint16((raw >> threadedAuthDiversityShift) & 0xFFFF)
	addressDiversity = raw&threadedAuthAddrDivBit != 0
	return key, diversity, addressDiversity
}

// decodeThreadedRebaseTarget interprets a rebase slot's target. Plain slots use
// the legacy arm64e target encoding (low 43 bits plus a high-8 field holding
// target bits 56..63); authenticated slots carry a 32-bit offset relative to
// the image base.
func (f *File) decodeThreadedRebaseTarget(raw uint64, authenticated bool) uint64 {
	if authenticated {
		return f.GetBaseAddress() + (raw & threadedAuthRebaseTargetMask)
	}
	low := raw & threadedRebaseLow43Mask
	high8 := (raw >> threadedRebaseHigh8Shift) & threadedRebaseHigh8Mask
	return (high8 << threadedRebaseHigh8TargetShift) | low
}

// readThreadedSlot reads one 8-byte chain slot from a segment-relative offset,
// without disturbing the shared reader's seek position. A short or
// out-of-segment read returns an error so truncated chains are reported rather
// than silently stopped.
func (f *File) readThreadedSlot(seg *Segment, segOffset uint64) (uint64, error) {
	if segOffset+8 > seg.Filesz {
		return 0, fmt.Errorf("threaded chain slot at %s+%#x exceeds segment file size %#x",
			seg.Name, segOffset, seg.Filesz)
	}
	var buf [8]byte
	fileOffset := int64(seg.Offset + segOffset)
	n, err := f.cr.ReadAt(buf[:], fileOffset)
	if err != nil {
		return 0, fmt.Errorf("failed to read threaded chain slot at %#x: %w", fileOffset, err)
	}
	if n != 8 {
		return 0, fmt.Errorf("short read of threaded chain slot at %#x: got %d bytes", fileOffset, n)
	}
	return binary.LittleEndian.Uint64(buf[:]), nil
}

// threadedSection names the section covering a segment-relative slot, or "".
func (f *File) threadedSection(seg *Segment, segOffset uint64) string {
	if sec := f.FindSectionForVMAddr(seg.Addr + segOffset); sec != nil {
		return sec.Name
	}
	return ""
}

// applyThreadedChain walks one THREADED APPLY chain starting at the bind
// stream's current segment and segment offset. The ordinal table supplies only
// symbol/dylib/flags/addend templates; every emitted record's segment, section,
// VM address and file position come from the slot being applied.
func (f *File) applyThreadedChain(
	ordinalTable []types.Bind,
	kind types.BindKind,
	segmentName string,
	segOffset uint64,
) (binds types.Binds, rebases []types.Rebase, err error) {
	seg := f.Segment(segmentName)
	if seg == nil {
		return nil, nil, fmt.Errorf("threaded APPLY references unknown segment %q", segmentName)
	}

	for {
		raw, readErr := f.readThreadedSlot(seg, segOffset)
		if readErr != nil {
			return nil, nil, readErr
		}

		slotVMAddr := seg.Addr + segOffset
		section := f.threadedSection(seg, segOffset)
		authenticated := raw&threadedAuthBit != 0

		if raw&threadedBindBit != 0 { // bind slot
			ordinal := raw & threadedOrdinalMask
			if ordinal >= uint64(len(ordinalTable)) {
				return nil, nil, fmt.Errorf(
					"threaded bind ordinal %d at %#x exceeds ordinal table size %d",
					ordinal, slotVMAddr, len(ordinalTable))
			}
			template := ordinalTable[ordinal]

			info := &types.ThreadedPointerInfo{
				Ordinal:       ordinal,
				Authenticated: authenticated,
			}
			addend := template.Addend
			bindType := uint8(types.BIND_TYPE_THREADED_BIND)
			if authenticated {
				info.Key, info.Diversity, info.AddressDiversity = decodeThreadedAuth(raw)
				// Authenticated binds carry no inline addend; the template addend stands.
			} else {
				// Plain binds add the slot's signed 19-bit addend to the template addend.
				addend += threadedSigned19(raw)
			}

			binds = append(binds, types.Bind{
				Name:      template.Name,
				Type:      bindType,
				Kind:      kind,
				Flags:     template.Flags,
				Addend:    addend,
				Segment:   seg.Name,
				SegStart:  seg.Offset,
				SegOffset: segOffset,
				Section:   section,
				Start:     seg.Addr,
				Dylib:     template.Dylib,
				Value:     raw,
				Threaded:  info,
			})
		} else { // rebase slot
			target := f.decodeThreadedRebaseTarget(raw, authenticated)
			info := &types.ThreadedPointerInfo{
				Target:        target,
				Authenticated: authenticated,
			}
			if authenticated {
				info.Key, info.Diversity, info.AddressDiversity = decodeThreadedAuth(raw)
			}
			rebases = append(rebases, types.Rebase{
				Type:     types.REBASE_TYPE_POINTER,
				Segment:  seg.Name,
				Section:  section,
				Start:    seg.Addr,
				Offset:   segOffset,
				Value:    raw,
				Threaded: info,
			})
		}

		next := threadedNext(raw)
		if next == 0 {
			return binds, rebases, nil
		}
		segOffset += next * f.pointerSize()
	}
}

// parseDyldInfoStreams parses the LC_DYLD_INFO(_ONLY) rebase and bind streams
// once, caching both results. A legacy threaded bind stream yields bind and
// rebase records from the same walk. Repeated calls never append duplicates.
func (f *File) parseDyldInfoStreams() error {
	if f.dyldInfoStreamsDone {
		return nil
	}

	var dinfo *types.DyldInfoCmd
	switch {
	case f.DyldInfo() != nil:
		dinfo = &f.DyldInfo().DyldInfoCmd
	case f.DyldInfoOnly() != nil:
		dinfo = &f.DyldInfoOnly().DyldInfoCmd
	default:
		return ErrMachODyldInfoNotFound
	}

	// Accumulate into locals so a failed parse never leaves a partial,
	// non-nil cache that later calls would return without an error.
	var allBinds types.Binds
	var allRebases []types.Rebase

	if dinfo.RebaseSize > 0 {
		dat := make([]byte, dinfo.RebaseSize)
		if _, err := f.cr.ReadAt(dat, int64(dinfo.RebaseOff)); err != nil {
			return fmt.Errorf("failed to read rebase info: %v", err)
		}
		rebases, err := f.parseRebase(bytes.NewReader(dat))
		if err != nil {
			return err
		}
		allRebases = append(allRebases, rebases...)
	}

	for _, stream := range []struct {
		off, size uint32
		kind      types.BindKind
	}{
		{dinfo.BindOff, dinfo.BindSize, types.BIND_KIND},
		{dinfo.WeakBindOff, dinfo.WeakBindSize, types.WEAK_KIND},
		{dinfo.LazyBindOff, dinfo.LazyBindSize, types.LAZY_KIND},
	} {
		if stream.size == 0 {
			continue
		}
		dat := make([]byte, stream.size)
		if _, err := f.cr.ReadAt(dat, int64(stream.off)); err != nil {
			return fmt.Errorf("failed to read bind info: %v", err)
		}
		binds, threadedRebases, err := f.parseBinds(bytes.NewReader(dat), stream.kind)
		if err != nil {
			return err
		}
		allBinds = append(allBinds, binds...)
		allRebases = append(allRebases, threadedRebases...)
	}

	f.binds = allBinds
	f.rebases = allRebases
	f.rebasesDone = true
	f.dyldInfoStreamsDone = true
	return nil
}
