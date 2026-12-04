package wizard

import (
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"sync"
	"testing"
	"time"
)

func repoRoot(t *testing.T) string {
	t.Helper()
	_, file, _, ok := runtime.Caller(0)
	if !ok {
		t.Fatal("runtime.Caller failed")
	}
	return filepath.Clean(filepath.Join(filepath.Dir(file), "..", ".."))
}

func shaHex(b []byte) string {
	s := sha256.Sum256(b)
	return hex.EncodeToString(s[:])
}

// eventSink collects events into a buffered channel.
func eventSink(ch chan Event) EventSink {
	return func(ev Event) {
		select {
		case ch <- ev:
		default:
		}
	}
}

func waitEvent(t *testing.T, ch <-chan Event, pred func(Event) bool, timeout time.Duration) Event {
	t.Helper()
	deadline := time.Now().Add(timeout)
	var seen int
	for time.Now().Before(deadline) {
		select {
		case ev := <-ch:
			seen++
			if pred(ev) {
				return ev
			}
		case <-time.After(20 * time.Millisecond):
		}
	}
	t.Fatalf("timed out waiting for event (seen %d events)", seen)
	return Event{}
}

func openTestEngine(t *testing.T, root string, ch chan Event) *Engine {
	t.Helper()
	e, err := Open(root, eventSink(ch))
	if err != nil {
		t.Fatalf("Open: %v", err)
	}
	return e
}

func mustWrite(t *testing.T, p, content string, mode os.FileMode) {
	t.Helper()
	if err := os.MkdirAll(filepath.Dir(p), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(p, []byte(content), mode); err != nil {
		t.Fatal(err)
	}
	if err := os.Chmod(p, mode); err != nil {
		t.Fatal(err)
	}
}

func mustRead(t *testing.T, p string) []byte {
	t.Helper()
	b, err := os.ReadFile(p)
	if err != nil {
		t.Fatal(err)
	}
	return b
}

func fileMode(t *testing.T, p string) uint32 {
	t.Helper()
	info, err := os.Lstat(p)
	if err != nil {
		t.Fatal(err)
	}
	return uint32(info.Mode().Perm())
}

func fileExists(p string) bool {
	_, err := os.Lstat(p)
	return err == nil
}

func isDir(p string) bool {
	info, err := os.Lstat(p)
	return err == nil && info.IsDir()
}

func containsStr(xs []string, want string) bool {
	for _, x := range xs {
		if x == want {
			return true
		}
	}
	return false
}

func TestSafeJoinContainment(t *testing.T) {
	root := t.TempDir()
	good, err := SafeJoin(root, "a/b/c.txt")
	if err != nil {
		t.Fatal(err)
	}
	if filepath.Dir(good) != filepath.Join(root, "a", "b") {
		t.Fatalf("unexpected join: %s", good)
	}
	for _, bad := range []string{"/etc/passwd", "../escape", "a/../../x", ".."} {
		if _, err := SafeJoin(root, bad); !errors.Is(err, ErrOutsideRoot) {
			t.Fatalf("SafeJoin(%q) error = %v, want ErrOutsideRoot", bad, err)
		}
	}
}

func TestLoadRealPackageVerifiesHashes(t *testing.T) {
	pkgDir := filepath.Join(repoRoot(t), "package")
	pkg, err := LoadPackage(pkgDir)
	if err != nil {
		t.Fatalf("LoadPackage: %v", err)
	}
	if pkg.Name != "intranet-desk" || len(pkg.Files) != 8 {
		t.Fatalf("unexpected package: %s v%s files=%d", pkg.Name, pkg.Version, len(pkg.Files))
	}
	var config *PackageFile
	for i := range pkg.Files {
		if pkg.Files[i].Kind == "config" {
			config = &pkg.Files[i]
		}
	}
	if config == nil || !config.Template {
		t.Fatal("expected a template config entry")
	}
	rendered := RenderTemplate([]byte("SERVER={{SERVER}} PORT={{PORT}}"), config.Values)
	if string(rendered) != "SERVER=intranet.example.internal PORT=8080" {
		t.Fatalf("template render wrong: %s", rendered)
	}
}

func TestFullPackageInstallAndModes(t *testing.T) {
	root := t.TempDir()
	pkgDir := filepath.Join(repoRoot(t), "package")
	ch := make(chan Event, 1024)
	e := openTestEngine(t, root, ch)
	plan, err := e.AttachPackage(pkgDir)
	if err != nil {
		t.Fatalf("AttachPackage: %v", err)
	}
	if len(plan.Groups.New) < 5 {
		t.Fatalf("expected several new-file entries, got %d", len(plan.Groups.New))
	}
	if len(plan.Groups.Config) != 1 {
		t.Fatalf("expected 1 config entry, got %d", len(plan.Groups.Config))
	}
	if plan.Disk.PeakBytes <= plan.Disk.NewContentBytes {
		t.Fatalf("peak should include headroom/state: %+v", plan.Disk)
	}

	if err := e.Run(RunOptions{DelayMS: 0}); err != nil {
		t.Fatalf("Run: %v", err)
	}
	waitEvent(t, ch, func(ev Event) bool { return ev.Type == "finished" }, 30*time.Second)
	j := e.SnapshotJournal()
	if j.Status != StatusCompleted {
		t.Fatalf("status = %s, conflicts=%+v", j.Status, j.Conflicts)
	}

	cfg, err := os.ReadFile(filepath.Join(root, "conf", "intranet.conf"))
	if err != nil {
		t.Fatalf("generated config missing: %v", err)
	}
	if !strings.Contains(string(cfg), "SERVER=intranet.example.internal") || strings.Contains(string(cfg), "{{") {
		t.Fatalf("config not rendered:\n%s", cfg)
	}
	launcher := filepath.Join(root, "bin", "intranet-desk")
	info, err := os.Lstat(launcher)
	if err != nil {
		t.Fatal(err)
	}
	if info.Mode().Perm() != 0o755 {
		t.Fatalf("launcher mode = %o, want 0755", info.Mode().Perm())
	}
	for _, rel := range []string{"version.txt", "data/servers.json", "docs/guide.txt", "assets/welcome.txt", "logs"} {
		if _, err := os.Lstat(filepath.Join(root, filepath.FromSlash(rel))); err != nil {
			t.Fatalf("expected %s: %v", rel, err)
		}
	}
	nodes, err := e.Tree()
	if err != nil || len(nodes) < 10 {
		t.Fatalf("tree nodes=%d err=%v", len(nodes), err)
	}
}

// TestNormalRollback mirrors materials/cases.json "normal".
func TestNormalRollbackRestoresBytesModeAndPreexistingDir(t *testing.T) {
	root := t.TempDir()
	mustWrite(t, filepath.Join(root, "cfg"), "old", 0o600)
	if err := os.MkdirAll(filepath.Join(root, "keepdir"), 0o755); err != nil {
		t.Fatal(err)
	}
	mustWrite(t, filepath.Join(root, "keepdir", "sentinel.txt"), "keep-me", 0o644)

	ch := make(chan Event, 1024)
	e := openTestEngine(t, root, ch)
	if _, err := e.AttachInline([]InlineStepSpec{
		{ID: "mkdir-keep", Kind: KindMkdir, Rel: "keepdir"},
		{ID: "backup-cfg", Kind: KindBackup, Rel: "cfg"},
		{ID: "write-cfg", Kind: KindWrite, Rel: "cfg", Content: "new"},
		{ID: "fail", Kind: KindFault, FaultMessage: "controlled fail"},
	}); err != nil {
		t.Fatal(err)
	}
	go func() { _ = e.Run(RunOptions{}) }()
	waitEvent(t, ch, func(ev Event) bool { return ev.Type == "finished" }, 30*time.Second)

	j := e.SnapshotJournal()
	if j.Status != StatusRolledBack {
		t.Fatalf("status=%s", j.Status)
	}
	if got := mustRead(t, filepath.Join(root, "cfg")); string(got) != "old" {
		t.Fatalf("cfg after rollback = %q, want old", got)
	}
	if mode := fileMode(t, filepath.Join(root, "cfg")); mode != 0o600 {
		t.Fatalf("cfg mode = %o, want 0600", mode)
	}
	if !fileExists(filepath.Join(root, "keepdir", "sentinel.txt")) {
		t.Fatal("preexisting sentinel missing")
	}
	if !isDir(filepath.Join(root, "keepdir")) {
		t.Fatal("preexisting directory deleted")
	}
	if len(j.Conflicts) != 0 {
		t.Fatalf("unexpected conflicts: %+v", j.Conflicts)
	}
	entries, _ := os.ReadDir(filepath.Join(root, StateDirName, "backups"))
	if len(entries) != 0 {
		t.Fatalf("backup artifacts remain: %v", entries)
	}
}

// TestCounterexampleKeepsExternalModification mirrors cases "counterexample".
func TestCounterexampleKeepsExternalModification(t *testing.T) {
	root := t.TempDir()
	ch := make(chan Event, 1024)
	e := openTestEngine(t, root, ch)
	if _, err := e.AttachInline([]InlineStepSpec{
		{ID: "write-new", Kind: KindWrite, Rel: "newfile", Content: "v1"},
		{ID: "gate", Kind: KindGate, GateName: "barrier"},
		{ID: "write-next", Kind: KindWrite, Rel: "next.txt", Content: "next"},
	}); err != nil {
		t.Fatal(err)
	}
	go func() { _ = e.Run(RunOptions{}) }()
	waitEvent(t, ch, func(ev Event) bool { return ev.Type == "gate-waiting" }, 10*time.Second)

	// External program modifies the target while the install is paused.
	mustWrite(t, filepath.Join(root, "newfile"), "v2", 0o644)
	e.Cancel()
	waitEvent(t, ch, func(ev Event) bool { return ev.Type == "finished" }, 30*time.Second)

	j := e.SnapshotJournal()
	if j.Status != StatusRollbackConflict {
		t.Fatalf("status=%s", j.Status)
	}
	if len(j.Conflicts) != 1 || j.Conflicts[0].Path != "newfile" || j.Conflicts[0].Type != ConflictExternalModified {
		t.Fatalf("unexpected conflicts: %+v", j.Conflicts)
	}
	if got := mustRead(t, filepath.Join(root, "newfile")); string(got) != "v2" {
		t.Fatalf("external modification not preserved: %q", got)
	}
	if fileExists(filepath.Join(root, "next.txt")) {
		t.Fatal("unexecuted next.txt should not exist")
	}
	if j.Conflicts[0].CurrentSHA != shaHex([]byte("v2")) || j.Conflicts[0].ExpectedSHA != shaHex([]byte("v1")) {
		t.Fatal("conflict hashes wrong")
	}

	cmp, err := e.Compare("newfile", "installed")
	if err != nil {
		t.Fatal(err)
	}
	if cmp.Equal || len(cmp.Rows) == 0 {
		t.Fatalf("compare should show divergence: %+v", cmp)
	}
}

// TestRecoveryAcrossRestart mirrors materials/cases.json "recovery".
func TestRecoveryAcrossRestart(t *testing.T) {
	root := t.TempDir()
	if err := os.MkdirAll(filepath.Join(root, "app"), 0o755); err != nil {
		t.Fatal(err)
	}
	mustWrite(t, filepath.Join(root, "app", "cfg"), "old2", 0o600)

	ch1 := make(chan Event, 1024)
	e1 := openTestEngine(t, root, ch1)
	if _, err := e1.AttachInline([]InlineStepSpec{
		{ID: "step1", Kind: KindMkdir, Rel: "app"},
		{ID: "step2", Kind: KindWrite, Rel: "app/cfg", Content: "new2"},
		{ID: "gate", Kind: KindGate, GateName: "crash-point"},
		{ID: "step3", Kind: KindWrite, Rel: "app/keep.txt", Content: "keep"},
	}); err != nil {
		t.Fatal(err)
	}
	go func() { _ = e1.Run(RunOptions{}) }()
	waitEvent(t, ch1, func(ev Event) bool { return ev.Type == "step-done" && ev.StepID == "step2" }, 10*time.Second)
	waitEvent(t, ch1, func(ev Event) bool { return ev.Type == "gate-waiting" }, 10*time.Second)
	// Simulate process interruption: abandon e1 (the Node checks SIGKILL the
	// real process; the journal is already durable after step2).

	ch2 := make(chan Event, 1024)
	var recMu sync.Mutex
	var recorded []Event
	sink2 := func(ev Event) {
		recMu.Lock()
		recorded = append(recorded, ev)
		recMu.Unlock()
		select {
		case ch2 <- ev:
		default:
		}
	}
	e2, err := Open(root, sink2)
	if err != nil {
		t.Fatal(err)
	}
	sum := e2.Summary()
	if !sum.Recoverable {
		t.Fatal("summary should mark the stale running journal recoverable")
	}
	if fmt.Sprint(sum.DoneIDs) != "[step1 step2]" {
		t.Fatalf("done ids = %v", sum.DoneIDs)
	}
	go func() { _ = e2.Run(RunOptions{Resume: true}) }()
	waitEvent(t, ch2, func(ev Event) bool { return ev.Type == "gate-waiting" }, 10*time.Second)
	if !e2.ReleaseGate("gate") {
		t.Fatal("release gate failed")
	}
	fin := waitEvent(t, ch2, func(ev Event) bool { return ev.Type == "finished" }, 30*time.Second)
	if fin.Status != StatusCompleted {
		t.Fatalf("resume finished status=%s", fin.Status)
	}

	// The recording sink keeps every event, including ones waitEvent consumed.
	recMu.Lock()
	all := append([]Event(nil), recorded...)
	recMu.Unlock()
	var started, skipped []string
	for _, ev := range all {
		if ev.Type == "step-start" {
			started = append(started, ev.StepID)
		}
		if ev.Type == "step-skip" {
			skipped = append(skipped, ev.StepID)
		}
	}
	for _, id := range started {
		if id == "step1" || id == "step2" {
			t.Fatalf("done step re-executed on resume: %v", started)
		}
	}
	if !containsStr(skipped, "step2") {
		t.Fatalf("expected step-skip for step2, got %v", skipped)
	}
	j := e2.SnapshotJournal()
	if j.Steps[1].Executions != 1 {
		t.Fatalf("step2 executions = %d, want 1", j.Steps[1].Executions)
	}
	if string(mustRead(t, filepath.Join(root, "app", "cfg"))) != "new2" {
		t.Fatal("cfg not new2 after resume")
	}
	if string(mustRead(t, filepath.Join(root, "app", "keep.txt"))) != "keep" {
		t.Fatal("step3 content missing")
	}
}

// TestManualRollbackAfterRestart verifies compensation from a loaded journal.
func TestManualRollbackAfterRestart(t *testing.T) {
	root := t.TempDir()
	if err := os.MkdirAll(filepath.Join(root, "app"), 0o755); err != nil {
		t.Fatal(err)
	}
	mustWrite(t, filepath.Join(root, "app", "cfg"), "old3", 0o644)

	ch1 := make(chan Event, 1024)
	e1 := openTestEngine(t, root, ch1)
	_, _ = e1.AttachInline([]InlineStepSpec{
		{ID: "step1", Kind: KindWrite, Rel: "app/cfg", Content: "new3"},
		{ID: "gate", Kind: KindGate, GateName: "g"},
	})
	go func() { _ = e1.Run(RunOptions{}) }()
	waitEvent(t, ch1, func(ev Event) bool { return ev.Type == "gate-waiting" }, 10*time.Second)

	ch2 := make(chan Event, 1024)
	e2 := openTestEngine(t, root, ch2)
	rep, err := e2.RollbackNow("manual-restart")
	if err != nil {
		t.Fatal(err)
	}
	if len(rep.Kept) != 0 {
		t.Fatalf("unexpected conflicts: %+v", rep.Kept)
	}
	if string(mustRead(t, filepath.Join(root, "app", "cfg"))) != "old3" {
		t.Fatal("cfg not restored after restart rollback")
	}
	if mode := fileMode(t, filepath.Join(root, "app", "cfg")); mode != 0o644 {
		t.Fatalf("mode=%o want 0644", mode)
	}
}

func TestLineDiffDetectsChanges(t *testing.T) {
	rows := LineDiff([]byte("a\nb\nc\n"), []byte("a\nB\nc\nd\n"))
	var adds, dels, equals int
	for _, r := range rows {
		switch r.Type {
		case "add":
			adds++
		case "del":
			dels++
		case "equal":
			equals++
		}
	}
	if equals != 2 || adds != 2 || dels != 1 {
		t.Fatalf("diff counts equal=%d add=%d del=%d rows=%+v", equals, adds, dels, rows)
	}
}
