package macro

import (
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func testCtx(root string) *Context {
	return &Context{
		Root:          root,
		DocumentRel:   "document.json",
		Fields:        map[string]any{"a": "A", "b": "B", "num": float64(42)},
		AllowedFields: map[string]bool{"a": true, "b": true, "num": true, "x": true},
		Grants: map[string]Grant{
			"g1": {ID: "g1", Name: "g.txt", RelPath: "attachments/g.txt"},
		},
		LoadAttachment: func(g Grant) ([]byte, error) { return []byte("ATT-" + g.ID), nil },
	}
}

func TestBenignInterpretationProducesConcretePlan(t *testing.T) {
	root := t.TempDir()
	src := `
		set("a", "hello")
		set("b", read("a") + "!")
		write("out/a.txt", read("b"))
		attach("g1")
		write("out/g.txt", attach("g1"))
		`
	eff, err := Run(src, testCtx(root))
	if err != nil {
		t.Fatalf("Run returned error: %v", err)
	}
	if len(eff.FieldChanges) != 2 {
		t.Fatalf("FieldChanges = %d, want 2", len(eff.FieldChanges))
	}
	if eff.FieldChanges[0].OldText != "A" || eff.FieldChanges[0].NewText != "hello" {
		t.Fatalf("change0 = %+v", eff.FieldChanges[0])
	}
	if eff.FieldChanges[1].NewText != "hello!" {
		t.Fatalf("change1 new = %q, want hello!", eff.FieldChanges[1].NewText)
	}
	if eff.FinalFields["b"] != "hello!" {
		t.Fatalf("FinalFields[b] = %v", eff.FinalFields["b"])
	}
	if len(eff.FileWrites) != 2 {
		t.Fatalf("FileWrites = %d, want 2", len(eff.FileWrites))
	}
	if string(eff.FileWrites[0].Content) != "hello!" {
		t.Fatalf("write0 content = %q", eff.FileWrites[0].Content)
	}
	if eff.FileWrites[0].RelPath != "out/a.txt" {
		t.Fatalf("write0 path = %q", eff.FileWrites[0].RelPath)
	}
	if string(eff.FileWrites[1].Content) != "ATT-g1" {
		t.Fatalf("write1 content = %q", eff.FileWrites[1].Content)
	}
	if len(eff.AttachReads) != 2 { // 独立 attach 语句 + write 内嵌 attach
		t.Fatalf("AttachReads = %d, want 2", len(eff.AttachReads))
	}
	// 执行操作只包含 set/write，且内容已具体
	var setOps, writeOps int
	for _, op := range eff.Ops {
		switch op.Kind {
		case "set-field":
			setOps++
		case "write-file":
			writeOps++
			if op.Write.SHA256 == "" {
				t.Fatal("write op missing sha256")
			}
		}
	}
	if setOps != 2 || writeOps != 2 {
		t.Fatalf("ops set=%d write=%d, want 2/2", setOps, writeOps)
	}
}

func TestPathPolicyRejects(t *testing.T) {
	root := t.TempDir()
	if err := os.WriteFile(filepath.Join(root, "document.json"), []byte("{}\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(root, "existing.txt"), []byte("x"), 0o644); err != nil {
		t.Fatal(err)
	}
	target := t.TempDir()
	if err := os.Symlink(target, filepath.Join(root, "linkdir")); err != nil {
		t.Fatal(err)
	}

	cases := []struct {
		name string
		rel  string
		code string
	}{
		{"traversal-case-input", "safe/../../outside", CodePathEscape},
		{"deep-traversal", "out/../../escape.txt", CodePathEscape},
		{"absolute", "/etc/passwd", CodePathAbsolute},
		{"source-doc", "document.json", CodeOutputOverwritesDoc},
		{"source-doc-dot", "./document.json", CodeOutputOverwritesDoc},
		{"source-doc-normalized", "out/../document.json", CodeOutputOverwritesDoc},
		{"symlink-component", "linkdir/pwn.txt", CodeSymlinkForbidden},
		{"existing-target", "existing.txt", CodePathTargetExists},
		{"empty", "", CodePathEmpty},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			_, _, iss := CheckWriteTargetAt(root, "document.json", tc.rel, 3)
			if iss == nil {
				t.Fatalf("expected rejection for %q", tc.rel)
			}
			if iss.Code != tc.code {
				t.Fatalf("code = %s, want %s (msg: %s)", iss.Code, tc.code, iss.Message)
			}
			if iss.Line != 3 {
				t.Fatalf("line = %d, want 3", iss.Line)
			}
		})
	}

	t.Run("valid-new-path", func(t *testing.T) {
		rel, abs, iss := CheckWriteTarget(root, "document.json", "out/report.txt")
		if iss != nil {
			t.Fatalf("unexpected issue: %+v", iss)
		}
		if rel != "out/report.txt" || !strings.HasPrefix(abs, root) {
			t.Fatalf("rel=%q abs=%q", rel, abs)
		}
	})
}

func TestAuthorizationRejections(t *testing.T) {
	root := t.TempDir()
	ctx := testCtx(root)
	ctx.AllowedFields = map[string]bool{"a": true}
	src := `set("secret_field", "x")`
	_, err := Run(src, ctx)
	if !rejectCode(err, CodeFieldNotPermitted) {
		t.Fatalf("expected FIELD_NOT_PERMITTED, got %v", err)
	}

	ctx2 := testCtx(root)
	ctx2.Grants = map[string]Grant{}
	_, err = Run(`attach("att-secret")`, ctx2)
	if !rejectCode(err, CodeAttachmentNotGranted) {
		t.Fatalf("expected ATTACHMENT_NOT_GRANTED, got %v", err)
	}

	ctx3 := testCtx(root)
	ctx3.AllowedFields["missing_field"] = true
	_, err = Run(`read("missing_field")`, ctx3)
	if !rejectCode(err, CodeFieldNotFound) {
		t.Fatalf("expected FIELD_NOT_FOUND, got %v", err)
	}
}

func TestParseErrors(t *testing.T) {
	cases := []string{
		`exec("rm -rf /")`,
		`set("a")`,
		`write("out/x.txt")`,
		`set("a", "未闭合`,
		`foo("a")`,
		``,
		`set("a", eval("1"))`,
	}
	for i, src := range cases {
		if _, err := Parse(src); err == nil {
			t.Errorf("case %d: expected parse error for %q", i, src)
		}
	}
}

func TestSeedMacrosParse(t *testing.T) {
	dir := filepath.Join("..", "wb", "seed", "macros")
	entries, err := os.ReadDir(dir)
	if err != nil {
		t.Skipf("seed dir not available: %v", err)
	}
	for _, e := range entries {
		if filepath.Ext(e.Name()) != ".macro" {
			continue
		}
		data, err := os.ReadFile(filepath.Join(dir, e.Name()))
		if err != nil {
			t.Fatal(err)
		}
		stmts, err := Parse(string(data))
		if err != nil {
			t.Errorf("seed macro %s parse failed: %v", e.Name(), err)
			continue
		}
		if len(stmts) == 0 {
			t.Errorf("seed macro %s has no statements", e.Name())
		}
	}
}

func TestMacroPackageHasNoDangerousImports(t *testing.T) {
	entries, err := os.ReadDir(".")
	if err != nil {
		t.Fatal(err)
	}
	for _, e := range entries {
		if !strings.HasSuffix(e.Name(), ".go") || strings.HasSuffix(e.Name(), "_test.go") {
			continue
		}
		data, err := os.ReadFile(e.Name())
		if err != nil {
			t.Fatal(err)
		}
		src := string(data)
		for _, banned := range []string{`"os/exec"`, `"net"`, `"net/http"`, `"plugin"`, `"syscall"`, `"runtime/debug"`} {
			if strings.Contains(src, banned) {
				t.Errorf("%s imports banned package %s", e.Name(), banned)
			}
		}
	}
}

func rejectCode(err error, code string) bool {
	rej, ok := err.(*Reject)
	if !ok {
		return false
	}
	for _, is := range rej.Issues {
		if is.Code == code {
			return true
		}
	}
	return false
}
