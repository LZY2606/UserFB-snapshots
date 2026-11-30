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
	"bytes"
	"testing"

	"github.com/Comcast/gots/v3"
	"github.com/Comcast/gots/v3/task_support/taskcheck"
)

// unknownDescriptorBytes is a non-segmentation descriptor that must be
// carried through projection verbatim.
var unknownDescriptorBytes = []byte{0x05, 0x04, 'A', 'B', 'C', 'D'}

// buildComponentProjectionSignal builds a legal, unencrypted component-level
// splice_insert signal. Two components carry different splice times, and a
// component-level segmentation descriptor carries matching component
// offsets. An unknown (non-segmentation) descriptor is appended as raw
// bytes.
func buildComponentProjectionSignal() SCTE35 {
	sig := CreateSCTE35()
	sig.SetTier(0xFFF)

	cmd := &spliceInsert{
		eventID:               0x1001,
		outOfNetworkIndicator: true,
		isProgramSplice:       false,
		hasDuration:           true,
		duration:              0x2BF20,
		autoReturn:            true,
		uniqueProgramId:       0x22,
		availNum:              1,
		availsExpected:        2,
		components: []Component{
			&component{componentTag: 0x31, hasPts: true, pts: 0xBC30},
			&component{componentTag: 0x32, hasPts: true, pts: 0x15F90},
		},
	}
	sig.SetCommandInfo(cmd)
	sig.SetAdjustPTS(0x2DD200)

	desc := CreateSegmentationDescriptor()
	desc.SetEventID(0x1001)
	desc.SetIsEventCanceled(false)
	desc.SetHasProgramSegmentation(false)
	desc.SetHasDuration(true)
	desc.SetDuration(0x2BF20)
	desc.SetIsDeliveryNotRestricted(true)
	desc.SetUPIDType(SegUPIDADI)
	desc.SetUPID([]byte("ADID:component-projection"))
	desc.SetTypeID(SegDescProviderAdvertisementStart)
	kept := CreateComponentOffset()
	kept.SetComponentTag(0x31)
	kept.SetPTSOffset(0x2DD200)
	dropped := CreateComponentOffset()
	dropped.SetComponentTag(0x32)
	dropped.SetPTSOffset(0x1E8)
	desc.SetComponents([]ComponentOffset{kept, dropped})
	desc.SetSegmentNumber(1)
	desc.SetSegmentsExpected(1)
	sig.SetDescriptors([]SegmentationDescriptor{desc})

	sig.(*scte35).otherDescriptorBytes = append([]byte(nil), unknownDescriptorBytes...)
	return sig
}

// parseSignal round-trips a built signal through the byte representation so
// projection is always exercised on the regular read path.
func parseSignal(sig SCTE35) (SCTE35, error) {
	raw := sig.UpdateData()
	return NewSCTE35(append([]byte{0x00}, raw...))
}

func TestComponentProjection(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// check records the assertion and returns the condition so the
		// test can stop dereferencing values that failed to materialize.
		check := func(ok bool, msg string, args ...interface{}) bool {
			c.Check(ok, msg, args...)
			return ok
		}

		// Main case: component-level splice_insert with two components
		// carrying different splice times; one is kept and re-tagged, the
		// other is removed.
		parsed, err := parseSignal(buildComponentProjectionSignal())
		if !check(err == nil, "failed to parse built component signal: %v", err) {
			return
		}
		raw := parsed.Data()

		projected, err := parsed.ProjectComponents(ComponentProjection{0x31: 0x11})
		if !check(err == nil, "projection returned error: %v", err) {
			return
		}
		if !check(projected != nil, "projection of signal with a surviving component must be forwarded") {
			return
		}

		// Command-level checks on the projected object.
		cmd, ok := projected.CommandInfo().(SpliceInsertCommand)
		if !check(ok, "projected command is not a splice_insert") {
			return
		}
		check(!cmd.IsProgramSplice(), "projected command must remain component-level")
		check(cmd.EventID() == 0x1001, "projected command changed event id: 0x%X", cmd.EventID())
		check(cmd.IsOut(), "projected command lost out_of_network indicator")
		check(cmd.HasDuration() && cmd.Duration() == gots.PTS(0x2BF20),
			"projected command did not preserve break duration")
		comps := cmd.Components()
		if check(len(comps) == 1, "projected command has %d components, want 1", len(comps)) {
			check(comps[0].ComponentTag() == 0x11,
				"kept component was not re-tagged to egress tag: 0x%X", comps[0].ComponentTag())
			check(comps[0].HasPTS() && comps[0].PTS() == gots.PTS(0xBC30),
				"kept component splice_time not preserved: %d", comps[0].PTS())
		}

		// Descriptor-level checks on the projected object.
		descs := projected.Descriptors()
		if check(len(descs) == 1, "projected signal has %d segmentation descriptors, want 1", len(descs)) {
			desc := descs[0]
			check(!desc.HasProgramSegmentation(), "projected descriptor must remain component-level")
			check(desc.TypeID() == SegDescProviderAdvertisementStart, "projected descriptor changed type id")
			check(desc.HasDuration() && desc.Duration() == gots.PTS(0x2BF20),
				"projected descriptor did not preserve segmentation duration")
			check(string(desc.UPID()) == "ADID:component-projection",
				"projected descriptor did not preserve UPID: %q", string(desc.UPID()))
			offsets := desc.Components()
			if check(len(offsets) == 1, "projected descriptor has %d components, want 1", len(offsets)) {
				check(offsets[0].ComponentTag() == 0x11,
					"kept descriptor component was not re-tagged: 0x%X", offsets[0].ComponentTag())
				check(offsets[0].PTSOffset() == gots.PTS(0x2DD200),
					"kept descriptor component pts_offset not preserved: %d", offsets[0].PTSOffset())
			}
		}

		// Unknown descriptor bytes survive projection.
		check(bytes.Contains(projected.Data(), unknownDescriptorBytes),
			"projected section lost the unknown descriptor bytes")

		// The input object must not be partially modified.
		check(bytes.Equal(parsed.Data(), raw), "projection modified the input signal data")
		parsedComps := parsed.CommandInfo().(SpliceInsertCommand).Components()
		check(len(parsedComps) == 2, "projection modified the input command components")

		// Re-read the rewritten bytes and check command, descriptor and
		// section-level fields again.
		reparsed, err := NewSCTE35(append([]byte{0x00}, projected.Data()...))
		if !check(err == nil, "failed to re-parse projected section: %v", err) {
			return
		}
		check(reparsed.Command() == SpliceInsert, "re-parsed command type changed")
		rcomps := reparsed.CommandInfo().(SpliceInsertCommand).Components()
		if check(len(rcomps) == 1, "re-parsed command has %d components, want 1", len(rcomps)) {
			check(rcomps[0].ComponentTag() == 0x11,
				"re-parsed component tag is 0x%X, want 0x11", rcomps[0].ComponentTag())
			check(rcomps[0].HasPTS() && rcomps[0].PTS() == gots.PTS(0xBC30),
				"re-parsed component splice_time is %d, want 0xBC30", rcomps[0].PTS())
		}
		rdescs := reparsed.Descriptors()
		if check(len(rdescs) == 1, "re-parsed signal has %d descriptors, want 1", len(rdescs)) {
			roffsets := rdescs[0].Components()
			if check(len(roffsets) == 1, "re-parsed descriptor has %d components, want 1", len(roffsets)) {
				check(roffsets[0].ComponentTag() == 0x11,
					"re-parsed descriptor component tag is 0x%X, want 0x11", roffsets[0].ComponentTag())
				check(roffsets[0].PTSOffset() == gots.PTS(0x2DD200),
					"re-parsed descriptor pts_offset is %d, want 0x2DD200", roffsets[0].PTSOffset())
			}
			check(string(rdescs[0].UPID()) == "ADID:component-projection",
				"re-parsed descriptor lost its UPID")
		}
		check(bytes.Contains(reparsed.(*scte35).otherDescriptorBytes, unknownDescriptorBytes),
			"re-parsed section lost the unknown descriptor bytes")
		check(reparsed.PTS() == gots.PTS(0x2DD200),
			"re-parsed pts_adjustment is %d, want 0x2DD200", reparsed.PTS())
		out := projected.Data()
		check(bytes.Equal(gots.ComputeCRC(out[:len(out)-4]), out[len(out)-4:]),
			"projected section CRC does not match its content")

		// A time_signal is forwarded even when its last component-level
		// descriptor is dropped by the projection.
		sig2 := CreateSCTE35()
		cmd2 := CreateTimeSignalCommand()
		cmd2.SetHasPTS(true)
		cmd2.SetPTS(0x89544)
		sig2.SetCommandInfo(cmd2)
		sig2.SetAdjustPTS(0x89544)
		desc2 := CreateSegmentationDescriptor()
		desc2.SetEventID(0x2002)
		desc2.SetIsEventCanceled(false)
		desc2.SetHasProgramSegmentation(false)
		desc2.SetIsDeliveryNotRestricted(true)
		desc2.SetUPIDType(SegUPIDNotUsed)
		desc2.SetTypeID(SegDescProviderAdvertisementStart)
		only := CreateComponentOffset()
		only.SetComponentTag(0x31)
		only.SetPTSOffset(0x2DD200)
		desc2.SetComponents([]ComponentOffset{only})
		desc2.SetSegmentNumber(1)
		desc2.SetSegmentsExpected(1)
		sig2.SetDescriptors([]SegmentationDescriptor{desc2})
		parsed2, err := parseSignal(sig2)
		if !check(err == nil, "failed to parse time_signal: %v", err) {
			return
		}
		projected2, err := parsed2.ProjectComponents(ComponentProjection{0x32: 0x12})
		if !check(err == nil, "time_signal projection returned error: %v", err) {
			return
		}
		if check(projected2 != nil, "time_signal must be forwarded even with no descriptors left") {
			check(projected2.Command() == TimeSignal, "forwarded command is not a time_signal")
			check(projected2.HasPTS() && projected2.PTS() == gots.PTS(0x89544),
				"forwarded time_signal did not preserve its pts")
			check(len(projected2.Descriptors()) == 0,
				"component-level descriptor with no remaining components must be omitted")
			_, err := NewSCTE35(append([]byte{0x00}, projected2.Data()...))
			check(err == nil, "failed to re-parse projected time_signal: %v", err)
		}

		// A cancel message keeps its semantics and is forwarded untouched.
		sig3 := CreateSCTE35()
		sig3.SetCommandInfo(&spliceInsert{eventID: 0x1001, eventCancelIndicator: true})
		parsed3, err := parseSignal(sig3)
		if !check(err == nil, "failed to parse cancel signal: %v", err) {
			return
		}
		projected3, err := parsed3.ProjectComponents(ComponentProjection{0x31: 0x11})
		if !check(err == nil, "cancel projection returned error: %v", err) {
			return
		}
		if check(projected3 != nil, "cancel message must be forwarded") {
			cancel, ok := projected3.CommandInfo().(SpliceInsertCommand)
			if check(ok, "forwarded cancel is not a splice_insert") {
				check(cancel.IsEventCanceled(), "cancel message lost its cancel indicator")
				check(cancel.EventID() == 0x1001, "cancel message changed event id")
			}
		}

		// A component-level command with no remaining components drops the
		// whole section.
		dropped, err := parsed.ProjectComponents(ComponentProjection{0x55: 0x11})
		check(err == nil, "full-drop projection returned error: %v", err)
		check(dropped == nil, "section addressing only removed components must not be forwarded")

		// The mapping must be non-empty and must not collapse two source
		// tags onto one egress tag.
		_, err = parsed.ProjectComponents(ComponentProjection{})
		check(err == gots.ErrSCTE35EmptyComponentProjection,
			"empty mapping must be rejected, got: %v", err)
		_, err = parsed.ProjectComponents(ComponentProjection{0x31: 0x11, 0x32: 0x11})
		check(err == gots.ErrSCTE35ConflictingComponentProjection,
			"conflicting mapping must be rejected, got: %v", err)
	})
}
