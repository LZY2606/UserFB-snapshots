package tree_test

import (
	"testing"

	"component-tree/internal/tree"
)

func TestMoveBumpsBothParentVersionsAndKeepsID(t *testing.T) {
	s := tree.NewStore()
	mustAdd(t, s, tree.Node{ID: "p", Name: "P", ParentID: tree.RootParentID, HasChild: true})
	mustAdd(t, s, tree.Node{ID: "q", Name: "Q", ParentID: tree.RootParentID, HasChild: true})
	mustAdd(t, s, tree.Node{ID: "x", Name: "X", ParentID: "p"})

	verP := s.ParentVersion("p")
	verQ := s.ParentVersion("q")
	if err := s.Move("x", "q"); err != nil {
		t.Fatalf("move: %v", err)
	}
	if got := s.ParentVersion("p"); got != verP+1 {
		t.Fatalf("old parent version = %d, want %d", got, verP+1)
	}
	if got := s.ParentVersion("q"); got != verQ+1 {
		t.Fatalf("new parent version = %d, want %d", got, verQ+1)
	}
	n, ok := s.Node("x")
	if !ok || n.ParentID != "q" {
		t.Fatalf("node x after move = %+v ok=%v", n, ok)
	}
	kids, _, _ := s.Children("p")
	if len(kids) != 0 {
		t.Fatalf("old parent still has children: %v", kids)
	}
}

func TestMoveRejectsCycle(t *testing.T) {
	s := tree.NewStore()
	mustAdd(t, s, tree.Node{ID: "a", ParentID: tree.RootParentID, HasChild: true})
	mustAdd(t, s, tree.Node{ID: "b", ParentID: "a", HasChild: true})
	mustAdd(t, s, tree.Node{ID: "c", ParentID: "b"})
	if err := s.Move("a", "c"); err == nil {
		t.Fatal("expected cycle error, got nil")
	}
}

func mustAdd(t *testing.T, s *tree.Store, n tree.Node) {
	t.Helper()
	if err := s.AddNode(n); err != nil {
		t.Fatalf("add %s: %v", n.ID, err)
	}
}
