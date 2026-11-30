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
	"github.com/Comcast/gots/v3"
)

// ComponentProjection maps source component tags to egress component tags.
// It describes how a slimmed-down relay renumbers the components of a
// program: components whose source tag is absent from the map are removed,
// the remaining ones are re-tagged with the mapped egress tag.
type ComponentProjection map[uint8]uint8

// validate ensures the projection is unambiguous: it must not be empty and
// must not collapse two distinct source tags onto the same egress tag.
func (p ComponentProjection) validate() error {
	if len(p) == 0 {
		return gots.ErrSCTE35EmptyComponentProjection
	}
	egress := make(map[uint8]uint8, len(p))
	for src, dst := range p {
		if prev, ok := egress[dst]; ok && prev != src {
			return gots.ErrSCTE35ConflictingComponentProjection
		}
		egress[dst] = src
	}
	return nil
}

// ProjectComponents applies a component tag projection to this signal and
// returns the rewritten signal. The receiver is left unmodified.
//
// Component-level splice_insert commands and segmentation descriptors are
// filtered and re-tagged according to mapping; component splice times, pts
// offsets, order and durations are preserved. Program-level commands, cancel
// messages and descriptors that carry no components keep their original
// semantics, and unrecognized descriptor bytes are carried over verbatim.
// A component-level command left without any components makes the whole
// section droppable, in which case ProjectComponents returns (nil, nil). A
// component-level descriptor left without components is omitted on its own;
// a time_signal is still forwarded, even if its last component-level
// descriptor is dropped. Section length, CRC and pts_adjustment of the
// returned signal are consistent with its content.
func (s *scte35) ProjectComponents(mapping ComponentProjection) (SCTE35, error) {
	if err := mapping.validate(); err != nil {
		return nil, err
	}

	out := &scte35{
		tableHeader:          s.tableHeader,
		protocolVersion:      s.protocolVersion,
		encryptedPacket:      s.encryptedPacket,
		encryptionAlgorithm:  s.encryptionAlgorithm,
		pts:                  s.pts,
		cwIndex:              s.cwIndex,
		tier:                 s.tier,
		spliceCommandLength:  s.spliceCommandLength,
		commandType:          s.commandType,
		crc32:                s.crc32,
		alignmentStuffing:    s.alignmentStuffing,
		otherDescriptorBytes: append([]byte(nil), s.otherDescriptorBytes...),
	}

	switch cmd := s.commandInfo.(type) {
	case *spliceInsert:
		projected := *cmd
		if !projected.eventCancelIndicator && !projected.isProgramSplice {
			components := make([]Component, 0, len(cmd.components))
			for _, comp := range cmd.components {
				tag, ok := mapping[comp.ComponentTag()]
				if !ok {
					continue
				}
				components = append(components, &component{
					componentTag: tag,
					hasPts:       comp.HasPTS(),
					pts:          comp.PTS(),
				})
			}
			if len(components) == 0 {
				// the command only addresses removed components,
				// the section must not be forwarded
				return nil, nil
			}
			projected.components = components
		} else {
			projected.components = append([]Component(nil), cmd.components...)
		}
		out.commandInfo = &projected
	case *timeSignal:
		projected := *cmd
		out.commandInfo = &projected
	default:
		out.commandInfo = s.commandInfo
	}

	out.descriptors = make([]SegmentationDescriptor, 0, len(s.descriptors))
	for _, d := range s.descriptors {
		desc, ok := d.(*segmentationDescriptor)
		if !ok {
			out.descriptors = append(out.descriptors, d)
			continue
		}
		projected := *desc
		projected.spliceInfo = out
		projected.upid = append([]byte(nil), desc.upid...)
		projected.mid = make([]upidSt, len(desc.mid))
		for i := range desc.mid {
			projected.mid[i] = desc.mid[i]
			projected.mid[i].upid = append([]byte(nil), desc.mid[i].upid...)
		}
		if !projected.eventCancelIndicator && !projected.programSegmentationFlag {
			components := make([]componentOffset, 0, len(desc.components))
			for _, comp := range desc.components {
				tag, ok := mapping[comp.componentTag]
				if !ok {
					continue
				}
				components = append(components, componentOffset{
					componentTag: tag,
					ptsOffset:    comp.ptsOffset,
				})
			}
			if len(components) == 0 {
				// only this descriptor is omitted
				continue
			}
			projected.components = components
		} else {
			projected.components = append([]componentOffset(nil), desc.components...)
		}
		out.descriptors = append(out.descriptors, &projected)
	}

	out.UpdateData()
	return out, nil
}
