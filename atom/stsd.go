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
	// EntryCount is the number of sample descriptions in the box.
	EntryCount uint32
	// Entries holds every sample description in file order. Description
	// indices used by callers are 1-based positions into this slice.
	Entries []*SampleEntry
	// Avc1 keeps the first AVC sample description for backward compatibility.
	Avc1 *Avc1Box
}

// SampleEntry is one entry of a sample description box. Only ordinary avc1
// video entries are understood; other entry types are recorded as Unknown.
type SampleEntry struct {
	*Box
	Type string
	// Avc1 is set for avc1 entries.
	Avc1 *Avc1Box
}

func (b *StsdBox) parse() error {
	data := b.ReadBoxData()
	b.Version = data[0]
	b.Flags = binary.BigEndian.Uint32(data[0:4])
	if len(data) >= 8 {
		b.EntryCount = binary.BigEndian.Uint32(data[4:8])
	}

	// Sample entries start after the 8-byte version/flags/entry-count header.
	boxes := readBoxes(b.Reader, b.Start+BoxHeaderSize+8, b.Size-BoxHeaderSize-8)

	for _, box := range boxes {
		entry := &SampleEntry{Box: box, Type: box.Name}
		switch box.Name {
		case "avc1":
			avc1 := &Avc1Box{Box: box}
			if err := avc1.parse(); err != nil {
				return err
			}
			entry.Avc1 = avc1
			if b.Avc1 == nil {
				b.Avc1 = avc1
			}
		}
		b.Entries = append(b.Entries, entry)
	}
	return nil
}
