package app

import (
	"sync"
	"testing"
	"time"
)

func testServer() *Server {
	s := New(Options{Bytes: 64 * 1024, GenerationDelay: 5 * time.Millisecond, Chunks: 4})
	s.SetTarget(Target{ID: "layout", Supports: []string{"text/plain", "application/x-fragment"}, Placement: "layout-drop-1"})
	return s
}

func mustBegin(t *testing.T, s *Server, id string, formats ...string) Snapshot {
	t.Helper()
	fs := formats
	if len(fs) == 0 {
		fs = []string{"text/plain", "application/x-fragment"}
	}
	m, err := s.Begin(Metadata{ID: id, Title: "fragment", Source: "source", Formats: fs, Bytes: 64 * 1024})
	if err != nil {
		t.Fatalf("begin %s: %v", id, err)
	}
	return m
}

func TestSelectFormatPriority(t *testing.T) {
	if f, ok := SelectFormat([]string{"text/plain", "application/x-fragment"}, []string{"text/plain", "application/x-fragment"}); !ok || f != "application/x-fragment" {
		t.Fatalf("normal case: got %q %v, want application/x-fragment", f, ok)
	}
	if f, ok := SelectFormat([]string{"text/plain"}, []string{"text/plain", "application/x-fragment"}); !ok || f != "text/plain" {
		t.Fatalf("plain fallback: got %q %v", f, ok)
	}
	if f, ok := SelectFormat([]string{"application/x-fragment"}, []string{"text/plain"}); ok {
		t.Fatalf("unsupported format must not be selected: %q", f)
	}
}

func TestBeginIsMetadataOnly(t *testing.T) {
	s := testServer()
	before := time.Now()
	got := mustBegin(t, s, "s1")
	if got.State != StateAdvertising || got.HasContent || got.Accepted {
		t.Fatalf("begin must not generate: %+v", got)
	}
	if time.Since(before) > 5*time.Millisecond {
		t.Fatalf("begin paid export cost")
	}
	if len(s.List()) != 1 {
		t.Fatalf("want 1 session")
	}
}

func TestNormalCaseGeneratesAfterAcceptOnly(t *testing.T) {
	s := testServer()
	mustBegin(t, s, "s1")
	if sn, _ := s.Get("s1"); sn.HasContent {
		t.Fatal("content before accept")
	}
	format, err := s.Accept("s1", ImportRequest{TargetID: "layout", Placement: "drop-1", Supported: []string{"text/plain", "application/x-fragment"}})
	if err != nil || format != "application/x-fragment" {
		t.Fatalf("accept: format=%q err=%v", format, err)
	}
	sn, err := s.WaitForGenerated("s1", 2*time.Second)
	if err != nil || sn.State != StateReady || !sn.HasContent {
		t.Fatalf("ready: %+v err=%v", sn, err)
	}
	content, err := s.Complete("s1", ImportRequest{TargetID: "layout", Placement: "drop-1"})
	if err != nil {
		t.Fatalf("complete: %v", err)
	}
	if len(content) == 0 {
		t.Fatal("empty content")
	}
	if _, err := s.Complete("s1", ImportRequest{TargetID: "layout", Placement: "drop-1"}); err == nil {
		t.Fatal("second import must fail")
	}
}

func TestCancelBeforeAcceptNeverGenerates(t *testing.T) {
	s := testServer()
	mustBegin(t, s, "s1")
	if err := s.Cancel("s1", "drag-abort", false); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Accept("s1", ImportRequest{TargetID: "layout", Placement: "drop-1"}); err == nil {
		t.Fatal("accept after cancel must fail")
	}
	sn, _ := s.Get("s1")
	if sn.HasContent || sn.State != StateCancelled {
		t.Fatalf("cancel generated content: %+v", sn)
	}
}

func TestCancelDuringGenerationReleasesWaiter(t *testing.T) {
	s := New(Options{Bytes: 64 * 1024, GenerationDelay: 50 * time.Millisecond, Chunks: 4})
	s.SetTarget(Target{ID: "layout", Supports: []string{"text/plain", "application/x-fragment"}, Placement: "layout-drop-1"})
	mustBegin(t, s, "s1")
	if _, err := s.Accept("s1", ImportRequest{TargetID: "layout", Placement: "drop-1"}); err != nil {
		t.Fatal(err)
	}
	done := make(chan Snapshot, 1)
	go func() {
		sn, _ := s.WaitForGenerated("s1", time.Second)
		done <- sn
	}()
	time.Sleep(10 * time.Millisecond)
	if err := s.Cancel("s1", "drag-abort", true); err != nil {
		t.Fatal(err)
	}
	select {
	case sn := <-done:
		if sn.State != StateCancelled || sn.HasContent {
			t.Fatalf("cancel mid-generation left waiter with %+v", sn)
		}
	case <-time.After(time.Second):
		t.Fatal("waiter not released after cancel")
	}
	if _, err := s.Complete("s1", ImportRequest{TargetID: "layout", Placement: "drop-1"}); err == nil {
		t.Fatal("cancelled session must not deliver")
	}
}

func TestGenerationTerminatesWithoutTarget(t *testing.T) {
	s := New(Options{Bytes: 64 * 1024, GenerationDelay: 100 * time.Millisecond, Chunks: 4})
	s.SetTarget(Target{ID: "layout", Supports: []string{"text/plain", "application/x-fragment"}, Placement: "layout-drop-1"})
	mustBegin(t, s, "s1")
	if _, err := s.Accept("s1", ImportRequest{TargetID: "layout", Placement: "drop-1"}); err != nil {
		t.Fatal(err)
	}
	// Target leaves while generation is in flight.
	if err := s.Cancel("s1", "target-gone", true); err != nil {
		t.Fatal(err)
	}
	sn, err := s.WaitForGenerated("s1", time.Second)
	if err != nil {
		t.Fatalf("wait: %v", err)
	}
	if sn.State != StateCancelled || sn.HasContent {
		t.Fatalf("no-target generation must terminate: %+v", sn)
	}
}

func TestCloseSourceConfirmedStillImportsOnce(t *testing.T) {
	s := testServer()
	mustBegin(t, s, "s1")
	if _, err := s.Accept("s1", ImportRequest{TargetID: "layout", Placement: "drop-1"}); err != nil {
		t.Fatal(err)
	}
	if err := s.CloseSource("s1"); err != nil {
		t.Fatal(err)
	}
	sn, err := s.WaitForGenerated("s1", time.Second)
	if err != nil || sn.State != StateReady || !sn.SourceClosed {
		t.Fatalf("confirmed generation should finish after source close: %+v err=%v", sn, err)
	}
	if _, err := s.Complete("s1", ImportRequest{TargetID: "layout", Placement: "drop-1"}); err != nil {
		t.Fatalf("complete after source close: %v", err)
	}
	if _, err := s.Complete("s1", ImportRequest{TargetID: "layout", Placement: "drop-1"}); err != ErrAlreadyDone {
		t.Fatalf("second import err=%v", err)
	}
}

func TestCloseSourceUnconfirmedInvalidates(t *testing.T) {
	s := testServer()
	mustBegin(t, s, "s1")
	if err := s.CloseSource("s1"); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Accept("s1", ImportRequest{TargetID: "layout", Placement: "drop-1"}); err == nil {
		t.Fatal("unconfirmed session must be invalid after source close")
	}
	sn, _ := s.Get("s1")
	if sn.State != StateInvalid || sn.HasContent {
		t.Fatalf("invalid state: %+v", sn)
	}
}

func TestStaleResultCannotLandOnNewPlacement(t *testing.T) {
	s := testServer()
	mustBegin(t, s, "s1")
	if _, err := s.Accept("s1", ImportRequest{TargetID: "layout", Placement: "drop-1"}); err != nil {
		t.Fatal(err)
	}
	if err := s.Cancel("s1", "drag-abort", true); err != nil {
		t.Fatal(err)
	}
	mustBegin(t, s, "s2")
	if _, err := s.Accept("s2", ImportRequest{TargetID: "layout", Placement: "drop-2"}); err != nil {
		t.Fatal(err)
	}
	if sn, _ := s.WaitForGenerated("s2", time.Second); sn.State != StateReady {
		t.Fatalf("s2 not ready: %+v", sn)
	}
	if _, err := s.Complete("s1", ImportRequest{TargetID: "layout", Placement: "drop-2"}); err == nil {
		t.Fatal("canceled s1 must never land on drop-2")
	}
	if _, err := s.Complete("s2", ImportRequest{TargetID: "layout", Placement: "drop-1"}); err == nil {
		t.Fatal("s2 must not land on s1's placement")
	}
	if _, err := s.Complete("s2", ImportRequest{TargetID: "layout", Placement: "drop-2"}); err != nil {
		t.Fatalf("s2 should land on drop-2: %v", err)
	}
}

func TestGateControlsCompletionOrder(t *testing.T) {
	s := testServer()
	mustBegin(t, s, "s1")
	mustBegin(t, s, "s2")
	g1 := NewGate(false)
	g2 := NewGate(false)
	if err := s.SetGate("s1", g1); err != nil {
		t.Fatal(err)
	}
	if err := s.SetGate("s2", g2); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Accept("s1", ImportRequest{TargetID: "layout", Placement: "drop-1"}); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Accept("s2", ImportRequest{TargetID: "layout", Placement: "drop-2"}); err != nil {
		t.Fatal(err)
	}
	// Let s2 finish first even though s1 started first.
	g2.Open()
	sn, _ := s.WaitForGenerated("s2", time.Second)
	if sn.State != StateReady {
		t.Fatalf("s2 should be ready first: %+v", sn)
	}
	if sn1, _ := s.Get("s1"); sn1.State != StateGenerating {
		t.Fatalf("s1 should still be generating: %+v", sn1)
	}
	g1.Open()
	if sn1, _ := s.WaitForGenerated("s1", time.Second); sn1.State != StateReady {
		t.Fatalf("s1 should be ready: %+v", sn1)
	}
}

func TestConcurrentCompleteOnlyOnce(t *testing.T) {
	s := testServer()
	mustBegin(t, s, "s1")
	if _, err := s.Accept("s1", ImportRequest{TargetID: "layout", Placement: "drop-1"}); err != nil {
		t.Fatal(err)
	}
	if sn, _ := s.WaitForGenerated("s1", 2*time.Second); sn.State != StateReady {
		t.Fatal("not ready")
	}
	var wg sync.WaitGroup
	var mu sync.Mutex
	success := 0
	for i := 0; i < 10; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			if _, err := s.Complete("s1", ImportRequest{TargetID: "layout", Placement: "drop-1"}); err == nil {
				mu.Lock()
				success++
				mu.Unlock()
			}
		}()
	}
	wg.Wait()
	if success != 1 {
		t.Fatalf("exactly one import expected, got %d", success)
	}
}
