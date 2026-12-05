package patch

import (
	"bytes"
	"os"
	"path/filepath"
	"testing"
)

func TestSplitLinesPreservesBytesAndEOL(t *testing.T) {
	raw := []byte("a\r\nb\nc\r\nd")
	lines := SplitLines(raw)
	if len(lines) != 4 {
		t.Fatalf("want 4 lines, got %d: %+v", len(lines), lines)
	}
	want := []Line{
		{Text: "a", EOL: "\r\n"},
		{Text: "b", EOL: "\n"},
		{Text: "c", EOL: "\r\n"},
		{Text: "d", EOL: ""},
	}
	for i := range want {
		if lines[i] != want[i] {
			t.Fatalf("line %d = %+v, want %+v", i+1, lines[i], want[i])
		}
	}
	if got := JoinLines(lines); !bytes.Equal(got, raw) {
		t.Fatalf("round trip changed bytes:\n got %q\nwant %q", got, raw)
	}
	if len(SplitLines(nil)) != 0 {
		t.Fatal("empty file should yield no lines")
	}
}

func TestMaterialNormalMapsOffsetThroughLCS(t *testing.T) {
	base := []byte("head\nx\ntail\n")
	work := []byte("new\nhead\nx\ntail\n")
	pf := &PatchFile{Hunks: []Hunk{{BaseStart: 2, BaseEnd: 2, Old: []string{"x"}, New: []string{"y"}}}}
	p := BuildPlan(base, work, pf, nil)
	if !p.OK {
		t.Fatal("plan not ok")
	}
	hp := p.HunkPlans[0]
	if hp.Status != "resolved" {
		t.Fatalf("status=%s message=%s", hp.Status, hp.Message)
	}
	if hp.Target == nil || *hp.Target != (Candidate{Start: 3, End: 3}) {
		t.Fatalf("target=%+v want [3,3]", hp.Target)
	}
	found23 := false
	for _, pr := range hp.Alignment {
		if pr.Base == 2 && pr.Work == 3 {
			found23 = true
		}
		if pr.Base == 2 && pr.Work == 2 {
			t.Fatal("base line 2 must not map to work line 2 (head)")
		}
	}
	if !found23 {
		t.Fatal("alignment missing base2->work3")
	}
	if !p.Resolvable {
		t.Fatal("normal plan should be resolvable")
	}
	if p.Preview[2].Text != "y" || p.Preview[2].N != 3 {
		t.Fatalf("preview line 3 = %+v", p.Preview[2])
	}
}

func TestMaterialCounterexampleAmbiguousCandidates(t *testing.T) {
	base := []byte("x\n")
	work := []byte("x\na\nx\n")
	pf := &PatchFile{Hunks: []Hunk{{BaseStart: 1, BaseEnd: 1, Old: []string{"x"}, New: []string{"z"}}}}
	p := BuildPlan(base, work, pf, nil)
	hp := p.HunkPlans[0]
	if hp.Status != "ambiguous" {
		t.Fatalf("status=%s want ambiguous", hp.Status)
	}
	got := []int{hp.Candidates[0].Start, hp.Candidates[1].Start}
	if len(hp.Candidates) != 2 || got[0] != 1 || got[1] != 3 {
		t.Fatalf("candidates=%+v want starts [1,3]", hp.Candidates)
	}
	if p.Resolvable {
		t.Fatal("ambiguous plan must not be resolvable")
	}

	// Choosing candidate 3 resolves and previews at line 3.
	p2 := BuildPlan(base, work, pf, ChoiceMap{0: 3})
	hp2 := p2.HunkPlans[0]
	if hp2.Status != "resolved" || hp2.Target.Start != 3 {
		t.Fatalf("choice 3 failed: %s target=%+v", hp2.Status, hp2.Target)
	}
	out := RenderResultBytes(work, p2.HunkPlans)
	if string(out) != "x\na\nz\n" {
		t.Fatalf("result=%q", out)
	}
}

func TestMaterialRecoveryOverlapRejected(t *testing.T) {
	lines := []string{"L1", "L2", "L3", "L4", "L5", "L6"}
	base := []byte(joinLF(lines))
	work := base
	pf := &PatchFile{Hunks: []Hunk{
		{BaseStart: 2, BaseEnd: 4, Old: []string{"L2", "L3", "L4"}, New: []string{"N2", "N3", "N4"}},
		{BaseStart: 4, BaseEnd: 5, Old: []string{"L4", "L5"}, New: []string{"N4", "N5"}},
	}}
	p := BuildPlan(base, work, pf, nil)
	if p.Resolvable {
		t.Fatal("overlapping batch must not be resolvable")
	}
	if len(p.Overlaps) != 1 {
		t.Fatalf("overlaps=%+v", p.Overlaps)
	}
	want := [2][2]int{{2, 4}, {4, 5}}
	if p.Overlaps[0].Intervals != want {
		t.Fatalf("intervals=%v want %v", p.Overlaps[0].Intervals, want)
	}
	if p.Preview != nil {
		t.Fatal("overlap must not produce preview")
	}
}

func TestAdjacentIntervalsAllowedAndEOLPreserved(t *testing.T) {
	dir := t.TempDir()
	workPath := filepath.Join(dir, "work.conf")
	stateDir := filepath.Join(dir, "state")
	// Mixed EOL + no final newline, hunk targets the LF line 4.
	original := []byte("# h\r\n# ins\nkey_a: 1\r\nkey_b: 2\nkey_c: 3\r\nkey_d: 4")
	if err := os.WriteFile(workPath, original, 0o644); err != nil {
		t.Fatal(err)
	}
	basePath := filepath.Join(dir, "base.conf")
	if err := os.WriteFile(basePath, []byte("# b\r\nkey_a: 1\r\nkey_b: 2\nkey_c: 3\r\nkey_d: 4\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	patchPath := filepath.Join(dir, "patch.json")
	patchJSON := []byte(`{"hunks":[[3,"key_b: 2","key_b: 20"]]}`)
	if err := os.WriteFile(patchPath, patchJSON, 0o644); err != nil {
		t.Fatal(err)
	}
	req := ApplyRequest{BasePath: basePath, WorkPath: workPath, PatchPath: patchPath, StateDir: stateDir}
	rec, err := Apply(req)
	if err != nil {
		t.Fatal(err)
	}
	if !rec.OK {
		t.Fatalf("apply rejected: %s %s", rec.Code, rec.Message)
	}
	want := []byte("# h\r\n# ins\nkey_a: 1\r\nkey_b: 20\nkey_c: 3\r\nkey_d: 4")
	got, _ := os.ReadFile(workPath)
	if !bytes.Equal(got, want) {
		t.Fatalf("output bytes mismatch:\n got %q\nwant %q", got, want)
	}
	ur, err := Undo(workPath, stateDir)
	if err != nil || !ur.OK {
		t.Fatalf("undo failed: %+v err=%v", ur, err)
	}
	restored, _ := os.ReadFile(workPath)
	if !bytes.Equal(restored, original) {
		t.Fatalf("undo did not restore bytes:\n got %q\nwant %q", restored, original)
	}
	// Second undo has no backup.
	ur2, _ := Undo(workPath, stateDir)
	if ur2.OK || ur2.Code != "no-backup" {
		t.Fatalf("second undo = %+v, want no-backup", ur2)
	}
}

func TestParsePatchForms(t *testing.T) {
	jsonPatch := []byte(`{"hunks":[[2,"x","y"],[[5,7],["a","b","c"],["A"]]]}`)
	pf, err := ParsePatch(jsonPatch)
	if err != nil {
		t.Fatal(err)
	}
	if len(pf.Hunks) != 2 {
		t.Fatalf("hunks=%d", len(pf.Hunks))
	}
	if pf.Hunks[0].BaseStart != 2 || pf.Hunks[0].BaseEnd != 2 || len(pf.Hunks[0].New) != 1 {
		t.Fatalf("hunk0=%+v", pf.Hunks[0])
	}
	h1 := pf.Hunks[1]
	if h1.BaseStart != 5 || h1.BaseEnd != 7 || len(h1.Old) != 3 || len(h1.New) != 1 {
		t.Fatalf("hunk1=%+v", h1)
	}

	textPatch := []byte("# comment\n@@ 2 @@\n-x\n+y\n\n@@ 5-6 @@\n-a\nb?\n")
	if _, err := ParsePatch(textPatch); err == nil {
		t.Fatal("text parser should reject a non +/- line")
	}
	textOK := []byte("@@ 5-6 @@\n-old a\n-old b\n+new a\n+new b\n")
	pf2, err := ParsePatch(textOK)
	if err != nil {
		t.Fatal(err)
	}
	if pf2.Hunks[0].BaseStart != 5 || pf2.Hunks[0].BaseEnd != 6 || len(pf2.Hunks[0].Old) != 2 {
		t.Fatalf("text hunk=%+v", pf2.Hunks[0])
	}
}

func TestAtomicWriteReplacesAndPreservesMode(t *testing.T) {
	dir := t.TempDir()
	dst := filepath.Join(dir, "f.conf")
	if err := os.WriteFile(dst, []byte("old"), 0o600); err != nil {
		t.Fatal(err)
	}
	if err := AtomicWriteFile(dst, []byte("new"), 0o600); err != nil {
		t.Fatal(err)
	}
	got, err := os.ReadFile(dst)
	if err != nil || string(got) != "new" {
		t.Fatalf("read=%q err=%v", got, err)
	}
	st, _ := os.Stat(dst)
	if st.Mode().Perm() != 0o600 {
		t.Fatalf("mode=%v", st.Mode().Perm())
	}
}

func joinLF(lines []string) string {
	out := ""
	for _, l := range lines {
		out += l + "\n"
	}
	return out
}
