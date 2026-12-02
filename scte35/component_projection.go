/*
MIT License

Copyright 2016 Comcast Cable Communications Management, LLC

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/

package scte35

import (
	"errors"
	"fmt"

	"github.com/Comcast/gots/v3/psi"
)

// ErrComponentTagMappingConflict is returned when a ComponentTagMapping is
// built with two distinct source component tags assigned to the same output
// tag.
var ErrComponentTagMappingConflict = errors.New("scte35: component tag mapping assigns the same output tag to two source tags")

// ComponentTagMapping is the source component_tag to output component_tag
// projection used when a program is condensed (for example a commentary
// track removed) and the remaining component tags are renumbered.
//
// A source tag that is absent from the mapping denotes a component that has
// been removed: component entries carrying that tag are filtered out of
// component-level splice_insert commands and segmentation descriptors using
// the same mapping.
//
// Membership is reported explicitly by Map, so the zero tag value 0x00 is a
// valid destination and can never be confused with an unmapped source. The
// mapping is injective on retained sources: two source tags may not be
// compressed onto one output tag (see NewComponentTagMapping).
type ComponentTagMapping struct {
	tags map[byte]byte
}

// NewComponentTagMapping constructs a ComponentTagMapping from source to
// output tag pairs. It returns an error wrapping
// ErrComponentTagMappingConflict if two distinct source tags map to the
// same output tag. A nil or empty map is valid and projects every component
// tag away.
func NewComponentTagMapping(sourceToOutput map[byte]byte) (ComponentTagMapping, error) {
	mapping := ComponentTagMapping{tags: make(map[byte]byte, len(sourceToOutput))}
	outputOwner := make(map[byte]byte, len(sourceToOutput))
	for source, output := range sourceToOutput {
		if owner, exists := outputOwner[output]; exists && owner != source {
			return ComponentTagMapping{}, fmt.Errorf("%w: source tags 0x%02x and 0x%02x both map to output tag 0x%02x",
				ErrComponentTagMappingConflict, owner, source, output)
		}
		outputOwner[output] = source
		mapping.tags[source] = output
	}
	return mapping, nil
}

// Map returns the output tag for source and retained=true when the source
// component survives the projection. When retained is false the source
// component was removed and its entries must be filtered.
func (m ComponentTagMapping) Map(source byte) (output byte, retained bool) {
	if m.tags == nil {
		return 0, false
	}
	output, retained = m.tags[source]
	return output, retained
}

// Len returns the number of source tags retained by the mapping.
func (m ComponentTagMapping) Len() int {
	return len(m.tags)
}

// ComponentProjection is the outcome of projecting one SCTE-35 section
// through a ComponentTagMapping.
type ComponentProjection struct {
	// Forward reports whether the projected section should be forwarded.
	// It is false when a component-level splice_insert command had no
	// components left after filtering: the section belongs only to removed
	// components and the whole section must be omitted. When Forward is
	// true, Signal and the encoded bytes describe the rewritten section.
	Forward bool

	// Signal is an independent, rewritten copy of the parsed input signal.
	// It is nil when Forward is false. The input signal is never modified.
	Signal SCTE35

	// SectionBytes is the re-encoded section starting at table_id 0xFC
	// (the bytes covered by section_length and CRC_32), produced through
	// the standard UpdateData write path. Lengths, pts_adjustment and CRC
	// are recomputed for the rewritten content.
	SectionBytes []byte

	// WireBytes is SectionBytes prefixed with the original pointer-field
	// bytes, so it can be passed directly to NewSCTE35 or placed back into
	// a TS payload. It is nil for projections produced from an already
	// parsed signal via ProjectSCTE35.
	WireBytes []byte
}

// ProjectComponentSection parses raw SCTE-35 section bytes in the same shape
// accepted by NewSCTE35 (a leading pointer field followed by the section)
// and projects every component tag through mapping. The input bytes are not
// modified. The returned Signal is a deep copy encoded through the existing
// read/write path.
//
// Only legal plaintext splice_insert and time_signal sections are in scope;
// encrypted sections and unsupported command types are rejected by
// NewSCTE35 as before. Media packets and program tables are never touched.
func ProjectComponentSection(raw []byte, mapping ComponentTagMapping) (*ComponentProjection, error) {
	input, err := NewSCTE35(raw)
	if err != nil {
		return nil, err
	}
	projection, err := ProjectSCTE35(input, mapping)
	if err != nil {
		return nil, err
	}
	if projection.Forward {
		// Preserve the original pointer field (pointer byte plus any
		// stuffing) so the rewritten section stays in the same wire shape.
		prefixLen := 1 + int(psi.PointerField(raw))
		prefix := make([]byte, prefixLen)
		copy(prefix, raw[:prefixLen])
		projection.WireBytes = append(prefix, projection.SectionBytes...)
	}
	return projection, nil
}

// ProjectSCTE35 projects an already parsed SCTE35 signal through mapping
// without mutating it. The projection rules are:
//
//   - A component-level splice_insert (program_splice_flag unset, not
//     canceled) has its components filtered and tag-remapped in order; each
//     retained component keeps its splice_time. If no component remains the
//     whole section is reported as not forwardable.
//   - Component-level segmentation descriptors (program_segmentation_flag
//     unset, not canceled) are filtered and remapped with the same mapping;
//     each retained component offset keeps its pts_offset and order. A
//     descriptor left without components is omitted by itself.
//   - Program-level splice_insert commands, cancel messages, program-level
//     and canceled descriptors, recognized UPIDs/MIDs and unknown
//     descriptor bytes keep their original semantics and bytes.
//   - A time_signal command is never dropped: even when its last component
//     descriptor is removed, the bare time_signal section is forwarded.
func ProjectSCTE35(input SCTE35, mapping ComponentTagMapping) (*ComponentProjection, error) {
	source, ok := input.(*scte35)
	if !ok {
		return nil, fmt.Errorf("scte35: cannot project SCTE35 implementation of type %T", input)
	}
	projected := cloneSCTE35ForProjection(source)
	if projected.applyComponentProjection(mapping) {
		return &ComponentProjection{Forward: false}, nil
	}
	section := projected.UpdateData()
	return &ComponentProjection{
		Forward:      true,
		Signal:       projected,
		SectionBytes: append([]byte(nil), section...),
	}, nil
}

// cloneSCTE35ForProjection returns a deep copy of source that shares no
// mutable slices or nested structures with the original, so projection and
// re-encoding never leave partial changes on the input object.
func cloneSCTE35ForProjection(source *scte35) *scte35 {
	clone := &scte35{
		tableHeader:          source.tableHeader,
		protocolVersion:      source.protocolVersion,
		encryptedPacket:      source.encryptedPacket,
		encryptionAlgorithm:  source.encryptionAlgorithm,
		pts:                  source.pts,
		cwIndex:              source.cwIndex,
		tier:                 source.tier,
		spliceCommandLength:  source.spliceCommandLength,
		commandType:          source.commandType,
		crc32:                source.crc32,
		alignmentStuffing:    source.alignmentStuffing,
		otherDescriptorBytes: append([]byte(nil), source.otherDescriptorBytes...),
	}

	switch command := source.commandInfo.(type) {
	case *spliceInsert:
		commandClone := *command
		commandClone.components = make([]Component, 0, len(command.components))
		for _, comp := range command.components {
			original := comp.(*component)
			componentClone := *original
			commandClone.components = append(commandClone.components, &componentClone)
		}
		clone.commandInfo = &commandClone
	case *timeSignal:
		commandClone := *command
		clone.commandInfo = &commandClone
	case *spliceNull:
		clone.commandInfo = &spliceNull{}
	default:
		// NewSCTE35 only produces the command types handled above; keep
		// the original value if a future command type reaches this path.
		clone.commandInfo = command
	}

	clone.descriptors = make([]SegmentationDescriptor, 0, len(source.descriptors))
	for _, descriptor := range source.descriptors {
		original := descriptor.(*segmentationDescriptor)
		descriptorClone := *original
		descriptorClone.upid = append([]byte(nil), original.upid...)
		if original.mid != nil {
			descriptorClone.mid = make([]upidSt, len(original.mid))
			for i := range original.mid {
				descriptorClone.mid[i] = original.mid[i]
				descriptorClone.mid[i].upid = append([]byte(nil), original.mid[i].upid...)
			}
		}
		descriptorClone.components = append([]componentOffset(nil), original.components...)
		descriptorClone.spliceInfo = clone
		clone.descriptors = append(clone.descriptors, &descriptorClone)
	}
	return clone
}

// applyComponentProjection filters and remaps component tags on the cloned
// section. It returns true when the whole section must be dropped because a
// component-level splice_insert command has no surviving components.
func (s *scte35) applyComponentProjection(mapping ComponentTagMapping) bool {
	if insert, ok := s.commandInfo.(*spliceInsert); ok &&
		!insert.eventCancelIndicator && !insert.isProgramSplice {
		// Component-level splice_insert: project the command's own
		// components, preserving order and each component's splice_time.
		keptComponents := make([]Component, 0, len(insert.components))
		for _, comp := range insert.components {
			original := comp.(*component)
			tag, retained := mapping.Map(original.componentTag)
			if !retained {
				continue
			}
			keptComponents = append(keptComponents, &component{
				componentTag: tag,
				hasPts:       original.hasPts,
				pts:          original.pts,
			})
		}
		insert.components = keptComponents
		if len(keptComponents) == 0 {
			// The command references only removed components; omit the
			// entire section, descriptors included.
			return true
		}
	}

	// Project segmentation descriptors with the same mapping. Program-level
	// descriptors, canceled descriptors and the raw bytes of non-
	// segmentation descriptors do not carry projected component lists and
	// are carried through unchanged.
	keptDescriptors := make([]SegmentationDescriptor, 0, len(s.descriptors))
	for _, descriptor := range s.descriptors {
		sd := descriptor.(*segmentationDescriptor)
		if sd.eventCancelIndicator || sd.programSegmentationFlag {
			keptDescriptors = append(keptDescriptors, sd)
			continue
		}

		keptOffsets := make([]componentOffset, 0, len(sd.components))
		for _, offset := range sd.components {
			tag, retained := mapping.Map(offset.componentTag)
			if !retained {
				continue
			}
			keptOffsets = append(keptOffsets, componentOffset{
				componentTag: tag,
				ptsOffset:    offset.ptsOffset,
			})
		}
		if len(keptOffsets) == 0 {
			// Only this descriptor referenced removed components: drop
			// just the descriptor and keep the rest of the section (in
			// particular a bare time_signal command).
			continue
		}
		sd.components = keptOffsets
		keptDescriptors = append(keptDescriptors, sd)
	}
	s.descriptors = keptDescriptors
	for _, descriptor := range s.descriptors {
		descriptor.(*segmentationDescriptor).spliceInfo = s
	}
	return false
}
