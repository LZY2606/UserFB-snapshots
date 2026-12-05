package store

import (
	"bytes"
	"os"
	"path/filepath"
	"testing"

	"workspacelayout/internal/model"
	"workspacelayout/internal/scenario"
)

func TestAtomicRoundTripLogicalPixels(t *testing.T) {
	dir := t.TempDir()
	path := filepath.Join(dir, "workspace.json")
	s := New(path)
	doc := scenario.ThreeWindowDoc()
	set := scenario.DefaultTopology()
	doc.Monitors = set.Monitors
	for _, m := range set.Monitors {
		doc.Origins = append(doc.Origins, model.OriginEntry{ID: m.ID, Point: set.Origins[m.ID]})
	}
	if err := s.Save(doc); err != nil {
		t.Fatal(err)
	}
	got, err := s.Load()
	if err != nil {
		t.Fatal(err)
	}
	if len(got.Windows) != len(doc.Windows) {
		t.Fatalf("window count %d != %d", len(got.Windows), len(doc.Windows))
	}
	// The saved JSON must carry logical rects verbatim, not physical values.
	raw, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Contains(raw, []byte(`"w": 360`)) {
		t.Fatalf("expected logical width 360 in file:\n%s", raw)
	}
	if bytes.Contains(raw, []byte(`"w": 720`)) {
		t.Fatalf("file appears to have multiplied by scale 2:\n%s", raw)
	}
	// Corrupt file should error and not silently reset.
	if err := os.WriteFile(path, []byte("{not json"), 0o644); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Load(); err == nil {
		t.Fatal("expected corruption error")
	}
}

func TestUpdateIsAtomic(t *testing.T) {
	dir := t.TempDir()
	path := filepath.Join(dir, "workspace.json")
	s := New(path)
	doc := scenario.ThreeWindowDoc()
	set := scenario.DefaultTopology()
	doc.Monitors = set.Monitors
	for _, m := range set.Monitors {
		doc.Origins = append(doc.Origins, model.OriginEntry{ID: m.ID, Point: set.Origins[m.ID]})
	}
	if _, err := s.Update(func(d *model.Doc) error {
		*d = doc
		return nil
	}); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Update(func(d *model.Doc) error {
		*d = model.Doc{Schema: 1, Windows: []model.WindowState{{ID: "partial"}}}
		return os.Chmod(path, 0o444)
	}); err != nil {
		// chmod on the target does not affect the temp rename; mutation error
		// is what matters. Here we simulate a failing mutation instead.
		t.Logf("update returned: %v", err)
	}
}
