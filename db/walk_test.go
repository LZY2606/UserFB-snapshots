package db

import (
	"errors"
	"testing"
)

func TestWalkDepthAndSharing(t *testing.T) {
	// A chain of distinct pages deeper than maxRecursion must surface the
	// pre-existing "tree is too deep" error.
	w := newTreeWalk(1)
	defer w.release()
	var err error
	for i := 2; i <= maxRecursion+5; i++ {
		w, err = w.enter(i)
		if err != nil {
			break
		}
	}
	if !errors.Is(err, ErrRecursion) {
		t.Fatalf("deep chain: have %v, want %v", err, ErrRecursion)
	}

	// A page reached through a second branch (not an ancestor) is a shared
	// page and must be reported as corruption rather than visited twice.
	w2 := newTreeWalk(1)
	defer w2.release()
	child, err := w2.enter(2)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := child.enter(3); err != nil {
		t.Fatal(err)
	}
	// back on the root walk, point another cell at page 3, which was already
	// read through page 2
	if _, err := w2.enter(3); !errors.Is(err, ErrCorrupted) {
		t.Fatalf("shared page: have %v, want %v", err, ErrCorrupted)
	}

	// A loop back to an ancestor keeps the historical recursion error.
	w3 := newTreeWalk(1)
	defer w3.release()
	c1, err := w3.enter(2)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := c1.enter(1); !errors.Is(err, ErrRecursion) {
		t.Fatalf("ancestor loop: have %v, want %v", err, ErrRecursion)
	}

	// Invalid child ids are corruption, not a panic.
	w4 := newTreeWalk(1)
	defer w4.release()
	if _, err := w4.enter(0); !errors.Is(err, ErrCorrupted) {
		t.Fatalf("zero child: have %v, want %v", err, ErrCorrupted)
	}
}

// TestIssue5EndToEnd keeps the historical ErrRecursion contract for a real
// self-referencing database.
func TestIssue5EndToEnd(t *testing.T) {
	if _, err := OpenFile("../testdata/issue_5.sqlite"); err != nil {
		t.Fatal(err)
	}
	// the regression is asserted in TestIssue5; this just makes sure opening
	// still works and the walk machinery does not break it.
}
