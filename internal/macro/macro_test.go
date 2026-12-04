package macro

import (
	"strings"
	"testing"
)

type fakeResolver struct {
	contents map[string]AttachmentInfo
}

func (f *fakeResolver) ResolveAttachment(id string) (AttachmentInfo, error) {
	if info, ok := f.contents[id]; ok {
		return info, nil
	}
	return AttachmentInfo{}, &Error{Line: 1, Msg: "附件未授权: " + id}
}

func evalSource(t *testing.T, src string, fields map[string]string, allowed map[string]bool, resolver AttachmentResolver) (*Effect, *Error) {
	t.Helper()
	stmts, perr := Parse(src)
	if perr != nil {
		return nil, perr
	}
	return Evaluate(stmts, &Env{Fields: fields, AllowedFields: allowed, Attachments: resolver})
}

func TestParseAndEvalHappyPath(t *testing.T) {
	src := `# 注释行
set("title", "报告 " + read("quarter") + "!")
set(title, read("title") + " [校对]")
write("outputs/r.txt", "line1\nline2\t" + read("date"))
`
	eff, err := evalSource(t, src,
		map[string]string{"title": "旧标题", "quarter": "Q4", "date": "2026-12-05"},
		map[string]bool{"title": true, "quarter": true, "date": true}, nil)
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if len(eff.Sets) != 2 {
		t.Fatalf("want 2 sets, got %d", len(eff.Sets))
	}
	if eff.Sets[0].Value != "报告 Q4!" {
		t.Errorf("first set value = %q", eff.Sets[0].Value)
	}
	// 第二条 set 的 read 应看到第一条 set 后的副本状态。
	if eff.Sets[1].Value != "报告 Q4! [校对]" {
		t.Errorf("sequential read = %q", eff.Sets[1].Value)
	}
	if len(eff.Writes) != 1 {
		t.Fatalf("want 1 write, got %d", len(eff.Writes))
	}
	w := eff.Writes[0]
	if w.Path != "outputs/r.txt" {
		t.Errorf("path = %q", w.Path)
	}
	if w.Content != "line1\nline2\t2026-12-05" {
		t.Errorf("content escapes/concat wrong: %q", w.Content)
	}
	if eff.DirectiveCount != 3 {
		t.Errorf("directive count = %d", eff.DirectiveCount)
	}
}

func TestBareIdentAndUnicodeEscape(t *testing.T) {
	src := `set(x, "中文")`
	eff, err := evalSource(t, src, map[string]string{}, map[string]bool{"x": true}, nil)
	if err != nil {
		t.Fatal(err)
	}
	if eff.Sets[0].Key != "x" || eff.Sets[0].Value != "中文" {
		t.Errorf("got key=%q value=%q", eff.Sets[0].Key, eff.Sets[0].Value)
	}
}

func TestFieldAllowlistAndMissing(t *testing.T) {
	// 未在清单中的字段被拒。
	_, err := evalSource(t, `set("secret", "x")`, map[string]string{}, map[string]bool{"other": true}, nil)
	if err == nil || !strings.Contains(err.Msg, "字段") {
		t.Fatalf("want allowlist error, got %v", err)
	}
	// 读取不存在的字段被拒。
	_, err = evalSource(t, `set("a", read("nope"))`, map[string]string{}, map[string]bool{"a": true, "nope": true}, nil)
	if err == nil || !strings.Contains(err.Msg, "不存在") {
		t.Fatalf("want missing field error, got %v", err)
	}
}

func TestAttachResolver(t *testing.T) {
	r := &fakeResolver{contents: map[string]AttachmentInfo{
		"notes": {Ref: "attachments/notes.txt", Content: "hello", SHA256: "abc", Bytes: 5},
	}}
	src := `write("o.txt", attach("notes") + "!")`
	eff, err := evalSource(t, src, map[string]string{}, map[string]bool{}, r)
	if err != nil {
		t.Fatal(err)
	}
	if eff.Writes[0].Content != "hello!" {
		t.Errorf("attach content = %q", eff.Writes[0].Content)
	}
	if len(eff.Attachments) != 1 || eff.Attachments[0].Ref != "attachments/notes.txt" {
		t.Errorf("attachments = %+v", eff.Attachments)
	}
	// 未授权附件。
	_, err = evalSource(t, `write("o.txt", attach("evil"))`, map[string]string{}, map[string]bool{}, r)
	if err == nil || !strings.Contains(err.Msg, "未授权") {
		t.Fatalf("want attachment denial, got %v", err)
	}
}

func TestRejectForbiddenDirectives(t *testing.T) {
	cases := map[string]string{
		"exec":      `exec("rm -rf /")`,
		"http":      `set("x", http.get("http://127.0.0.1:1/"))`,
		"shellish":  `system("ls")`,
		"readStmt":  `read("title")`,
		"badArity":  `set("a")`,
		"badString": `set("a", "unterminated)`,
		"garbage":   `set("a", @)`,
	}
	for name, src := range cases {
		t.Run(name, func(t *testing.T) {
			_, perr := Parse(src)
			if perr == nil {
				_, eerr := Evaluate(mustParse(t, src), &Env{Fields: map[string]string{}, AllowedFields: map[string]bool{"a": true}})
				if eerr == nil {
					t.Fatalf("%s: expected error, got effect", name)
				}
				return
			}
		})
	}
}

func mustParse(t *testing.T, src string) []*Stmt {
	t.Helper()
	stmts, err := Parse(src)
	if err != nil {
		return nil
	}
	return stmts
}

func TestCommentsAndBlankLines(t *testing.T) {
	src := "\n\n# header\n// slash comment\nset(\"a\", \"1\")\n"
	stmts, err := Parse(src)
	if err != nil {
		t.Fatal(err)
	}
	if len(stmts) != 1 {
		t.Fatalf("want 1 stmt, got %d", len(stmts))
	}
}
