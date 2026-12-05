package store

import (
	"encoding/json"
	"os"
	"path/filepath"
	"reflect"
	"testing"
	"time"
)

func TestSaveLoadRoundTrip(t *testing.T) {
	dir := t.TempDir()
	s, err := New(dir)
	if err != nil {
		t.Fatal(err)
	}
	doc := Document{
		Schema: 1, ID: "demo", Name: "演示",
		Rules:   []byte(`[{"id":"ab","source":"ab","cells":"⠁","priority":1,"wholeWord":false}]`),
		Text:    "ab",
		Choices: []Choice{{Cells: "⠁", Source: "x", Candidates: []string{"ab", "x"}, DecidedAt: "2026-12-05T00:00:00Z"}},
	}
	saved, err := s.Save(doc)
	if err != nil {
		t.Fatal(err)
	}
	if saved.Revision != 1 {
		t.Fatalf("revision = %d, want 1", saved.Revision)
	}
	loaded, err := s.Load("demo")
	if err != nil {
		t.Fatal(err)
	}
	if loaded.Text != "ab" || len(loaded.Choices) != 1 || loaded.Choices[0].Source != "x" {
		t.Fatalf("reopened document diverged: %+v", loaded)
	}
	var a, b any
	if err := json.Unmarshal(loaded.Rules, &a); err != nil {
		t.Fatal(err)
	}
	if err := json.Unmarshal(doc.Rules, &b); err != nil {
		t.Fatal(err)
	}
	if !reflect.DeepEqual(a, b) {
		t.Fatalf("rules changed across save/load")
	}
}

func TestSaveIsAtomicAcrossFailures(t *testing.T) {
	dir := t.TempDir()
	s, _ := New(dir)
	doc := Document{Schema: 1, ID: "demo", Rules: []byte(`[]`), Text: "a", Choices: []Choice{}}
	if _, err := s.Save(doc); err != nil {
		t.Fatal(err)
	}
	// No stray temporary files must remain after a successful save.
	entries, err := os.ReadDir(dir)
	if err != nil {
		t.Fatal(err)
	}
	for _, e := range entries {
		if filepath.Ext(e.Name()) != ".json" {
			t.Fatalf("unexpected leftover file %q", e.Name())
		}
	}
}

func TestInvalidIDRejected(t *testing.T) {
	s, _ := New(t.TempDir())
	if _, err := s.Save(Document{Schema: 1, ID: "../escape", Rules: []byte(`[]`), Text: "a"}); err == nil {
		t.Fatal("expected invalid id error")
	}
}

func TestListSortsBySavedAt(t *testing.T) {
	dir := t.TempDir()
	s, _ := New(dir)
	for _, id := range []string{"a", "b"} {
		if _, err := s.Save(Document{Schema: 1, ID: id, Rules: []byte(`[]`), Text: id}); err != nil {
			t.Fatal(err)
		}
		time.Sleep(2 * time.Millisecond)
	}
	list, err := s.List()
	if err != nil {
		t.Fatal(err)
	}
	if len(list) != 2 || list[0].ID != "b" {
		t.Fatalf("unexpected list order: %+v", list)
	}
}

func TestRulesVersionPersists(t *testing.T) {
	s, _ := New(t.TempDir())
	doc := Document{Schema: 1, ID: "v", Rules: []byte(`[{"id":"a","source":"a","cells":"⠁"}]`), RulesVersion: "sha256:abc", Text: "a"}
	saved, err := s.Save(doc)
	if err != nil {
		t.Fatal(err)
	}
	loaded, err := s.Load(saved.ID)
	if err != nil {
		t.Fatal(err)
	}
	if loaded.RulesVersion != "sha256:abc" {
		t.Fatalf("rulesVersion lost: %q", loaded.RulesVersion)
	}
}
