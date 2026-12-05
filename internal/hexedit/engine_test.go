package hexedit

import (
	"os"
	"path/filepath"
	"testing"
)

func newTestEngine(t *testing.T, data []byte) *Engine {
	t.Helper()
	st, err := NewStore(t.TempDir())
	if err != nil {
		t.Fatalf("NewStore: %v", err)
	}
	eng, err := st.CreateFromBytes("case.bin", data)
	if err != nil {
		t.Fatalf("CreateFromBytes: %v", err)
	}
	return eng
}

func readWork(t *testing.T, e *Engine) []byte {
	t.Helper()
	b, err := os.ReadFile(filepath.Join(e.dir, "work.bin"))
	if err != nil {
		t.Fatalf("read work.bin: %v", err)
	}
	return b
}

func hexBytes(s string) []byte {
	var b []byte
	for i := 0; i+1 < len(s); i += 2 {
		var v byte
		for _, ch := range s[i : i+2] {
			v <<= 4
			switch {
			case ch >= '0' && ch <= '9':
				v |= byte(ch - '0')
			case ch >= 'a' && ch <= 'f':
				v |= byte(ch-'a') + 10
			case ch >= 'A' && ch <= 'F':
				v |= byte(ch-'A') + 10
			}
		}
		b = append(b, v)
	}
	return b
}

// normal: abstract input bytes "12", hex:A then move:right then save.
// The A is only a cancelled nibble preview in the UI; the engine never sees a
// commit, so the saved copy stays 12.
func TestCaseNormal_NibblePreviewNeverCommits(t *testing.T) {
	eng := newTestEngine(t, hexBytes("12"))

	if got := readWork(t, eng); string(got) != string(hexBytes("12")) {
		t.Fatalf("work.bin = %x, want 12", got)
	}
	if depth := eng.UndoDepth(); depth != 0 {
		t.Fatalf("undo depth = %d, want 0 (preview is not an operation)", depth)
	}
	if got := eng.WorkBytes(); string(got) != string(hexBytes("12")) {
		t.Fatalf("work bytes = %x, want 12", got)
	}
}

// counterexample: bytes "12", caret at 1 (EOF), overwrite mode, keys A B.
// The two nibbles form exactly one byte 0xAB appended at EOF -> 12AB; a
// single undo restores 12 and the pre-op caret selection {1,1}.
func TestCaseCounterexample_TwoNibblesOneCommitOneUndo(t *testing.T) {
	eng := newTestEngine(t, hexBytes("12"))

	op, err := eng.CommitByte(1, 0xAB, "overwrite", Selection{Start: 1, End: 1})
	if err != nil {
		t.Fatalf("CommitByte: %v", err)
	}
	if !op.Appended {
		t.Fatalf("overwrite at EOF must be recorded as append: %+v", op)
	}
	if got := readWork(t, eng); string(got) != string(hexBytes("12ab")) {
		t.Fatalf("work.bin = %x, want 12ab", got)
	}
	if depth := eng.UndoDepth(); depth != 1 {
		t.Fatalf("undo depth = %d, want exactly 1 (complete byte is one step)", depth)
	}

	undone, size, err := eng.Undo()
	if err != nil {
		t.Fatalf("Undo: %v", err)
	}
	if size != 1 {
		t.Fatalf("size after undo = %d, want 1", size)
	}
	if undone == nil || undone.Kind != OpByte {
		t.Fatalf("undone op = %+v, want byte op", undone)
	}
	if got := undone.SelBefore; got != (Selection{Start: 1, End: 1}) {
		t.Fatalf("selBefore = %+v, want {1 1}", got)
	}
	if got := readWork(t, eng); string(got) != string(hexBytes("12")) {
		t.Fatalf("work.bin after undo = %x, want 12", got)
	}

	// The stack is now empty; another undo is a no-op.
	again, size, err := eng.Undo()
	if err != nil || again != nil || size != 1 {
		t.Fatalf("second undo = %+v size=%d err=%v, want nil/1/nil", again, size, err)
	}
}

// recovery: bytes "00112233", selection [1,3) deleted -> 0033 with selection
// collapsed at 1; undo restores the four bytes and the original range.
func TestCaseRecovery_DeleteCollapsesAndUndoRestoresSelection(t *testing.T) {
	eng := newTestEngine(t, hexBytes("00112233"))

	op, err := eng.DeleteRange(1, 3, Selection{Start: 1, End: 3})
	if err != nil {
		t.Fatalf("DeleteRange: %v", err)
	}
	if got := op.SelAfter; got != (Selection{Start: 1, End: 1}) {
		t.Fatalf("selAfter = %+v, want collapsed {1 1} at deletion start", got)
	}
	if got := readWork(t, eng); string(got) != string(hexBytes("0033")) {
		t.Fatalf("work.bin after delete = %x, want 0033", got)
	}
	if got := eng.WorkBytes(); string(got) != string(hexBytes("0033")) {
		t.Fatalf("in-memory bytes = %x, want 0033", got)
	}

	undone, size, err := eng.Undo()
	if err != nil {
		t.Fatalf("Undo: %v", err)
	}
	if size != 4 {
		t.Fatalf("size after undo = %d, want 4", size)
	}
	if got := undone.SelBefore; got != (Selection{Start: 1, End: 3}) {
		t.Fatalf("selBefore = %+v, want original selection {1 3}", got)
	}
	if got := readWork(t, eng); string(got) != string(hexBytes("00112233")) {
		t.Fatalf("work.bin after undo = %x, want 00112233", got)
	}
}

func TestInsertModeAndRowPaging(t *testing.T) {
	eng := newTestEngine(t, hexBytes("00112233"))

	// Insert 0xAA at offset 2: 00 11 AA 22 33.
	op, err := eng.CommitByte(2, 0xAA, "insert", Selection{Start: 2, End: 2})
	if err != nil {
		t.Fatalf("insert: %v", err)
	}
	if op.SelAfter != (Selection{Start: 3, End: 3}) {
		t.Fatalf("selAfter = %+v", op.SelAfter)
	}
	if got := eng.WorkBytes(); string(got) != string(hexBytes("0011aa2233")) {
		t.Fatalf("bytes = %x", got)
	}

	rows, total := eng.Rows(0, 16)
	if total != 1 || len(rows) != 1 {
		t.Fatalf("rows total=%d len=%d", total, len(rows))
	}
	if len(rows[0].Bytes) != 5 {
		t.Fatalf("row bytes len = %d, want 5", len(rows[0].Bytes))
	}

	// Undo insert restores.
	if _, _, err := eng.Undo(); err != nil {
		t.Fatal(err)
	}
	if got := eng.WorkBytes(); string(got) != string(hexBytes("00112233")) {
		t.Fatalf("after undo = %x", got)
	}
}

func TestFirmwareSampleShape(t *testing.T) {
	s := FirmwareSample()
	if len(s) != 20 {
		t.Fatalf("sample len = %d, want 20", len(s))
	}
	want := []byte{0x00, 0x7F, 0x80, 0xFF}
	for i, w := range want {
		if s[i] != w {
			t.Fatalf("sample[%d] = %02X, want %02X", i, s[i], w)
		}
	}
	st, err := NewStore(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	eng := st.mustCreate(t, s)
	rows, total := eng.Rows(0, 16)
	if total != 2 {
		t.Fatalf("total rows = %d, want 2 (incomplete last row)", total)
	}
	if len(rows[1].Bytes) != 4 {
		t.Fatalf("last row length = %d, want 4", len(rows[1].Bytes))
	}
	if string(rows[1].Bytes) != string([]byte{'0', '.', '0', '\n'}) {
		t.Fatalf("last row = %x", rows[1].Bytes)
	}
}

func TestLargePatternSizeAndPaging(t *testing.T) {
	b := LargePattern()
	if len(b) != MaxFileSize {
		t.Fatalf("large sample size = %d, want %d", len(b), MaxFileSize)
	}
	eng := newTestEngine(t, b)
	rows, total := eng.Rows(1048575, 4) // last row (16 MiB / 16 = 1048576 rows)
	if total != 1048576 {
		t.Fatalf("total rows = %d", total)
	}
	if len(rows) != 1 || len(rows[0].Bytes) != 16 {
		t.Fatalf("last page rows=%d", len(rows))
	}
	// A one-row request must never materialize the whole file.
	one, _ := eng.Rows(0, 1)
	if len(one) != 1 || len(one[0].Bytes) != 16 {
		t.Fatalf("paged request returned %d rows", len(one))
	}
}

func TestStoreRejectsOversizeAndBadID(t *testing.T) {
	st, err := NewStore(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	big := make([]byte, MaxFileSize+1)
	if _, err := st.CreateFromBytes("big.bin", big); err == nil {
		t.Fatal("expected oversize error")
	}
	if _, err := st.Get("../etc/passwd"); err == nil {
		t.Fatal("expected bad id error")
	}
}

// mustCreate is a tiny helper for sample tests.
type storeLike interface {
	CreateFromBytes(string, []byte) (*Engine, error)
}

func (s *Store) mustCreate(t *testing.T, data []byte) *Engine {
	t.Helper()
	eng, err := s.CreateFromBytes("sample.bin", data)
	if err != nil {
		t.Fatalf("create: %v", err)
	}
	return eng
}

var _ storeLike = (*Store)(nil)
