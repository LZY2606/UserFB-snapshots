package db

import "sync"

// maxWalkPages is the number of distinct pages tracked inline before the walk
// spills to a map. A single root-to-leaf descent can never be deeper than
// maxRecursion, so point lookups stay within the inline array and do not
// allocate.
const maxWalkPages = maxRecursion + 1

// walkShared is the visited set of a whole traversal. It is shared by every
// value copy of treeWalk, so a page reached from two different parent cells is
// detected even though the walk itself is passed by value. Instances are
// reused through walkPool to keep point lookups allocation free.
type walkShared struct {
	seenN   int
	seenArr [maxWalkPages]int
	seenMap map[int]struct{}
}

var walkPool = sync.Pool{
	New: func() interface{} {
		return &walkShared{}
	},
}

func newWalkShared(root int) *walkShared {
	s := walkPool.Get().(*walkShared)
	s.seenN = 1
	s.seenMap = nil
	s.seenArr[0] = root
	return s
}

func (s *walkShared) release() {
	walkPool.Put(s)
}

func (s *walkShared) visited(page int) bool {
	for i := 0; i < s.seenN; i++ {
		if s.seenArr[i] == page {
			return true
		}
	}
	if s.seenMap != nil {
		_, ok := s.seenMap[page]
		return ok
	}
	return false
}

func (s *walkShared) addVisited(page int) {
	if s.seenN < len(s.seenArr) {
		s.seenArr[s.seenN] = page
		s.seenN++
		return
	}
	if s.seenMap == nil {
		s.seenMap = make(map[int]struct{})
		for i := 0; i < s.seenN; i++ {
			s.seenMap[s.seenArr[i]] = struct{}{}
		}
	}
	s.seenMap[page] = struct{}{}
}

// treeWalk carries the state of a single b-tree traversal. It is passed by
// value, so a healthy point lookup does not allocate for the walk itself; only
// the shared visited set is (pooled) heap memory.
//
// depth bounds the recursion (a well formed tree is never deeper than
// maxRecursion levels). path holds the pages on the current descent, and sh
// holds every page visited by the walk so far.
//
// The two sets serve different corruption cases:
//   - descending into a page already on the descent path is a cycle, which the
//     library has always reported as ErrRecursion once the recursion budget is
//     used up;
//   - opening a page which was already fully visited (but is not an ancestor)
//     means two cells point at the same page, which would otherwise make rows
//     appear twice. That is ErrCorrupted.
type treeWalk struct {
	depth int

	pathN int
	path  [maxWalkPages]int

	sh *walkShared
}

func newTreeWalk(root int) treeWalk {
	w := treeWalk{
		depth: maxRecursion,
		pathN: 1,
		sh:    newWalkShared(root),
	}
	w.path[0] = root
	return w
}

// release returns the shared visited set to the pool. It must be called once
// when the top-level traversal is finished.
func (w treeWalk) release() {
	if w.sh != nil {
		w.sh.release()
	}
}

// enter returns a walk ready to descend into a child page.
func (w treeWalk) enter(child int) (treeWalk, error) {
	if w.depth <= 0 {
		return w, ErrRecursion
	}
	if child <= 0 {
		return w, ErrCorrupted
	}
	for i := 0; i < w.pathN; i++ {
		if w.path[i] == child {
			// a loop back to an ancestor: behave like the unbounded recursion
			// of the old code and report a tree that is too deep
			return w, ErrRecursion
		}
	}
	if w.sh.visited(child) {
		// a second reference to a page that was already read: following it
		// would hand back the same rows twice
		return w, ErrCorrupted
	}
	if w.pathN >= len(w.path) {
		// cannot descend any further without overflowing the path array
		return w, ErrRecursion
	}
	nw := w
	nw.depth = w.depth - 1
	nw.path[w.pathN] = child
	nw.pathN = w.pathN + 1
	nw.sh.addVisited(child)
	return nw, nil
}
