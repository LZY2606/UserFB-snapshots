package db

// cellPayload represents the payload part of a cell. If overflow is non-zero the
// cellPayload field will be truncated. Use addOverflow() to get a full payload.
type cellPayload struct {
	Length   int64
	Payload  []byte
	Overflow int
}

// maxOverflowSteps is a hard ceiling on the number of overflow pages visited
// for a single cell. No well-formed database comes near it; it only stops
// corrupted chains from looping without end.
const maxOverflowSteps = 2000000

// addOverflow loads any overflow pages and returns the complete payload.
// It never panics on malformed input: truncated chains, loops, out of range
// pages and implausible declared lengths all result in ErrCorrupted.
func addOverflow(db *Database, pl cellPayload) ([]byte, error) {
	if pl.Length < 0 || pl.Length > int64(maxInt) {
		return nil, ErrCorrupted
	}
	length := int(pl.Length)

	if pl.Overflow == 0 {
		if length > len(pl.Payload) {
			// declared more bytes than are actually present
			return nil, ErrCorrupted
		}
		return pl.Payload[:length], nil
	}

	inPage := len(pl.Payload)
	if length <= inPage {
		// an overflow pointer is set while nothing needs overflowing
		return nil, ErrCorrupted
	}

	// Refuse payloads which could not possibly fit in this file, before
	// allocating anything or following the chain.
	pageSize := int64(db.header.PageSize)
	pagesInFile := db.l.size() / pageSize
	maxPossible := int64(inPage) + pagesInFile*(pageSize-4)
	if pl.Length > maxPossible {
		return nil, ErrCorrupted
	}

	// One exact-size allocation, instead of repeatedly appending and copying
	// ever larger slices.
	out := make([]byte, length)
	copy(out, pl.Payload)
	filled := inPage

	next := pl.Overflow
	seen := make(map[int]struct{})
	for step := 0; step < maxOverflowSteps; step++ {
		if next <= 0 {
			return nil, ErrCorrupted // truncated chain
		}
		if _, ok := seen[next]; ok {
			return nil, ErrCorrupted // overflow chain loops
		}
		seen[next] = struct{}{}

		buf, err := db.l.scratchPage(next, db.header.PageSize)
		if err != nil {
			return nil, err
		}
		child := int(uint32(buf[0])<<24 | uint32(buf[1])<<16 |
			uint32(buf[2])<<8 | uint32(buf[3]))
		part := buf[4:]
		need := length - filled
		if len(part) > need {
			part = part[:need]
		}
		copy(out[filled:], part)
		filled += len(part)
		db.l.releasePage(buf)

		if filled >= length {
			// This is the last overflow page of the cell, so it has to
			// terminate the chain. A non-zero pointer means the chain loops
			// or runs on past the declared payload length.
			if child != 0 {
				return nil, ErrCorrupted
			}
			return out, nil
		}
		next = child
	}
	return nil, ErrCorrupted
}
