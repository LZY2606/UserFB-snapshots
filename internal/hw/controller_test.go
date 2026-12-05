package hw

import (
	"os"
	"path/filepath"
	"testing"

	"otpwriter/internal/model"
	"otpwriter/internal/plan"
)

func newTest(t *testing.T, mutate func(*model.Image)) (*Controller, string) {
	t.Helper()
	dir := t.TempDir()
	path := filepath.Join(dir, "device-image.json")
	var img model.Image
	for i := range img.Banks {
		img.Banks[i] = model.Bank{Data: 0xFFFF, Parity: 0xF, Commit: 1}
	}
	if mutate != nil {
		mutate(&img)
	}
	if err := model.Save(path, img); err != nil {
		t.Fatal(err)
	}
	ctl, err := NewController(path, filepath.Join(dir, "state"))
	if err != nil {
		t.Fatal(err)
	}
	return ctl, path
}

func activeBank(t *testing.T, path string) model.Bank {
	t.Helper()
	img, err := model.Load(path)
	if err != nil {
		t.Fatal(err)
	}
	i := img.ActiveBank()
	if i < 0 {
		t.Fatalf("no active bank in %s", path)
	}
	return img.Banks[i]
}

func seedActiveZero(img *model.Image) {
	img.Banks[0] = model.Bank{Data: 0x0000, Parity: 0x0, Commit: 0}
}

func TestStepByStepWritesCommitLast(t *testing.T) {
	ctl, path := newTest(t, seedActiveZero)
	res, err := ctl.BuildPlanAndRemember(plan.Request{Mode: u8(1)})
	if err != nil {
		t.Fatal(err)
	}
	if res.Status != plan.StatusReady || res.SelectedBank != 1 {
		t.Fatalf("plan = %s bank %d", res.Status, res.SelectedBank)
	}
	sess, err := ctl.Confirm(res.PlanID, res.Digest)
	if err != nil {
		t.Fatal(err)
	}
	if sess.Status != SessionReady {
		t.Fatalf("session = %s", sess.Status)
	}
	// Step 1: data. Commit must still be 1.
	if _, err := ctl.Step(); err != nil {
		t.Fatal(err)
	}
	img, _ := model.Load(path)
	if img.Banks[1].Data != 0x0001 {
		t.Fatalf("data = %04X, want 0001", img.Banks[1].Data)
	}
	if img.Banks[1].Commit != 1 {
		t.Fatal("commit must not be burned before readback verify")
	}
	if img.ActiveBank() != 0 {
		t.Fatal("old active bank must remain 0")
	}
	// Step 2: parity.
	if _, err := ctl.Step(); err != nil {
		t.Fatal(err)
	}
	img, _ = model.Load(path)
	if img.Banks[1].Parity != 0x1 {
		t.Fatalf("parity = %X, want 1", img.Banks[1].Parity)
	}
	if img.Banks[1].Commit != 1 {
		t.Fatal("commit must still be 1 before verify")
	}
	// Step 3: verify, no change.
	if _, err := ctl.Step(); err != nil {
		t.Fatal(err)
	}
	img, _ = model.Load(path)
	if img.Banks[1].Commit != 1 {
		t.Fatal("verify must not change commit")
	}
	// Step 4: commit.
	sess, err = ctl.Step()
	if err != nil {
		t.Fatal(err)
	}
	if sess.Status != SessionCompleted {
		t.Fatalf("session = %s, want completed", sess.Status)
	}
	img, _ = model.Load(path)
	if img.Banks[1].Commit != 0 {
		t.Fatal("commit bit must be 0")
	}
	if img.ActiveBank() != 1 {
		t.Fatalf("active = %d, want 1", img.ActiveBank())
	}
	if img.Banks[1].Data != 0x0001 || img.Banks[1].Parity != model.ComputeParity(0x0001) {
		t.Fatal("committed data/parity mismatch")
	}
	if sess.WriteActions != 3 {
		t.Fatalf("write actions = %d, want 3 (data, parity, commit)", sess.WriteActions)
	}
}

func TestFaultBeforeCommitPreservesZerosAndOldActive(t *testing.T) {
	ctl, path := newTest(t, seedActiveZero)
	res, err := ctl.BuildPlanAndRemember(plan.Request{Mode: u8(1)})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := ctl.Confirm(res.PlanID, res.Digest); err != nil {
		t.Fatal(err)
	}
	// Find the commit step index.
	commitIdx := -1
	for i, s := range res.Steps {
		if s.Kind == plan.KindWriteCommit {
			commitIdx = i
		}
	}
	if err := ctl.ArmFault(commitIdx, FaultBeforeStep); err != nil {
		t.Fatal(err)
	}
	for i := 0; i < commitIdx; i++ {
		if _, err := ctl.Step(); err != nil {
			t.Fatal(err)
		}
	}
	sess, err := ctl.Step()
	if err != nil {
		t.Fatal(err)
	}
	if sess.Status != SessionFaulted {
		t.Fatalf("session = %s, want faulted", sess.Status)
	}
	img, _ := model.Load(path)
	if img.Banks[1].Data != 0x0001 || img.Banks[1].Parity != 0x1 {
		t.Fatalf("burned data/parity must remain: %+v", img.Banks[1])
	}
	if img.Banks[1].Commit != 1 {
		t.Fatal("commit must remain 1 after fault before commit")
	}
	if img.ActiveBank() != 0 {
		t.Fatal("old active must stay 0")
	}
	if got := activeBank(t, path); got.Data != 0x0000 {
		t.Fatalf("old active data changed: %+v", got)
	}
	if sess.WriteActions != 2 {
		t.Fatalf("write actions = %d, want 2", sess.WriteActions)
	}
}

func TestPartialWriteLeavesRealZeros(t *testing.T) {
	ctl, path := newTest(t, seedActiveZero)
	res, err := ctl.BuildPlanAndRemember(plan.Request{Mode: u8(0x01)})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := ctl.Confirm(res.PlanID, res.Digest); err != nil {
		t.Fatal(err)
	}
	if err := ctl.ArmFault(0, FaultPartialStep); err != nil {
		t.Fatal(err)
	}
	sess, err := ctl.Step()
	if err != nil {
		t.Fatal(err)
	}
	if sess.Status != SessionFaulted {
		t.Fatalf("status = %s", sess.Status)
	}
	img, _ := model.Load(path)
	// Target 0x0001: 15 bits (1..15) burn. A partial write burns the first 8,
	// leaving bits 0 and 9..15 intact: 0xFE01.
	if img.Banks[1].Data != 0xFE01 {
		t.Fatalf("partial data = %04X, want FE01", img.Banks[1].Data)
	}
	if img.Banks[1].Commit != 1 {
		t.Fatal("commit unchanged")
	}
	// The zeros are permanent. A replan from the current image must count
	// them: bank 1 is still usable but only bits 9..15 remain to burn, so the
	// new plan is strictly smaller than the original 15-bit burn.
	replan, _, err := ctl.Recover(plan.Request{Mode: u8(1)})
	if err != nil {
		t.Fatal(err)
	}
	if replan.Status != plan.StatusReady || replan.SelectedBank != 1 {
		t.Fatalf("replan = %s bank %d (%s)", replan.Status, replan.SelectedBank, replan.Message)
	}
	var dataStep *plan.Step
	for i := range replan.Steps {
		if replan.Steps[i].Kind == plan.KindWriteData {
			dataStep = &replan.Steps[i]
		}
	}
	if dataStep == nil {
		t.Fatalf("replan has no data step: %+v", replan.Steps)
	}
	if len(dataStep.Burns) != 7 {
		t.Fatalf("replan burns = %d, want 7 (bits 9..15; bits 1..8 are already 0)", len(dataStep.Burns))
	}
	for _, b := range dataStep.Burns {
		if b.Bit < 9 {
			t.Fatalf("replan must not burn already-zero bit %d", b.Bit)
		}
	}
}

func TestRecoveryReplansFromCurrentImage(t *testing.T) {
	ctl, path := newTest(t, seedActiveZero)
	res, err := ctl.BuildPlanAndRemember(plan.Request{Mode: u8(1)})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := ctl.Confirm(res.PlanID, res.Digest); err != nil {
		t.Fatal(err)
	}
	// Execute through verify, then fault before commit.
	commitIdx := len(res.Steps) - 1
	if err := ctl.ArmFault(commitIdx, FaultBeforeStep); err != nil {
		t.Fatal(err)
	}
	for i := 0; i < commitIdx; i++ {
		if _, err := ctl.Step(); err != nil {
			t.Fatal(err)
		}
	}
	if _, err := ctl.Step(); err != nil {
		t.Fatal(err)
	}
	// The image now has bank1 data/parity burned but uncommitted.
	imgBefore, _ := model.Load(path)
	if imgBefore.Banks[1].Data != 0x0001 || imgBefore.Banks[1].Commit != 1 {
		t.Fatalf("precondition: %+v", imgBefore.Banks[1])
	}
	replan, old, err := ctl.Recover(plan.Request{Mode: u8(1)})
	if err != nil {
		t.Fatal(err)
	}
	if replan.Status != plan.StatusReady {
		t.Fatalf("replan = %s (%s)", replan.Status, replan.Message)
	}
	if replan.SelectedBank != 1 {
		t.Fatalf("replan should reuse compatible bank 1, got %d", replan.SelectedBank)
	}
	// A bank whose data and parity already match needs only verify+commit.
	if len(replan.Steps) != 2 {
		t.Fatalf("steps = %d, want verify+commit only: %+v", len(replan.Steps), replan.Steps)
	}
	if old.Status != SessionAborted || old.WriteActions != 2 {
		t.Fatalf("archived session = %s writes %d", old.Status, old.WriteActions)
	}
	// Confirm the new plan and finish it.
	if _, err := ctl.Confirm(replan.PlanID, replan.Digest); err != nil {
		t.Fatal(err)
	}
	if _, err := ctl.Step(); err != nil {
		t.Fatal(err)
	}
	sess, err := ctl.Step()
	if err != nil {
		t.Fatal(err)
	}
	if sess.Status != SessionCompleted {
		t.Fatalf("status = %s", sess.Status)
	}
	imgAfter, _ := model.Load(path)
	if imgAfter.ActiveBank() != 1 || imgAfter.Banks[1].Data != 0x0001 {
		t.Fatalf("final image = %+v", imgAfter)
	}
	if imgAfter.Banks[1].Data != imgBefore.Banks[1].Data {
		t.Fatal("recovery must not rewrite already-burned bits")
	}
}

func TestConfirmRefusesWhenDigestChanged(t *testing.T) {
	ctl, path := newTest(t, seedActiveZero)
	res, err := ctl.BuildPlanAndRemember(plan.Request{Mode: u8(1)})
	if err != nil {
		t.Fatal(err)
	}
	// External edit after preview.
	img, _ := model.Load(path)
	img.Banks[2].Data = 0xFFFE
	if err := model.Save(path, img); err != nil {
		t.Fatal(err)
	}
	before, _ := os.ReadFile(path)
	if _, err := ctl.Confirm(res.PlanID, res.Digest); err == nil {
		t.Fatal("confirm must refuse when the digest changed")
	}
	after, _ := os.ReadFile(path)
	if string(before) != string(after) {
		t.Fatal("refused confirm must not write")
	}
}

func TestOnlyOneSessionPerDevice(t *testing.T) {
	ctl, _ := newTest(t, seedActiveZero)
	res, err := ctl.BuildPlanAndRemember(plan.Request{Mode: u8(1)})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := ctl.Confirm(res.PlanID, res.Digest); err != nil {
		t.Fatal(err)
	}
	if _, err := ctl.Confirm(res.PlanID, res.Digest); err == nil {
		t.Fatal("a second session must be refused")
	}
}

func TestCommittedBadParityReportedAsCorruption(t *testing.T) {
	// Bank 0 committed with bad parity; bank 1 is committed too (higher).
	ctl, path := newTest(t, func(img *model.Image) {
		img.Banks[0] = model.Bank{Data: 0x0001, Parity: 0x0, Commit: 0} // bad parity
		img.Banks[1] = model.Bank{Data: 0x0000, Parity: 0x0, Commit: 0} // higher active
	})
	// Start a plan against bank 1 and burn bank 2's data only.
	res, err := ctl.BuildPlanAndRemember(plan.Request{Mode: u8(2)})
	if err != nil {
		t.Fatal(err)
	}
	if res.Status != plan.StatusReady {
		t.Fatalf("plan = %s (%s)", res.Status, res.Message)
	}
	if _, err := ctl.Confirm(res.PlanID, res.Digest); err != nil {
		t.Fatal(err)
	}
	if _, err := ctl.Step(); err != nil {
		t.Fatal(err)
	}
	// Now corrupt the active bank behind our back, as if it had been
	// committed with bad parity from the start.
	// Now corrupt the active bank behind our back: 0x0002 needs parity 0x1.
	img, _ := model.Load(path)
	img.Banks[1].Data = 0x0002
	img.Banks[1].Parity = 0x0
	if err := model.Save(path, img); err != nil {
		t.Fatal(err)
	}
	sess, err := ctl.Step()
	if err != nil {
		t.Fatal(err)
	}
	if sess.Status != SessionFaulted {
		t.Fatalf("status = %s", sess.Status)
	}
	if sess.FaultAt != "corruption" {
		t.Fatalf("faultAt = %s, want corruption", sess.FaultAt)
	}
}

func TestRecoverAfterCorruptionRefusesWithoutFallback(t *testing.T) {
	// Active bank 1 has bad parity; bank 0 is a valid committed config.
	ctl, _ := newTest(t, func(img *model.Image) {
		img.Banks[0] = model.Bank{Data: 0x0201, Parity: model.ComputeParity(0x0201), Commit: 0}
		img.Banks[1] = model.Bank{Data: 0x0003, Parity: 0x1, Commit: 0} // should be 0x0
	})
	res, err := ctl.BuildPlanAndRemember(plan.Request{Mode: u8(3)})
	if err != nil {
		t.Fatal(err)
	}
	if res.Status != plan.StatusCorrupted {
		t.Fatalf("plan = %s (%s)", res.Status, res.Message)
	}
	if len(res.Steps) != 0 || res.Audit.WritesIssued != 0 {
		t.Fatal("corrupted plan must not write")
	}
	if res.ActiveBank != 1 {
		t.Fatalf("active = %d, want 1 (never fall back to 0)", res.ActiveBank)
	}
}

func TestStaleSessionAfterRestartRequiresReplan(t *testing.T) {
	dir := t.TempDir()
	path := filepath.Join(dir, "device-image.json")
	var img model.Image
	for i := range img.Banks {
		img.Banks[i] = model.Bank{Data: 0xFFFF, Parity: 0xF, Commit: 1}
	}
	img.Banks[0] = model.Bank{Data: 0x0000, Parity: 0x0, Commit: 0}
	if err := model.Save(path, img); err != nil {
		t.Fatal(err)
	}
	state := filepath.Join(dir, "state")
	ctl1, err := NewController(path, state)
	if err != nil {
		t.Fatal(err)
	}
	res, err := ctl1.BuildPlanAndRemember(plan.Request{Mode: u8(1)})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := ctl1.Confirm(res.PlanID, res.Digest); err != nil {
		t.Fatal(err)
	}
	if _, err := ctl1.Step(); err != nil {
		t.Fatal(err)
	}

	// Simulate a process restart: a new controller over the same files.
	ctl2, err := NewController(path, state)
	if err != nil {
		t.Fatal(err)
	}
	st, err := ctl2.State()
	if err != nil {
		t.Fatal(err)
	}
	if st.Session == nil {
		t.Fatal("restarted controller lost the session")
	}
	if st.Session.Status != SessionStale || !st.Session.NeedsRePlan {
		t.Fatalf("session = %s needsRePlan=%v, want stale", st.Session.Status, st.Session.NeedsRePlan)
	}
	if _, err := ctl2.Step(); err == nil {
		t.Fatal("stale session must not step")
	}
	// Replan from the current image picks up the partially burned bank 1.
	replan, _, err := ctl2.Recover(plan.Request{Mode: u8(1)})
	if err != nil {
		t.Fatal(err)
	}
	if replan.SelectedBank != 1 || replan.Status != plan.StatusReady {
		t.Fatalf("replan = %s bank %d (%s)", replan.Status, replan.SelectedBank, replan.Message)
	}
}

func TestPreviewInvalidPlanIssuesNoWriteActions(t *testing.T) {
	ctl, path := newTest(t, func(img *model.Image) {
		img.Banks[0] = model.Bank{Data: 0x0001, Parity: 0x0, Commit: 0} // corrupted active
	})
	before, _ := os.ReadFile(path)
	res, err := ctl.BuildPlan(plan.Request{Mode: u8(5)})
	if err != nil {
		t.Fatal(err)
	}
	if res.Status != plan.StatusCorrupted {
		t.Fatalf("status = %s", res.Status)
	}
	if res.Audit.WritesIssued != 0 || !res.Audit.NoWrites {
		t.Fatalf("audit = %+v", res.Audit)
	}
	if res.Audit.ImageDigestBefore != res.Audit.ImageDigestAfter {
		t.Fatal("digest changed during planning")
	}
	after, _ := os.ReadFile(path)
	if string(before) != string(after) {
		t.Fatal("planning modified the image file")
	}
}

func TestExhaustedPlanConfirmRefused(t *testing.T) {
	ctl, path := newTest(t, func(img *model.Image) {
		img.Banks[0] = model.Bank{Data: 0x0000, Parity: 0x0, Commit: 0}
		// Every later bank is uncommitted but has bit 0 burned, so none can
		// reach target 0x0001; they stay visible as skipped, not candidates.
		for i := 1; i < model.BankCount; i++ {
			img.Banks[i] = model.Bank{Data: 0xFFFE, Parity: 0xE, Commit: 1}
		}
	})
	before, _ := os.ReadFile(path)
	res, err := ctl.BuildPlanAndRemember(plan.Request{Mode: u8(1)})
	if err != nil {
		t.Fatal(err)
	}
	if res.Status != plan.StatusExhausted {
		t.Fatalf("plan = %s", res.Status)
	}
	if res.PlanID != "" {
		t.Fatal("exhausted plan must not have a confirmable plan ID")
	}
	if _, err := ctl.Confirm(res.PlanID, res.Digest); err == nil {
		t.Fatal("confirm of an exhausted plan must be refused")
	}
	after, _ := os.ReadFile(path)
	if string(before) != string(after) {
		t.Fatal("refused confirm must not write")
	}
}

func TestReadbackVerifyFailureBlocksCommit(t *testing.T) {
	ctl, path := newTest(t, seedActiveZero)
	res, err := ctl.BuildPlanAndRemember(plan.Request{Mode: u8(1)})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := ctl.Confirm(res.PlanID, res.Digest); err != nil {
		t.Fatal(err)
	}
	// Run data and parity steps.
	for i := 0; i < 2; i++ {
		if _, err := ctl.Step(); err != nil {
			t.Fatal(err)
		}
	}
	// Corrupt the bank between parity and verify by flipping a data bit that
	// the plan burned (make it 1 again is impossible; instead use a value
	// that no longer matches the target and has bad parity).
	img, _ := model.Load(path)
	img.Banks[1].Data = 0xFFFE // not the target 0x0001; bit 0 back to 1 (simulated corruption)
	img.Banks[1].Parity = 0x0
	if err := model.Save(path, img); err != nil {
		t.Fatal(err)
	}
	// Verify must fail and must not advance to commit.
	sess, err := ctl.Step()
	if err != nil {
		t.Fatalf("verify failure should be a normal outcome, got error: %v", err)
	}
	if sess.Status != SessionFaulted {
		t.Fatalf("status = %s, want faulted", sess.Status)
	}
	img, _ = model.Load(path)
	if img.Banks[1].Commit != 1 {
		t.Fatal("commit must stay 1 after failed verify")
	}
	if img.ActiveBank() != 0 {
		t.Fatal("active must stay 0 after failed verify")
	}
	// A further step must be refused.
	if _, err := ctl.Step(); err == nil {
		t.Fatal("a faulted session must not execute further steps")
	}
	if img.ActiveBank() != 0 {
		t.Fatal("no commit may occur after failed verify")
	}
}

func TestReplanDetectsConflictCreatedByPartialWrite(t *testing.T) {
	ctl, path := newTest(t, seedActiveZero)
	res, err := ctl.BuildPlanAndRemember(plan.Request{Mode: u8(1)})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := ctl.Confirm(res.PlanID, res.Digest); err != nil {
		t.Fatal(err)
	}
	if err := ctl.ArmFault(0, FaultPartialStep); err != nil {
		t.Fatal(err)
	}
	if _, err := ctl.Step(); err != nil {
		t.Fatal(err)
	}
	img, _ := model.Load(path)
	// Target 0x0001 burned bits 1..8 (first half of the 15 burns), so bit 1 is
	// now permanently 0: data == 0xFE01.
	if img.Banks[1].Data != 0xFE01 {
		t.Fatalf("partial data = %04X", img.Banks[1].Data)
	}
	// A different target mode 2 (0x0002) needs bit 1 back at 1. Replanning from
	// the real image must see the new conflict and skip bank 1.
	replan, _, err := ctl.Recover(plan.Request{Mode: u8(2)})
	if err != nil {
		t.Fatal(err)
	}
	if replan.Status != plan.StatusReady || replan.SelectedBank != 2 {
		t.Fatalf("replan = %s bank %d (%s), want bank 2", replan.Status, replan.SelectedBank, replan.Message)
	}
	if len(replan.Skipped) != 1 || replan.Skipped[0].Index != 1 {
		t.Fatalf("skipped = %+v, want bank 1", replan.Skipped)
	}
	conf := replan.Skipped[0].Conflicts
	if len(conf) == 0 || conf[0].ConflictBits[0] != 1 {
		t.Fatalf("replan must report the newly burned bit 1: %+v", conf)
	}
	// The same target replan (fresh preview) uses only the remaining bits.
	same, err := ctl.BuildPlan(plan.Request{Mode: u8(1)})
	if err != nil {
		t.Fatal(err)
	}
	if same.SelectedBank != 1 {
		t.Fatalf("same-target replan selected %d, want 1", same.SelectedBank)
	}
}

func TestFaultAfterStepStopsButKeepsCompletedStep(t *testing.T) {
	ctl, path := newTest(t, seedActiveZero)
	res, err := ctl.BuildPlanAndRemember(plan.Request{Mode: u8(1)})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := ctl.Confirm(res.PlanID, res.Digest); err != nil {
		t.Fatal(err)
	}
	// Fault after the data step: data is persisted, then the session stops.
	if err := ctl.ArmFault(0, FaultAfterStep); err != nil {
		t.Fatal(err)
	}
	sess, err := ctl.Step()
	if err != nil {
		t.Fatal(err)
	}
	if sess.Status != SessionFaulted {
		t.Fatalf("status = %s", sess.Status)
	}
	if sess.NextStep != 1 {
		t.Fatalf("next step = %d, want 1 (data step completed then faulted)", sess.NextStep)
	}
	img, _ := model.Load(path)
	if img.Banks[1].Data != 0x0001 {
		t.Fatalf("data = %04X, want 0001", img.Banks[1].Data)
	}
	if img.Banks[1].Commit != 1 {
		t.Fatal("commit must remain 1")
	}
	if img.ActiveBank() != 0 {
		t.Fatal("active must remain 0")
	}
	// Faulted session cannot step further.
	if _, err := ctl.Step(); err == nil {
		t.Fatal("faulted session must not step")
	}
}

func TestPartialParityWritePreservesZeros(t *testing.T) {
	// Bank 1 data already equals the target 0x0001 but parity is still blank,
	// as if a previous data write completed and the session stopped before
	// parity. So the plan contains only parity, verify, commit.
	ctl, path := newTest(t, func(img *model.Image) {
		img.Banks[0] = model.Bank{Data: 0x0000, Parity: 0x0, Commit: 0}
		img.Banks[1] = model.Bank{Data: 0x0001, Parity: 0xF, Commit: 1}
	})
	res, err := ctl.BuildPlanAndRemember(plan.Request{Mode: u8(1)})
	if err != nil {
		t.Fatal(err)
	}
	if res.Status != plan.StatusReady {
		t.Fatalf("plan = %s (%s)", res.Status, res.Message)
	}
	if _, err := ctl.Confirm(res.PlanID, res.Digest); err != nil {
		t.Fatal(err)
	}
	parityIdx := -1
	for i, s := range res.Steps {
		if s.Kind == plan.KindWriteParity {
			parityIdx = i
		}
	}
	if parityIdx != 0 {
		t.Fatalf("parity step index = %d, want 0: %+v", parityIdx, res.Steps)
	}
	// Run any data step first if present.
	for i := 0; i < parityIdx; i++ {
		if _, err := ctl.Step(); err != nil {
			t.Fatal(err)
		}
	}
	if err := ctl.ArmFault(parityIdx, FaultPartialStep); err != nil {
		t.Fatal(err)
	}
	sess, err := ctl.Step()
	if err != nil {
		t.Fatal(err)
	}
	if sess.Status != SessionFaulted {
		t.Fatalf("status = %s", sess.Status)
	}
	img, _ := model.Load(path)
	// Parity 0xF = 1111; the parity step burns bits 1,2,3 (target 0x1).
	// A partial write burns the first 2 of those (bits 1,2), leaving 1001 = 0x9.
	if img.Banks[1].Parity != 0x9 {
		t.Fatalf("partial parity = %X, want 9", img.Banks[1].Parity)
	}
	if img.Banks[1].Commit != 1 {
		t.Fatal("commit must remain 1")
	}
}

func u8(v uint8) *uint8 { return &v }
