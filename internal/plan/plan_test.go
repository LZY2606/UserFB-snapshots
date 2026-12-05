package plan

import (
	"testing"

	"otpwriter/internal/model"
)

func blankImage() model.Image {
	var img model.Image
	for i := range img.Banks {
		img.Banks[i] = model.Bank{Data: 0xFFFF, Parity: 0xF, Commit: 1}
	}
	return img
}

func ptr(v uint8) *uint8 { return &v }

func TestNormalSelectsNextCompatibleBank(t *testing.T) {
	img := blankImage()
	img.Banks[0] = model.Bank{Data: 0x0000, Parity: 0x0, Commit: 0}
	res := Build(img, Request{Mode: ptr(1)})
	if res.Status != StatusReady {
		t.Fatalf("status = %s (%s)", res.Status, res.Message)
	}
	if res.SelectedBank != 1 {
		t.Fatalf("selected = %d, want 1", res.SelectedBank)
	}
	if res.Target.Data != 0x0001 || res.Target.Parity != 0x1 {
		t.Fatalf("target = %04X/%X, want 0001/1", res.Target.Data, res.Target.Parity)
	}
	// Blank bank 1 must burn data, then parity, verify, commit.
	if len(res.Steps) != 4 {
		t.Fatalf("steps = %d, want 4 (data, parity, verify, commit)", len(res.Steps))
	}
	kinds := []string{KindWriteData, KindWriteParity, KindVerify, KindWriteCommit}
	for i, k := range kinds {
		if res.Steps[i].Kind != k {
			t.Fatalf("step %d = %s, want %s", i, res.Steps[i].Kind, k)
		}
	}
	if res.Steps[len(res.Steps)-1].Field != "commit" {
		t.Fatal("commit must be the last step")
	}
	if res.PlannedWrites != 3 {
		t.Fatalf("planned writes = %d, want 3", res.PlannedWrites)
	}
	if !res.Audit.NoWrites || res.Audit.WritesIssued != 0 {
		t.Fatal("planning must not write")
	}
}

func TestCounterexampleSkipsIncompatibleBank(t *testing.T) {
	img := blankImage()
	img.Banks[0] = model.Bank{Data: 0x0000, Parity: 0x0, Commit: 0}
	// bit 1 already burned to 0; target 0x0002 needs it back to 1.
	img.Banks[1] = model.Bank{Data: 0xFFFD, Parity: 0xF, Commit: 1}
	res := Build(img, Request{Mode: ptr(2)})
	if res.Status != StatusReady {
		t.Fatalf("status = %s (%s)", res.Status, res.Message)
	}
	if res.SelectedBank != 2 {
		t.Fatalf("selected = %d, want 2", res.SelectedBank)
	}
	if len(res.Skipped) != 1 || res.Skipped[0].Index != 1 {
		t.Fatalf("skipped = %+v, want bank 1", res.Skipped)
	}
	conf := res.Skipped[0].Conflicts
	if len(conf) != 1 || conf[0].Field != "data" || len(conf[0].ConflictBits) != 1 || conf[0].ConflictBits[0] != 1 {
		t.Fatalf("conflicts = %+v, want data bit 1", conf)
	}
	// Blank bank 2 still needs to burn every bit except bit 1.
	if res.Steps[0].Kind != KindWriteData {
		t.Fatalf("first step = %s", res.Steps[0].Kind)
	}
	if len(res.Steps[0].Burns) != 15 {
		t.Fatalf("burns = %d, want 15", len(res.Steps[0].Burns))
	}
	for _, b := range res.Steps[0].Burns {
		if b.Bit == 1 {
			t.Fatal("bit 1 must stay 1 to encode mode 2")
		}
	}
}

func TestParityOnlyConflictSkips(t *testing.T) {
	img := blankImage()
	img.Banks[0] = model.Bank{Data: 0x0000, Parity: 0x0, Commit: 0}
	// Data can burn from 0x0003 to 0x0001 but parity 0x2 retains bit 1 which the
	// target parity lacks; wait - parity can only lose bits, so target 0x1 with
	// old 0x2 is fine. Build a case where old parity has a 0 at a target 1.
	img.Banks[1] = model.Bank{Data: 0x0003, Parity: 0x2, Commit: 1} // parity 10, target 01 -> bit0 conflict
	res := Build(img, Request{Mode: ptr(1)})
	if res.Status != StatusReady || res.SelectedBank != 2 {
		t.Fatalf("status=%s selected=%d", res.Status, res.SelectedBank)
	}
	if len(res.Skipped) != 1 {
		t.Fatalf("skipped = %+v", res.Skipped)
	}
	c := res.Skipped[0].Conflicts
	if len(c) != 1 || c[0].Field != "parity" || c[0].ConflictBits[0] != 0 {
		t.Fatalf("conflicts = %+v, want parity bit 0", c)
	}
}

func TestExhaustedRejectsWithNoWrites(t *testing.T) {
	img := blankImage()
	img.Banks[0] = model.Bank{Data: 0x0000, Parity: 0x0, Commit: 0}
	img.Banks[1] = model.Bank{Data: 0xFFFE, Parity: 0xF, Commit: 1} // bit0 burned
	// target 0x0001 needs bit0 = 1; bank 1 conflicts. Banks 2..7 are
	// uncommitted but already have bit0 burned, so they conflict too.
	for i := 2; i < model.BankCount; i++ {
		img.Banks[i] = model.Bank{Data: 0xFFFE, Parity: 0xE, Commit: 1} // bit0 burned; parity bit0 burned
	}
	res := Build(img, Request{Mode: ptr(1)})
	if res.Status != StatusExhausted {
		t.Fatalf("status = %s (%s)", res.Status, res.Message)
	}
	if res.SelectedBank != -1 || len(res.Steps) != 0 || res.PlannedWrites != 0 {
		t.Fatalf("exhausted plan must have no steps: %+v", res)
	}
	if !res.Audit.NoWrites {
		t.Fatal("audit must prove no writes")
	}
}

func TestCorruptedActiveIsReported(t *testing.T) {
	img := blankImage()
	img.Banks[0] = model.Bank{Data: 0x0001, Parity: 0x0, Commit: 0} // should be 0x1
	img.Banks[1] = model.Bank{Data: 0xFFFF, Parity: 0xF, Commit: 1}
	res := Build(img, Request{Mode: ptr(2)})
	if res.Status != StatusCorrupted {
		t.Fatalf("status = %s (%s)", res.Status, res.Message)
	}
	if len(res.Steps) != 0 {
		t.Fatal("corrupted active must not produce steps")
	}
}

func TestNoopWhenTargetEqualsActive(t *testing.T) {
	img := blankImage()
	img.Banks[0] = model.Bank{Data: 0x0201, Parity: model.ComputeParity(0x0201), Commit: 0}
	res := Build(img, Request{Mode: ptr(1)})
	if res.Status != StatusNoop {
		t.Fatalf("status = %s (%s)", res.Status, res.Message)
	}
	if len(res.Steps) != 0 || res.PlannedWrites != 0 {
		t.Fatal("noop must not write")
	}
}

func TestModeChangeMustPreserveCalibration(t *testing.T) {
	img := blankImage()
	img.Banks[0] = model.Bank{Data: 0x1201, Parity: model.ComputeParity(0x1201), Commit: 0}
	// Changing mode while overriding calibration is rejected.
	res := Build(img, Request{Mode: ptr(2), Calibration: ptr(0x34)})
	if res.Status != StatusInvalidTarget {
		t.Fatalf("status = %s (%s)", res.Status, res.Message)
	}
	// Changing mode with the current calibration is fine.
	res = Build(img, Request{Mode: ptr(2), Calibration: ptr(0x12)})
	if res.Status != StatusReady {
		t.Fatalf("status = %s (%s)", res.Status, res.Message)
	}
	if res.Target.Data != 0x1202 {
		t.Fatalf("target = %04X, want 1202", res.Target.Data)
	}
}

func TestOnlyBanksAboveActiveAreConsidered(t *testing.T) {
	img := blankImage()
	img.Banks[0] = model.Bank{Data: 0x0000, Parity: 0x0, Commit: 1} // uncommitted blank
	img.Banks[1] = model.Bank{Data: 0x0000, Parity: 0x0, Commit: 0} // committed, active
	img.Banks[2] = model.Bank{Data: 0xFFFF, Parity: 0xF, Commit: 1}
	res := Build(img, Request{Mode: ptr(4)})
	if res.ActiveBank != 1 {
		t.Fatalf("active = %d, want 1", res.ActiveBank)
	}
	if res.SelectedBank != 2 {
		t.Fatalf("selected = %d, want 2", res.SelectedBank)
	}
}

func TestNoWriteStepsWhenSelectionImpossible(t *testing.T) {
	// A corrupted active bank and an invalid target both yield zero steps.
	for _, req := range []Request{
		{Mode: ptr(9), Calibration: ptr(9)},
	} {
		img := blankImage()
		img.Banks[0] = model.Bank{Data: 0x0001, Parity: 0x0, Commit: 0}
		res := Build(img, req)
		if len(res.Steps) != 0 {
			t.Fatalf("invalid plan has steps: %+v", res)
		}
	}
}
