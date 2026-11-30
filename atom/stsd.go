package atom

import (
	"encoding/binary"
)

// StsdBox - Sample Description Box
// Box Type: stsd
// Container: Sample Table Box (stbl)
// Mandatory: Yes
// Quantity: Exactly one.
type StsdBox struct {
	*Box
	Version byte
	Flags   uint32
	// EntryCount is the declared number of sample descriptions.
	EntryCount uint32
	// Entries holds every sample description in table order. Description
	// indices used by the reader are 1-based, so entry N is Entries[N-1].
	Entries []*SampleEntry

	// Avc1 retains the previous single-entry behaviour for existing
	// callers: it points at the last parsed avc1 description, if any.
	Avc1 *Avc1Box
}

// SampleEntry is one entry of the sample description table.
type SampleEntry struct {
	*Box
	// Type is the box type of the entry, e.g. "avc1".
	Type string
}

func (b *StsdBox) parse() error {
	data := b.ReadBoxData()
	b.Version = data[0]
	b.Flags = binary.BigEndian.Uint32(data[0:4])
	if len(data) >= 8 {
		b.EntryCount = binary.BigEndian.Uint32(data[4:8])
	}

	boxes := readBoxes(b.Reader, b.Start+BoxHeaderSize+8, b.Size-BoxHeaderSize) // Skip extra 8 bytes.

	for _, box := range boxes {
		b.Entries = append(b.Entries, &SampleEntry{Box: box, Type: box.Name})
		switch box.Name {
		case "avc1":
			b.Avc1 = &Avc1Box{Box: box}
			b.Avc1.parse()
		}
	}
	return nil
}
