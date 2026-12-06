package tree_test

import (
	"testing"

	"component-tree/internal/tree"
)

func TestReplaceAllRebuildsHierarchyAndResetsVersions(t *testing.T) {
	s := tree.NewStore()
	_ = s.AddNode(tree.Node{ID: "old", ParentID: tree.RootParentID})
	_ = s.AddNode(tree.Node{ID: "child", ParentID: "old"})
	if got := s.ParentVersion("old"); got != 1 {
		t.Fatalf("adding one child under old should bump version to 1, got %d", got)
	}

	err := s.ReplaceAll([]tree.Node{
		{ID: "p", ParentID: tree.RootParentID, HasChild: true},
		{ID: "x", ParentID: "p"},
	})
	if err != nil {
		t.Fatalf("replace: %v", err)
	}
	if _, ok := s.Node("old"); ok {
		t.Fatal("old nodes must be gone after replace")
	}
	if n, ok := s.Node("x"); !ok || n.ParentID != "p" {
		t.Fatalf("x after replace = %+v ok=%v", n, ok)
	}
	// 快照代表一致的新基线，关系版本归零。
	if got := s.ParentVersion("p"); got != 0 {
		t.Fatalf("version after replace = %d, want 0", got)
	}
}

func TestReplaceAllRejectsDanglingParentAndCycle(t *testing.T) {
	s := tree.NewStore()
	if err := s.ReplaceAll([]tree.Node{{ID: "x", ParentID: "missing"}}); err == nil {
		t.Fatal("expected error for dangling parent")
	}
	if err := s.ReplaceAll([]tree.Node{
		{ID: "a", ParentID: "b"},
		{ID: "b", ParentID: "a"},
	}); err == nil {
		t.Fatal("expected error for ancestor cycle")
	}
}
