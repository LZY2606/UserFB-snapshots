package main

import "testing"

func TestRelocate(t *testing.T) {
	cases := []struct {
		name string
		cur  string
		old  []string
		new  []string
		want string
	}{
		{"当前页保留", "b", []string{"a", "b", "c"}, []string{"a", "b", "c"}, "b"},
		{"删当前页取其后第一个存在页", "b", []string{"a", "b", "c"}, []string{"a", "c"}, "c"},
		{"其后没有则取前一个存在页", "c", []string{"a", "b", "c"}, []string{"a"}, "a"},
		{"跳过客页", "b", []string{"a", "b", "c", "d"}, []string{"a", "d"}, "d"},
		{"全部删掉为空文稿", "b", []string{"a", "b", "c"}, []string{}, ""},
		{"空文稿换新版取第一页", "", []string{}, []string{"a", "b"}, "a"},
	}
	for _, tc := range cases {
		if got := relocate(tc.cur, tc.old, tc.new); got != tc.want {
			t.Errorf("%s: relocate(%q)=%q, want %q", tc.name, tc.cur, got, tc.want)
		}
	}
}

func TestSubmitDeduplicates(t *testing.T) {
	c := NewCore()
	c.ChangeDeck([]string{"a", "b", "c"})
	cmd := Command{ActionID: "x", Revision: c.Revision, FromPage: "a", Op: "next"}
	if _, err := c.Submit(cmd); err != nil {
		t.Fatalf("首次提交失败: %v", err)
	}
	if _, err := c.Submit(cmd); err != ErrDuplicate {
		t.Fatalf("重复提交应返回 ErrDuplicate, got %v", err)
	}
	if len(c.Pending) != 1 {
		t.Fatalf("重复指令不应再次入队, pending=%d", len(c.Pending))
	}
	if _, err := c.Ack("x"); err != nil {
		t.Fatalf("确认失败: %v", err)
	}
	if c.Current != "b" {
		t.Fatalf("只应翻一页到 b, got %q", c.Current)
	}
}

func TestStaleRevisionRejected(t *testing.T) {
	c := NewCore()
	c.ChangeDeck([]string{"a", "b", "c"})
	old := c.Revision
	c.ChangeDeck([]string{"a", "b", "c", "d"})
	cmd := Command{ActionID: "old1", Revision: old, FromPage: "a", Op: "next"}
	if _, err := c.Submit(cmd); err != ErrStaleRevision {
		t.Fatalf("旧版本指令应被拒绝, got %v", err)
	}
	if c.Current != "a" || len(c.Pending) != 0 {
		t.Fatalf("旧版本指令不得生效: current=%q pending=%d", c.Current, len(c.Pending))
	}
}

func TestPendingOrderAndInvalidation(t *testing.T) {
	c := NewCore()
	c.ChangeDeck([]string{"a", "b", "c"})
	rev := c.Revision
	// 多个未确认指令按发送顺序链式排列
	if _, err := c.Submit(Command{ActionID: "c1", Revision: rev, FromPage: "a", Op: "next"}); err != nil {
		t.Fatal(err)
	}
	if _, err := c.Submit(Command{ActionID: "c2", Revision: rev, FromPage: "b", Op: "next"}); err != nil {
		t.Fatal(err)
	}
	// 出发页不连续（乱序）被拒绝
	if _, err := c.Submit(Command{ActionID: "c3", Revision: rev, FromPage: "a", Op: "next"}); err != ErrFromMismatch {
		t.Fatalf("出发页不匹配应拒绝, got %v", err)
	}
	// 只能按顺序确认队首
	if _, err := c.Ack("c2"); err != ErrNotHead {
		t.Fatalf("只允许确认队首, got %v", err)
	}
	if _, err := c.Ack("c1"); err != nil {
		t.Fatal(err)
	}
	// 换版作废旧版本未确认指令
	c.ChangeDeck([]string{"a", "b", "c"})
	if len(c.Pending) != 0 {
		t.Fatalf("换版后旧指令应作废, pending=%d", len(c.Pending))
	}
	if _, err := c.Ack("c2"); err != ErrNotHead {
		t.Fatalf("作废指令不得确认, got %v", err)
	}
	if c.Current != "b" {
		t.Fatalf("旧版本的“下一页”不得作用于新版本, current=%q", c.Current)
	}
}
