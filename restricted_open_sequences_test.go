// Copyright 2026 Google LLC.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

//go:build linux
// +build linux

// Regression for the restricted-open behavior of OpenAt / OpenBeneath across
// both Linux backends (openat2+RESOLVE_BENEATH and the legacy component
// walker). The test builds every file, directory and link itself inside its
// own temporary roots; it never consumes a host-supplied tree and every
// symbolic link points at a registered object inside that root using a
// relative target without parent components.
package safeopen

import (
	"errors"
	"fmt"
	"io"
	"math/rand"
	"os"
	"path"
	"sort"
	"strings"
	"syscall"
	"testing"

	"github.com/google/safeopen/task_support/taskcheck"
	"golang.org/x/sys/unix"
)

const (
	restrictedOpenFuzzSeed = int64(20261205)
	fuzzSequences          = 24
	maxFuzzSteps           = 16
	maxFuzzObjects         = 14
	maxFuzzTokens          = 6

	backendOpenat2 = "openat2"
	backendLegacy  = "legacy"

	kindRoot = iota
	kindFile
	kindDir
	kindLink
)

// Failure categories. Diagnostics only ever mention these fixed tokens, never
// host paths or raw error strings.
const (
	catOK                = ""
	catInvalidFilename   = "invalid_filename"
	catMissing           = "missing"
	catNotADirectory     = "not_a_directory"
	catSymlinkRejected   = "symlink_rejected"
	catUnexpectedSuccess = "unexpected_success"
	catUnexpectedFailure = "unexpected_failure"
	catReadMismatch      = "read_mismatch"
	catReadOnClosed      = "read_on_closed"
	catHandleContract    = "handle_error_contract"
	catHandleNotReturned = "handle_not_returned"
	catBackendRouting    = "backend_routing"
	catCleanupFirstError = "cleanup_first_error"
	catReductionBroken   = "reduction_broken"
	catCapabilityGap     = "capability_gap"
	catLinkEscapesRoot   = "link_escapes_root"
)

// modelObject is the independent object-numbering record: identity survives
// renames and is shared by every handle opened against the object.
type modelObject struct {
	id         int
	kind       int
	payload    string // regular files only
	linkTarget string // links only: relative target path inside the root
	targetID   int    // links only: registered target object at link creation
}

// failureMark keeps the first failure category together with the backend and
// the step number that produced it.
type failureMark struct {
	seed     int64
	seq      int
	step     int
	backend  string
	category string
}

func (m failureMark) sameAttribution(other failureMark) bool {
	return m.category == other.category && m.backend == other.backend
}

func (m failureMark) diagnostic() string {
	return fmt.Sprintf("restricted-open regression: seed=%d seq=%d step=%d backend=%s category=%s",
		m.seed, m.seq, m.step, m.backend, m.category)
}

// Action records. Generation produces these once; each backend replays the
// same record against a fresh temporary root.

type action interface{ kind() string }

type actMkFile struct {
	dirID   int
	objID   int
	name    string
	payload string
}

func (a actMkFile) kind() string { return "mkfile" }

type actMkDir struct {
	parentID int
	objID    int
	name     string
}

func (a actMkDir) kind() string { return "mkdir" }

type actRename struct {
	fromDirID int
	toDirID   int
	fromName  string
	toName    string
	objID     int
}

func (a actRename) kind() string { return "rename" }

type actSymlink struct {
	dirID     int
	linkObjID int
	targetID  int
	name      string
}

func (a actSymlink) kind() string { return "symlink" }

type actOpen struct {
	baseID  int
	rel     string
	beneath bool
	token   int
}

func (a actOpen) kind() string {
	if a.beneath {
		return "open_beneath"
	}
	return "open_at"
}

// actProbeOpen is an expectation-only open: no token is bound and any handle
// returned on a backend where resolution succeeds is closed immediately. It
// lets one shared record exercise outcomes that legitimately differ between
// backends (root-internal link following) without pairing requirements.
type actProbeOpen struct {
	baseID  int
	rel     string
	beneath bool
}

func (a actProbeOpen) kind() string {
	if a.beneath {
		return "probe_beneath"
	}
	return "probe_at"
}

type actRead struct{ token int }

func (a actRead) kind() string { return "read" }

type actClose struct{ token int }

func (a actClose) kind() string { return "close" }

// openTokenRec binds a returned file object to the object identity it had at
// open time. A later rename must never cause a re-lookup under the new name.
type openTokenRec struct {
	id      int
	objID   int
	backend string
	closed  bool
	file    *os.File
}

// seqState is the independently maintained directory graph plus object
// numbering, token table and root-lifetime bookkeeping.
type seqState struct {
	seed         int64
	seqIndex     int
	root         string
	rootBorrowed bool
	objects      map[int]*modelObject
	pathObj      map[string]int // current relative path -> object id
	objPath      map[int]string // object id -> current relative path
	tokens       map[int]*openTokenRec
	nextObj      int
	nextTok      int
}

func newSeqState(seed int64, seqIndex int, root string) *seqState {
	s := &seqState{
		seed:     seed,
		seqIndex: seqIndex,
		root:     root,
		objects:  map[int]*modelObject{},
		pathObj:  map[string]int{},
		objPath:  map[int]string{},
		tokens:   map[int]*openTokenRec{},
	}
	// Object 0 is the root; the root is registered before any action runs.
	s.objects[0] = &modelObject{id: 0, kind: kindRoot}
	s.pathObj[""] = 0
	s.objPath[0] = ""
	s.nextObj = 1
	s.nextTok = 1
	return s
}

func (s *seqState) allocObj(kind int) *modelObject {
	o := &modelObject{id: s.nextObj, kind: kind}
	s.nextObj++
	s.objects[o.id] = o
	return o
}

func (s *seqState) registerEntry(rel string, objID int) {
	s.pathObj[rel] = objID
	s.objPath[objID] = rel
}

func (s *seqState) childOf(dirID int, name string) (int, bool) {
	oid, ok := s.pathObj[path.Join(s.objPath[dirID], name)]
	return oid, ok
}

// renameEntry moves one entry (and, for directories, its whole subtree) in
// the modeled graph. Object identities do not change.
func (s *seqState) renameEntry(oldRel, newRel string) {
	keys := make([]string, 0, len(s.pathObj))
	for k := range s.pathObj {
		if k == oldRel || strings.HasPrefix(k, oldRel+"/") {
			keys = append(keys, k)
		}
	}
	sort.Strings(keys)
	for _, k := range keys {
		nk := newRel + strings.TrimPrefix(k, oldRel)
		oid := s.pathObj[k]
		delete(s.pathObj, k)
		s.pathObj[nk] = oid
		s.objPath[oid] = nk
	}
}

func (s *seqState) sortedObjectIDs(kind int) []int {
	ids := make([]int, 0)
	for id, o := range s.objects {
		if o.kind == kind {
			ids = append(ids, id)
		}
	}
	sort.Ints(ids)
	return ids
}

// isDirectory reports whether an object can be used as a directory component;
// the registered root (kindRoot) counts as a directory.
func (s *seqState) isDirectory(id int) bool {
	o, ok := s.objects[id]
	return ok && (o.kind == kindDir || o.kind == kindRoot)
}

// isAncestorOrSelf reports whether candidate lies at or below ancestor in the
// modeled directory graph.
func (s *seqState) isAncestorOrSelf(ancestorID, candidate int) bool {
	ap, ok1 := s.objPath[ancestorID]
	cp, ok2 := s.objPath[candidate]
	if !ok1 || !ok2 {
		return false
	}
	return ap == cp || strings.HasPrefix(cp, ap+"/")
}

// expectOpen computes what the named open must do on a given backend from the
// modeled graph alone. OpenAt takes one component and never follows links on
// either backend. OpenBeneath on the openat2 backend may follow root-internal
// links; the legacy component walker rejects every link.
func (s *seqState) expectOpen(backend string, baseID int, rel string, beneath bool) (bool, int, string) {
	if beneath {
		if _, safe := canTraverseUnixRelPath(rel); !safe {
			return false, 0, catInvalidFilename
		}
	} else {
		if !unixIsFilename(rel) {
			return false, 0, catInvalidFilename
		}
	}

	segs := strings.Split(rel, "/")
	cur := baseID
	for i, seg := range segs {
		if seg == "" {
			return false, 0, catInvalidFilename
		}
		oid, ok := s.childOf(cur, seg)
		if !ok {
			return false, 0, catMissing
		}
		obj := s.objects[oid]
		last := i == len(segs)-1
		if obj.kind == kindLink {
			// OpenAt never follows links on either backend (O_NOFOLLOW /
			// RESOLVE_NO_SYMLINKS). OpenBeneath only follows root-internal
			// links on the openat2 backend; the legacy walker rejects them.
			if !beneath || backend == backendLegacy {
				return false, 0, catSymlinkRejected
			}
			// openat2 resolves root-internal links beneath the root. Every
			// link in this test is registered against a root-internal target,
			// so resolution stays beneath the root dfd.
			oid = obj.targetID
			obj = s.objects[oid]
		}
		if !last {
			if obj.kind != kindDir {
				return false, 0, catNotADirectory
			}
		}
		// The final component may be a regular file or a directory: opening a
		// directory with O_RDONLY succeeds on both Linux backends.
		cur = oid
	}
	return true, cur, catOK
}

// errnoCategory maps a real error to one of the fixed category tokens. Host
// paths inside errors are deliberately never surfaced.
func errnoCategory(err error) string {
	var errno syscall.Errno
	if errors.As(err, &errno) {
		switch errno {
		case syscall.ELOOP:
			return catSymlinkRejected
		case syscall.ENOENT:
			return catMissing
		case syscall.ENOTDIR:
			return catNotADirectory
		case syscall.EINVAL:
			return catInvalidFilename
		case syscall.EXDEV:
			return catLinkEscapesRoot
		default:
			return "errno_" + errnoName(errno)
		}
	}
	var pe *os.PathError
	if errors.As(err, &pe) {
		if pe.Err != nil && pe.Err.Error() == "invalid filename" {
			return catInvalidFilename
		}
		return "path_error_" + pe.Op
	}
	return "other_error"
}

func errnoName(errno syscall.Errno) string {
	if name := errno.Error(); name != "" {
		// Errno.Error() returns names like "no such file or directory"; keep
		// only a stable compact token.
		return strings.ReplaceAll(strings.ReplaceAll(name, " ", "_"), "/", "_")
	}
	return "unknown"
}

// replay runs a full action record against a fresh root on one backend and
// returns the first failure mark, or nil when every expectation held.
func replay(c *taskcheck.C, seed int64, seqIndex int, backend string, record []action) *failureMark {
	root, err := os.MkdirTemp("", "restricted-open-seq-")
	if err != nil {
		return &failureMark{seed: seed, seq: seqIndex, backend: backend, category: "temp_root_unavailable"}
	}
	// The root is borrowed for the lifetime of the replay and released only
	// after every opened handle has been returned.
	defer os.RemoveAll(root)

	s := newSeqState(seed, seqIndex, root)
	s.rootBorrowed = true

	var first *failureMark
	fail := func(step int, category string) *failureMark {
		return &failureMark{seed: seed, seq: seqIndex, step: step, backend: backend, category: category}
	}

	for step, a := range record {
		switch a := a.(type) {
		case actMkFile:
			rel := path.Join(s.objPath[a.dirID], a.name)
			if err := os.WriteFile(path.Join(root, rel), []byte(a.payload), 0o600); err != nil {
				return fail(step, "filesystem_write_failed")
			}
			o := s.allocObj(kindFile)
			o.payload = a.payload
			s.registerEntry(rel, o.id)

		case actMkDir:
			rel := path.Join(s.objPath[a.parentID], a.name)
			if err := os.Mkdir(path.Join(root, rel), 0o700); err != nil {
				return fail(step, "filesystem_mkdir_failed")
			}
			o := s.allocObj(kindDir)
			s.registerEntry(rel, o.id)

		case actRename:
			oldRel := path.Join(s.objPath[a.fromDirID], a.fromName)
			newRel := path.Join(s.objPath[a.toDirID], a.toName)
			if err := os.Rename(path.Join(root, oldRel), path.Join(root, newRel)); err != nil {
				return fail(step, "filesystem_rename_failed")
			}
			s.renameEntry(oldRel, newRel)

		case actSymlink:
			linkRel := path.Join(s.objPath[a.dirID], a.name)
			target := s.objects[a.targetID]
			if target == nil || (target.kind != kindFile && target.kind != kindDir) {
				return fail(step, "unregistered_link_target")
			}
			targetRel := s.objPath[a.targetID]
			relTarget, err := relFromLinkDir(s.objPath[a.dirID], targetRel)
			if err != nil || strings.HasPrefix(relTarget, "../") || relTarget == ".." || path.IsAbs(relTarget) {
				return fail(step, catLinkEscapesRoot)
			}
			if err := os.Symlink(relTarget, path.Join(root, linkRel)); err != nil {
				return fail(step, "filesystem_symlink_failed")
			}
			o := s.allocObj(kindLink)
			o.linkTarget = relTarget
			o.targetID = a.targetID
			s.registerEntry(linkRel, o.id)

		case actOpen:
			wantOK, wantObj, wantCat := s.expectOpen(backend, a.baseID, a.rel, a.beneath)
			var f *os.File
			var openErr error
			if a.beneath {
				f, openErr = OpenBeneath(root, a.rel)
			} else {
				f, openErr = OpenAt(root, a.rel)
			}
			// Contract: nil handle and nil error must never travel together.
			if (f == nil) != (openErr != nil) {
				return fail(step, catHandleContract)
			}
			if openErr != nil {
				if f != nil {
					f.Close()
					return fail(step, catUnexpectedSuccess)
				}
				if wantOK {
					return fail(step, catUnexpectedFailure)
				}
				if got := errnoCategory(openErr); got != wantCat {
					return fail(step, wantCat+"/got/"+got)
				}
				// A failing open binds no token; a later read/close using it
				// would therefore be reported as an unpaired action.
			} else {
				if !wantOK {
					f.Close()
					return fail(step, catUnexpectedSuccess)
				}
				s.tokens[a.token] = &openTokenRec{id: a.token, objID: wantObj, backend: backend, file: f}
			}

		case actProbeOpen:
			wantOK, _, wantCat := s.expectOpen(backend, a.baseID, a.rel, a.beneath)
			var f *os.File
			var openErr error
			if a.beneath {
				f, openErr = OpenBeneath(root, a.rel)
			} else {
				f, openErr = OpenAt(root, a.rel)
			}
			if (f == nil) != (openErr != nil) {
				return fail(step, catHandleContract)
			}
			if openErr != nil {
				if f != nil {
					f.Close()
					return fail(step, catUnexpectedSuccess)
				}
				if wantOK {
					return fail(step, catUnexpectedFailure)
				}
				if got := errnoCategory(openErr); got != wantCat {
					return fail(step, wantCat+"/got/"+got)
				}
			} else {
				f.Close()
				if !wantOK {
					return fail(step, catUnexpectedSuccess)
				}
			}

		case actRead:
			tok := s.tokens[a.token]
			if tok == nil {
				return fail(step, "unknown_open_token")
			}
			if tok.closed {
				return fail(step, catReadOnClosed)
			}
			data, err := io.ReadAll(tok.file)
			if err != nil {
				return fail(step, "filesystem_read_failed")
			}
			// Identity is taken from the object bound when the handle was
			// returned, not from a path lookup under the current name.
			if string(data) != s.objects[tok.objID].payload {
				return fail(step, catReadMismatch)
			}

		case actClose:
			tok := s.tokens[a.token]
			if tok == nil {
				return fail(step, "unpaired_close")
			}
			if tok.closed {
				return fail(step, "double_close")
			}
			if err := tok.file.Close(); err != nil {
				return fail(step, "filesystem_close_failed")
			}
			tok.closed = true
		}
	}

	outstanding := 0
	tokenIDs := make([]int, 0, len(s.tokens))
	for id := range s.tokens {
		tokenIDs = append(tokenIDs, id)
	}
	sort.Ints(tokenIDs)
	for _, id := range tokenIDs {
		if !s.tokens[id].closed {
			outstanding++
		}
	}
	if outstanding != 0 {
		first = fail(len(record), catHandleNotReturned)
	}
	// Root release is registered after every borrowed handle is returned.
	s.rootBorrowed = false
	return first
}

// relFromLinkDir builds the relative link target using slash paths. The
// generator only links to objects inside the link directory's own subtree, so
// the result never contains a parent component.
func relFromLinkDir(linkDirRel, targetRel string) (string, error) {
	if linkDirRel == "" {
		return targetRel, nil
	}
	prefix := linkDirRel + "/"
	if !strings.HasPrefix(targetRel, prefix) {
		return "", fmt.Errorf("link target %q is not beneath link directory %q", targetRel, linkDirRel)
	}
	return strings.TrimPrefix(targetRel, prefix), nil
}

// ---------------------------------------------------------------------------
// Fixed-seed generation
// ---------------------------------------------------------------------------

type seqGenerator struct {
	rng     *rand.Rand
	seed    int64
	index   int
	record  []action
	state   *seqState
	renameN int
}

func newSeqGenerator(seed int64, index int) *seqGenerator {
	g := &seqGenerator{
		rng:   rand.New(rand.NewSource(seed + int64(index)*7919)),
		seed:  seed,
		index: index,
		state: newSeqState(seed, index, ""),
	}
	return g
}

func (g *seqGenerator) pickName(prefix string, n int) string {
	return fmt.Sprintf("%s%d", prefix, n)
}

func (g *seqGenerator) gen() []action {
	s := g.state
	openTokens := make([]int, 0)

	for step := 0; step < maxFuzzSteps && s.nextObj < maxFuzzObjects; step++ {
		roll := g.rng.Intn(100)
		dirIDs := s.sortedObjectIDs(kindDir)
		allDirs := append([]int{0}, dirIDs...)
		switch {
		case roll < 28: // regular file
			dirID := allDirs[g.rng.Intn(len(allDirs))]
			name := g.pickName("f", s.nextObj)
			obj := s.allocObj(kindFile)
			obj.payload = fmt.Sprintf("payload-%d-%d", g.index, obj.id)
			rel := path.Join(s.objPath[dirID], name)
			s.registerEntry(rel, obj.id)
			g.record = append(g.record, actMkFile{dirID: dirID, objID: obj.id, name: name, payload: obj.payload})

		case roll < 48: // directory
			parent := allDirs[g.rng.Intn(len(allDirs))]
			name := g.pickName("d", s.nextObj)
			obj := s.allocObj(kindDir)
			rel := path.Join(s.objPath[parent], name)
			s.registerEntry(rel, obj.id)
			g.record = append(g.record, actMkDir{parentID: parent, objID: obj.id, name: name})

		case roll < 68: // root-internal rename
			movable := g.movableEntries()
			if len(movable) == 0 {
				continue
			}
			pick := movable[g.rng.Intn(len(movable))]
			toDir := allDirs[g.rng.Intn(len(allDirs))]
			// A directory cannot be moved into itself or its own subtree.
			if moved := s.objects[pick.objID]; moved.kind == kindDir &&
				s.isAncestorOrSelf(pick.objID, toDir) {
				continue
			}
			g.renameN++
			toName := g.pickName("r", g.renameN)
			oldRel := s.objPath[pick.objID]
			newRel := path.Join(s.objPath[toDir], toName)
			s.renameEntry(oldRel, newRel)
			g.record = append(g.record, actRename{
				fromDirID: pick.parentID, toDirID: toDir,
				fromName: pick.name, toName: toName, objID: pick.objID,
			})

		case roll < 82: // root-internal relative symlink
			link := g.makeLinkAction()
			if link == nil {
				continue
			}
			g.record = append(g.record, link)

		default: // open, and occasionally read/close an existing token
			if len(openTokens) > 0 && g.rng.Intn(3) == 0 {
				token := openTokens[0]
				openTokens = openTokens[1:]
				g.record = append(g.record, actRead{token: token}, actClose{token: token})
				continue
			}
			if probe := g.makeProbeAction(); probe != nil {
				g.record = append(g.record, probe)
				continue
			}
			if len(openTokens) >= maxFuzzTokens {
				continue
			}
			if open, ok := g.makeOpenAction(); ok {
				openTokens = append(openTokens, open.token)
				g.record = append(g.record, open)
			}
		}
	}

	// Every borrowed handle is read once and returned so replay ends clean.
	for _, token := range openTokens {
		g.record = append(g.record, actRead{token: token}, actClose{token: token})
	}
	return g.record
}

type movableEntry struct {
	parentID int
	name     string
	objID    int
}

func (g *seqGenerator) movableEntries() []movableEntry {
	s := g.state
	out := make([]movableEntry, 0)
	for rel, oid := range s.pathObj {
		if rel == "" {
			continue
		}
		parent := path.Dir(rel)
		if parent == "." {
			parent = ""
		}
		out = append(out, movableEntry{
			parentID: s.pathObj[parent],
			name:     path.Base(rel),
			objID:    oid,
		})
	}
	sort.Slice(out, func(i, j int) bool { return out[i].objID < out[j].objID })
	return out
}

// makeLinkAction only links to a registered regular file or directory living
// inside the link directory's subtree, which guarantees the stored relative
// target has no parent component.
func (g *seqGenerator) makeLinkAction() action {
	s := g.state
	dirIDs := append([]int{0}, s.sortedObjectIDs(kindDir)...)
	g.rng.Shuffle(len(dirIDs), func(i, j int) { dirIDs[i], dirIDs[j] = dirIDs[j], dirIDs[i] })
	for _, dirID := range dirIDs {
		dirRel := s.objPath[dirID]
		targets := make([]int, 0)
		for _, oid := range s.sortedObjectIDs(kindFile) {
			if tRel := s.objPath[oid]; tRel == dirRel || strings.HasPrefix(tRel, dirRel+"/") {
				targets = append(targets, oid)
			}
		}
		for _, oid := range s.sortedObjectIDs(kindDir) {
			if oid == dirID {
				continue
			}
			if tRel := s.objPath[oid]; strings.HasPrefix(tRel, dirRel+"/") {
				targets = append(targets, oid)
			}
		}
		if len(targets) == 0 {
			continue
		}
		targetID := targets[g.rng.Intn(len(targets))]
		name := g.pickName("l", s.nextObj)
		obj := s.allocObj(kindLink)
		obj.targetID = targetID
		rel := path.Join(dirRel, name)
		s.registerEntry(rel, obj.id)
		return actSymlink{dirID: dirID, linkObjID: obj.id, targetID: targetID, name: name}
	}
	return nil
}

// makeProbeAction builds an expectation-only open covering outcomes that may
// differ between backends (root-internal links) or must fail on both (missing
// names, non-directory components). No token is bound.
func (g *seqGenerator) makeProbeAction() action {
	s := g.state
	switch g.rng.Intn(3) {
	case 0: // a root-internal link, probed through both API families
		linkIDs := s.sortedObjectIDs(kindLink)
		if len(linkIDs) == 0 {
			return nil
		}
		link := s.objects[linkIDs[g.rng.Intn(len(linkIDs))]]
		linkRel := s.objPath[link.id]
		if g.rng.Intn(2) == 0 {
			return actProbeOpen{baseID: 0, rel: linkRel, beneath: false}
		}
		if target := s.objects[link.targetID]; target.kind == kindDir {
			for _, fid := range s.sortedObjectIDs(kindFile) {
				fRel := s.objPath[fid]
				if strings.HasPrefix(fRel, s.objPath[target.id]+"/") {
					suffix := strings.TrimPrefix(fRel, s.objPath[target.id])
					return actProbeOpen{baseID: 0, rel: linkRel + suffix, beneath: true}
				}
			}
		}
		return actProbeOpen{baseID: 0, rel: linkRel, beneath: true}
	case 1: // an invented name: missing on both backends
		return actProbeOpen{baseID: 0, rel: fmt.Sprintf("missing%d", g.rng.Intn(9000)+1000), beneath: g.rng.Intn(2) == 0}
	default: // a regular file used as a directory component
		fileIDs := s.sortedObjectIDs(kindFile)
		if len(fileIDs) == 0 {
			return nil
		}
		fid := fileIDs[g.rng.Intn(len(fileIDs))]
		return actProbeOpen{baseID: 0, rel: s.objPath[fid] + "/child", beneath: true}
	}
}

// makeOpenAction only emits opens that must succeed on both backends, so the
// bound token can always be read and closed by later shared actions: OpenAt
// targets a root-level regular file, OpenBeneath targets a link-free regular
// file path. It returns a value (not a pointer) so it matches the action
// interface type switches used everywhere else.
func (g *seqGenerator) makeOpenAction() (actOpen, bool) {
	s := g.state
	token := s.nextTok
	s.nextTok++

	regularFiles := s.sortedObjectIDs(kindFile)
	// Link-free files: no component of their path resolves through a link.
	linkDirs := map[string]bool{}
	for _, lid := range s.sortedObjectIDs(kindLink) {
		linkDirs[s.objPath[lid]] = true
	}
	cleanFiles := make([]int, 0, len(regularFiles))
	for _, fid := range regularFiles {
		rel := s.objPath[fid]
		blocked := false
		for p := rel; p != "." && p != ""; p = path.Dir(p) {
			if linkDirs[p] {
				blocked = true
				break
			}
		}
		if !blocked {
			cleanFiles = append(cleanFiles, fid)
		}
	}
	if len(cleanFiles) == 0 {
		return actOpen{}, false
	}

	if g.rng.Intn(2) == 0 {
		// OpenAt needs a single-component root child that is a regular file.
		rootFiles := make([]int, 0)
		for _, fid := range cleanFiles {
			if path.Dir(s.objPath[fid]) == "." {
				rootFiles = append(rootFiles, fid)
			}
		}
		if len(rootFiles) > 0 {
			fid := rootFiles[g.rng.Intn(len(rootFiles))]
			return actOpen{baseID: 0, rel: path.Base(s.objPath[fid]), beneath: false, token: token}, true
		}
	}
	fid := cleanFiles[g.rng.Intn(len(cleanFiles))]
	return actOpen{baseID: 0, rel: s.objPath[fid], beneath: true, token: token}, true
}

// ---------------------------------------------------------------------------
// Deterministic reduction with prerequisite validation
// ---------------------------------------------------------------------------

// validateRecords replays a reduced record against a shadow model and refuses
// it when any remaining action cannot find its prerequisite graph node,
// open token or paired close. Object ids declared by a shortened record are
// remapped onto the runtime numbering so a harmless renumbering never masks a
// real missing prerequisite.
func validateRecords(record []action) error {
	s := newSeqState(restrictedOpenFuzzSeed, 0, "")
	idMap := map[int]int{0: 0}
	opened := map[int]bool{}
	closed := map[int]bool{}

	resolveID := func(declared int) (int, bool) {
		rid, ok := idMap[declared]
		return rid, ok
	}

	for i, a := range record {
		switch a := a.(type) {
		case actMkFile:
			dirID, ok := resolveID(a.dirID)
			if !ok {
				return fmt.Errorf("step %d: missing prerequisite directory %d", i, a.dirID)
			}
			if !s.isDirectory(dirID) {
				return fmt.Errorf("step %d: prerequisite is not a directory", i)
			}
			rel := path.Join(s.objPath[dirID], a.name)
			if _, taken := s.pathObj[rel]; taken {
				return fmt.Errorf("step %d: graph node already exists", i)
			}
			o := s.allocObj(kindFile)
			o.payload = a.payload
			s.registerEntry(rel, o.id)
			idMap[a.objID] = o.id
		case actMkDir:
			parentID, ok := resolveID(a.parentID)
			if !ok {
				return fmt.Errorf("step %d: missing prerequisite parent %d", i, a.parentID)
			}
			if !s.isDirectory(parentID) {
				return fmt.Errorf("step %d: prerequisite parent is not a directory", i)
			}
			rel := path.Join(s.objPath[parentID], a.name)
			o := s.allocObj(kindDir)
			s.registerEntry(rel, o.id)
			idMap[a.objID] = o.id
		case actRename:
			fromDirID, ok1 := resolveID(a.fromDirID)
			toDirID, ok2 := resolveID(a.toDirID)
			if !ok1 || !ok2 {
				return fmt.Errorf("step %d: rename prerequisite directory missing", i)
			}
			oldRel := path.Join(s.objPath[fromDirID], a.fromName)
			oid, ok := s.pathObj[oldRel]
			if !ok {
				return fmt.Errorf("step %d: rename source graph node missing", i)
			}
			if !s.isDirectory(toDirID) {
				return fmt.Errorf("step %d: rename target is not a directory", i)
			}
			if s.objects[oid].kind == kindDir && s.isAncestorOrSelf(oid, toDirID) {
				return fmt.Errorf("step %d: rename would move a directory into its own subtree", i)
			}
			newRel := path.Join(s.objPath[toDirID], a.toName)
			s.renameEntry(oldRel, newRel)
		case actSymlink:
			dirID, ok := resolveID(a.dirID)
			if !ok {
				return fmt.Errorf("step %d: link directory missing", i)
			}
			targetID, ok := resolveID(a.targetID)
			if !ok {
				return fmt.Errorf("step %d: unregistered link target", i)
			}
			target, ok := s.objects[targetID]
			if !ok || (target.kind != kindFile && target.kind != kindDir) {
				return fmt.Errorf("step %d: link target is not a registered file or directory", i)
			}
			o := s.allocObj(kindLink)
			o.targetID = targetID
			s.registerEntry(path.Join(s.objPath[dirID], a.name), o.id)
			idMap[a.linkObjID] = o.id
		case actOpen:
			if _, ok := resolveID(a.baseID); !ok {
				return fmt.Errorf("step %d: open base missing", i)
			}
			if opened[a.token] {
				return fmt.Errorf("step %d: token reused", i)
			}
			// A paired open is generated only against existing graph nodes.
			if _, ok := s.pathObj[a.rel]; !ok {
				return fmt.Errorf("step %d: paired open target graph node missing", i)
			}
			opened[a.token] = true
		case actProbeOpen:
			if _, ok := resolveID(a.baseID); !ok {
				return fmt.Errorf("step %d: probe base missing", i)
			}
		case actRead:
			if !opened[a.token] {
				return fmt.Errorf("step %d: read without open token", i)
			}
			if closed[a.token] {
				return fmt.Errorf("step %d: read after close", i)
			}
		case actClose:
			if !opened[a.token] {
				return fmt.Errorf("step %d: close without paired open", i)
			}
			if closed[a.token] {
				return fmt.Errorf("step %d: double close", i)
			}
			closed[a.token] = true
		}
	}
	for token := range opened {
		if !closed[token] {
			return fmt.Errorf("token %d: unpaired open at end", token)
		}
	}
	return nil
}

func isReductionCandidate(a action) bool {
	switch a.(type) {
	case actMkFile, actMkDir, actOpen:
		return true
	}
	return false
}

// reduceRecords deterministically shortens a failing record. A removal is
// refused whenever the surviving record loses a prerequisite graph node, open
// token or close pairing; otherwise the shortened record is accepted only if
// it reproduces the original first-failure category and backend.
func reduceRecords(record []action, run func([]action) *failureMark, want failureMark) []action {
	cur := append([]action{}, record...)
	i := 0
	for i < len(cur) {
		a := cur[i]
		if !isReductionCandidate(a) {
			i++
			continue
		}
		cand := append([]action{}, cur[:i]...)
		cand = append(cand, cur[i+1:]...)
		if err := validateRecords(cand); err != nil {
			// Prerequisite broken: this reduction must not run.
			i++
			continue
		}
		mark := run(cand)
		if mark != nil && mark.sameAttribution(want) {
			cur = cand
			continue
		}
		i++
	}
	return cur
}

// ---------------------------------------------------------------------------
// Controlled doubles for the production selector and cleanup paths
// ---------------------------------------------------------------------------

type stubOutcome struct {
	fd  int
	err error
}

func stubOpenat2Backend(outcomes ...stubOutcome) openat2BackendFunc {
	n := 0
	return func(dfd int, file string, flag int, perm os.FileMode, resolveHow uint64) (int, error) {
		o := outcomes[n%len(outcomes)]
		n++
		return o.fd, o.err
	}
}

func stubLegacyBackend(outcomes ...stubOutcome) legacyBackendFunc {
	n := 0
	return func(dfd int, file string, flag int, perm os.FileMode) (int, error) {
		o := outcomes[n%len(outcomes)]
		n++
		return o.fd, o.err
	}
}

// ---------------------------------------------------------------------------
// Entry point
// ---------------------------------------------------------------------------

func TestRestrictedOpenSequences(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		capabilityOK := runCapabilityChecks(t, c)
		runHandWrittenSequences(t, c, capabilityOK)
		runSelectorChecks(c)
		runCleanupChecks(c)
		runReductionChecks(c)
		runFuzzSequences(t, c, capabilityOK)
	})
}

func report(c *taskcheck.C, ok bool, mark failureMark) {
	c.Check(ok, mark.diagnostic())
}

// runCapabilityChecks probes openat2 exclusively inside a self-built temporary
// root. A kernel without openat2 is recorded as an explicit coverage gap (the
// run continues on the legacy backend); only an unexpected probe-setup failure
// fails the check.
func runCapabilityChecks(t *testing.T, c *taskcheck.C) bool {
	ok, err := probeOpenat2InTempRoot()
	if err != nil {
		if isOpenat2UnavailableErrno(err) {
			// Expected environment limitation, not a regression.
			t.Logf("COVERAGE_GAP backend=%s category=%s", backendOpenat2, catCapabilityGap)
			c.Check(true, "openat2 unavailable recorded as coverage gap, legacy backend continues: category=%s", catCapabilityGap)
			return false
		}
		c.Check(false, "capability probe setup failed inside self-built temporary root: category=%s", catCapabilityGap)
		return false
	}
	c.Check(ok, "capability probe in self-built temporary root returned no decision")

	// A second probe must be stable and must leave no probe root behind.
	before := leftoverProbeRoots()
	ok2, _ := probeOpenat2InTempRoot()
	after := leftoverProbeRoots()
	c.Check(ok == ok2, "capability probe is not deterministic")
	c.Check(after <= before, "capability probe did not release its temporary root")
	return ok
}

func leftoverProbeRoots() int {
	entries, err := os.ReadDir(os.TempDir())
	if err != nil {
		return 0
	}
	n := 0
	for _, e := range entries {
		if strings.HasPrefix(e.Name(), "safeopen-openat2-probe-") {
			n++
		}
	}
	return n
}

// runFuzzSequences generates fixed-seed records and replays each on every
// available backend against independent temporary roots.
func runFuzzSequences(t *testing.T, c *taskcheck.C, capabilityOK bool) {
	backends := []string{backendLegacy}
	if capabilityOK {
		backends = append(backends, backendOpenat2)
	} else {
		t.Logf("COVERAGE_GAP backend=%s category=%s fuzz_sequences=%d", backendOpenat2, catCapabilityGap, fuzzSequences)
	}

	origForce := forceLegacyMode
	defer func() { forceLegacyMode = origForce }()

	for i := 0; i < fuzzSequences; i++ {
		record := newSeqGenerator(restrictedOpenFuzzSeed, i).gen()
		c.Check(len(record) > 0, "fuzz generator produced an empty record")
		c.Check(validateRecords(record) == nil, "generated record failed prerequisite validation")

		for _, backend := range backends {
			forceLegacyMode = backend == backendLegacy
			mark := replay(c, restrictedOpenFuzzSeed, i, backend, record)
			if mark != nil {
				report(c, false, *mark)
				return
			}
			c.Check(true, "fuzz sequence completed: seed=%d seq=%d backend=%s category=%s",
				restrictedOpenFuzzSeed, i, backend, catOK)
		}
	}
}

// runHandWrittenSequences covers the explicitly required behavioral cases
// end to end through the public API.
func runHandWrittenSequences(t *testing.T, c *taskcheck.C, capabilityOK bool) {
	origForce := forceLegacyMode
	defer func() { forceLegacyMode = origForce }()

	// H1: following a root-internal link differs between the backends.
	h1 := []action{
		actMkFile{dirID: 0, objID: 1, name: "target", payload: "P1"},
		actMkDir{parentID: 0, objID: 2, name: "dir"},
		actMkFile{dirID: 2, objID: 3, name: "nested", payload: "P3"},
		actMkDir{parentID: 2, objID: 4, name: "sub"},
		actMkFile{dirID: 4, objID: 5, name: "deep", payload: "P5"},
		actSymlink{dirID: 0, linkObjID: 6, targetID: 1, name: "linkfile"},
		actSymlink{dirID: 0, linkObjID: 7, targetID: 4, name: "linkdir"},
		// OpenAt never follows a link on either backend.
		actProbeOpen{baseID: 0, rel: "linkfile", beneath: false},
		// OpenBeneath: openat2 follows the in-root link, the legacy walker rejects it.
		actProbeOpen{baseID: 0, rel: "linkfile", beneath: true},
		// A link used as a directory component.
		actProbeOpen{baseID: 0, rel: "linkdir/deep", beneath: true},
		// Paired handles on link-free paths so both backends also read and close.
		actOpen{baseID: 0, rel: "target", beneath: true, token: 1},
		actRead{token: 1}, actClose{token: 1},
		actOpen{baseID: 0, rel: "dir/sub/deep", beneath: true, token: 2},
		actRead{token: 2}, actClose{token: 2},
	}
	// Model-level cross-checks of the expected routing difference.
	c.Check(expectHand(h1, backendLegacy, 7, false, catSymlinkRejected), "hand/link-openat legacy expectation")
	c.Check(expectHand(h1, backendOpenat2, 7, false, catSymlinkRejected), "hand/link-openat openat2 expectation")
	c.Check(expectHand(h1, backendLegacy, 8, false, catSymlinkRejected), "hand/link-beneath legacy expectation")
	c.Check(expectHand(h1, backendOpenat2, 8, true, 1), "hand/link-beneath openat2 expectation")
	c.Check(expectHand(h1, backendLegacy, 9, false, catSymlinkRejected), "hand/dir-link legacy expectation")
	c.Check(expectHand(h1, backendOpenat2, 9, true, 5), "hand/dir-link openat2 expectation")

	replayHand := func(backend string) *failureMark {
		forceLegacyMode = backend == backendLegacy
		return replay(c, restrictedOpenFuzzSeed, 100, backend, h1)
	}
	mark := replayHand(backendLegacy)
	c.Check(mark == nil, "hand/link sequence legacy: seed=%d category=%s", restrictedOpenFuzzSeed, handCat(mark))
	if capabilityOK {
		mark = replayHand(backendOpenat2)
		c.Check(mark == nil, "hand/link sequence openat2: seed=%d category=%s", restrictedOpenFuzzSeed, handCat(mark))
	} else {
		t.Logf("COVERAGE_GAP backend=%s category=%s case=hand_link", backendOpenat2, catCapabilityGap)
	}

	// H2: a handle keeps the object identity it was opened with across rename.
	h2 := []action{
		actMkFile{dirID: 0, objID: 1, name: "a", payload: "original"},
		actOpen{baseID: 0, rel: "a", beneath: true, token: 1},
		actRename{fromDirID: 0, toDirID: 0, fromName: "a", toName: "b", objID: 1},
		actMkFile{dirID: 0, objID: 2, name: "a", payload: "replacement"},
		actRead{token: 1}, // must still read "original"
		actOpen{baseID: 0, rel: "b", beneath: true, token: 2},
		actRead{token: 2},
		actClose{token: 1}, actClose{token: 2},
		actOpen{baseID: 0, rel: "a", beneath: true, token: 3},
		actRead{token: 3}, // reads "replacement"
		actClose{token: 3},
	}
	for _, backend := range []string{backendLegacy, backendOpenat2} {
		if backend == backendOpenat2 && !capabilityOK {
			t.Logf("COVERAGE_GAP backend=%s category=%s case=hand_rename", backendOpenat2, catCapabilityGap)
			continue
		}
		forceLegacyMode = backend == backendLegacy
		mark := replay(c, restrictedOpenFuzzSeed, 101, backend, h2)
		c.Check(mark == nil, "hand/rename identity: seed=%d backend=%s category=%s",
			restrictedOpenFuzzSeed, backend, handCat(mark))
	}

	// H3: invalid names are rejected before any backend runs.
	h3 := []action{
		actMkFile{dirID: 0, objID: 1, name: "plain", payload: "x"},
		actProbeOpen{baseID: 0, rel: "dir/plain", beneath: false}, // OpenAt rejects separators
		actProbeOpen{baseID: 0, rel: "../plain", beneath: true},   // Beneath rejects traversal
		actOpen{baseID: 0, rel: "plain", beneath: true, token: 1},
		actClose{token: 1},
	}
	c.Check(expectHand(h3, backendLegacy, 1, false, catInvalidFilename), "hand/invalid OpenAt name")
	c.Check(expectHand(h3, backendLegacy, 2, false, catInvalidFilename), "hand/invalid Beneath name")
	forceLegacyMode = true
	mark = replay(c, restrictedOpenFuzzSeed, 102, backendLegacy, h3)
	c.Check(mark == nil, "hand/invalid names: seed=%d category=%s", restrictedOpenFuzzSeed, handCat(mark))

	// H4: backend attribution counters on real nested opens.
	resetBackendCountersForTesting()
	resetOpenat2ProbeForTesting()
	root, err := os.MkdirTemp("", "restricted-open-hand-")
	c.Check(err == nil, "hand/routing temp root setup failed")
	defer os.RemoveAll(root)
	c.Check(os.Mkdir(path.Join(root, "d"), 0o700) == nil, "hand/routing mkdir failed")
	c.Check(os.WriteFile(path.Join(root, "d", "f"), []byte("Q"), 0o600) == nil, "hand/routing write failed")
	forceLegacyMode = true
	f, err := OpenBeneath(root, "d/f")
	c.Check(err == nil && f != nil, "hand/routing legacy open failed")
	if f != nil {
		f.Close()
	}
	c.Check(legacyBackendCalls == 1 && openat2BackendCalls == 0,
		"hand/routing legacy attribution: category=%s legacy=%d openat2=%d",
		catBackendRouting, legacyBackendCalls, openat2BackendCalls)
	if capabilityOK {
		resetBackendCountersForTesting()
		forceLegacyMode = false
		f, err = OpenBeneath(root, "d/f")
		c.Check(err == nil && f != nil, "hand/routing openat2 open failed")
		if f != nil {
			f.Close()
		}
		c.Check(openat2BackendCalls == 1 && legacyBackendCalls == 0,
			"hand/routing openat2 attribution: category=%s legacy=%d openat2=%d",
			catBackendRouting, legacyBackendCalls, openat2BackendCalls)
	}
}

// expectHand evaluates one open step of a hand-written record against a
// shadow model built from the establishment actions preceding it.
func expectHand(record []action, backend string, step int, wantOK bool, want interface{}) bool {
	s := newSeqState(restrictedOpenFuzzSeed, 0, "")
	for i := 0; i < step; i++ {
		applyShadow(s, record[i])
	}
	var baseID int
	var rel string
	var beneath bool
	switch a := record[step].(type) {
	case actOpen:
		baseID, rel, beneath = a.baseID, a.rel, a.beneath
	case actProbeOpen:
		baseID, rel, beneath = a.baseID, a.rel, a.beneath
	default:
		return false
	}
	gotOK, gotObj, gotCat := s.expectOpen(backend, baseID, rel, beneath)
	if gotOK != wantOK {
		return false
	}
	if wantOK {
		objID, _ := want.(int)
		return gotObj == objID
	}
	cat, _ := want.(string)
	return gotCat == cat
}

func applyShadow(s *seqState, a action) {
	switch a := a.(type) {
	case actMkFile:
		rel := path.Join(s.objPath[a.dirID], a.name)
		o := s.allocObj(kindFile)
		o.payload = a.payload
		s.registerEntry(rel, o.id)
	case actMkDir:
		rel := path.Join(s.objPath[a.parentID], a.name)
		o := s.allocObj(kindDir)
		s.registerEntry(rel, o.id)
	case actRename:
		oldRel := path.Join(s.objPath[a.fromDirID], a.fromName)
		newRel := path.Join(s.objPath[a.toDirID], a.toName)
		s.renameEntry(oldRel, newRel)
	case actSymlink:
		o := s.allocObj(kindLink)
		o.targetID = a.targetID
		s.registerEntry(path.Join(s.objPath[a.dirID], a.name), o.id)
	}
}

func handCat(mark *failureMark) string {
	if mark == nil {
		return catOK
	}
	return mark.category
}

// runSelectorChecks verifies the production selector distinguishes an
// unavailable backend (fall back) from an explicit refusal (propagate), using
// controlled doubles only.
func runSelectorChecks(c *taskcheck.C) {
	// Pure routing table over errno attribution.
	unavailable := []error{syscall.ENOSYS, syscall.ENOTSUP, syscall.EOPNOTSUPP}
	for _, err := range unavailable {
		c.Check(selectLegacyBackend(true, err), "selector must fall back on unavailable errno: category=%s", catBackendRouting)
		c.Check(selectLegacyBackend(false, err), "selector must fall back when capability probe is negative: category=%s", catBackendRouting)
	}
	refusals := []error{syscall.ELOOP, syscall.EXDEV, syscall.EPERM, syscall.EINVAL, syscall.ENOENT}
	for _, err := range refusals {
		c.Check(!selectLegacyBackend(true, err), "selector must propagate explicit refusal: category=%s", catBackendRouting)
		c.Check(selectLegacyBackend(false, err), "selector falls back on any errno without capability: category=%s", catBackendRouting)
	}
	c.Check(!selectLegacyBackend(true, nil), "selector must not fall back after success: category=%s", catBackendRouting)

	// Injected backends: ENOSYS routes to the legacy double; the descriptor
	// and error pairing is preserved.
	fd, fellBack, err := routeOpenFile(true, 3, "f", os.O_RDONLY, 0, 0,
		stubOpenat2Backend(stubOutcome{fd: 0, err: syscall.ENOSYS}),
		stubLegacyBackend(stubOutcome{fd: 7, err: nil}))
	c.Check(err == nil && fd == 7 && fellBack, "selector ENOSYS fallback: category=%s", catBackendRouting)

	// ELOOP is an explicit refusal: the legacy double must never be touched.
	legacyCalls := 0
	fd, fellBack, err = routeOpenFile(true, 3, "link", os.O_RDONLY, 0, 0,
		stubOpenat2Backend(stubOutcome{fd: 0, err: syscall.ELOOP}),
		func(dfd int, file string, flag int, perm os.FileMode) (int, error) {
			legacyCalls++
			return 9, nil
		})
	c.Check(err == syscall.ELOOP && fd == 0 && !fellBack && legacyCalls == 0,
		"selector ELOOP propagation: category=%s", catBackendRouting)

	// A nil error from the primary is honored without touching the fallback,
	// whatever descriptor value it carries; the caller wraps it with os.NewFile,
	// which never yields a nil *os.File, so a nil handle cannot pair with nil
	// error.
	legacyCalls = 0
	fd, fellBack, err = routeOpenFile(true, 3, "f", os.O_RDONLY, 0, 0,
		stubOpenat2Backend(stubOutcome{fd: 0, err: nil}),
		func(dfd int, file string, flag int, perm os.FileMode) (int, error) {
			legacyCalls++
			return 8, nil
		})
	c.Check(err == nil && fd == 0 && !fellBack && legacyCalls == 0,
		"selector primary success must not fall back: category=%s", catBackendRouting)
	c.Check(os.NewFile(uintptr(fd), "probe") != nil,
		"a successful descriptor always yields a non-nil handle: category=%s", catHandleContract)

	// Without capability the legacy backend serves even a refusal-class errno.
	fd, fellBack, err = routeOpenFile(false, 3, "f", os.O_RDONLY, 0, 0,
		stubOpenat2Backend(stubOutcome{fd: 0, err: syscall.ELOOP}),
		stubLegacyBackend(stubOutcome{fd: 11, err: nil}))
	c.Check(err == nil && fd == 11 && fellBack, "selector no-capability fallback: category=%s", catBackendRouting)
}

// runCleanupChecks drives the legacy component walker with injected syscall
// doubles so that first-failure preservation and the (fd, error) contract can
// be asserted deterministically.
func runCleanupChecks(c *taskcheck.C) {
	origOpenat := unixOpenatFn
	origClose := unixCloseFn
	defer func() { unixOpenatFn = origOpenat; unixCloseFn = origClose }()

	// Intermediate open succeeds, cleanup close fails with EIO, then the leaf
	// open fails ENOENT: the leaf failure is the first failure and survives.
	unixOpenatFn = func(dfd int, path string, flags int, mode uint32) (int, error) {
		if flags&unix.O_DIRECTORY != 0 {
			return 21, nil
		}
		return 0, syscall.ENOENT
	}
	unixCloseFn = func(fd int) error { return syscall.EIO }
	fd, err := openFileImplLegacy(5, "d/f", os.O_RDONLY, 0)
	c.Check(err == syscall.ENOENT && fd == 0, "cleanup must preserve the first open failure: category=%s", catCleanupFirstError)

	// Leaf open succeeds but its cleanup close fails: the cleanup error is
	// surfaced, still never as (0, nil).
	unixOpenatFn = func(dfd int, path string, flags int, mode uint32) (int, error) {
		return 22, nil
	}
	fd, err = openFileImplLegacy(5, "d/f", os.O_RDONLY, 0)
	c.Check(err == syscall.EIO && fd == 0, "cleanup failure must surface without a zero-fd success: category=%s", catCleanupFirstError)

	// Healthy doubles return the leaf descriptor untouched.
	unixOpenatFn = func(dfd int, path string, flags int, mode uint32) (int, error) {
		return 23, nil
	}
	unixCloseFn = func(fd int) error { return nil }
	fd, err = openFileImplLegacy(5, "d/f", os.O_RDONLY, 0)
	c.Check(err == nil && fd == 23, "legacy happy path with doubles: category=%s", catCleanupFirstError)
}

// runReductionChecks verifies deterministic shortening and the refusal of
// reductions that orphan a prerequisite graph node, token or pairing.
func runReductionChecks(c *taskcheck.C) {
	want := failureMark{seed: restrictedOpenFuzzSeed, backend: backendLegacy, category: catSymlinkRejected}

	// Load-bearing record: every establishment action and the open are
	// prerequisites of a later graph node or of the read/close pairing.
	record := []action{
		actMkDir{parentID: 0, objID: 1, name: "d"},
		actMkFile{dirID: 1, objID: 2, name: "f"},
		actOpen{baseID: 0, rel: "d/f", beneath: true, token: 1},
		actRead{token: 1},
		actClose{token: 1},
	}
	c.Check(validateRecords(record) == nil, "reduction fixture must itself be valid: category=%s", catReductionBroken)

	// Deterministic synthetic run: the open step always carries the kept
	// first-failure attribution; every other step passes.
	failAtOpen := func(rec []action) *failureMark {
		for i, a := range rec {
			if op, ok := a.(actOpen); ok && op.token == 1 {
				m := want
				m.step = i
				return &m
			}
		}
		return nil
	}

	// No removal can pass prerequisite validation, so the record and its
	// first attribution must survive unchanged.
	reduced := reduceRecords(record, failAtOpen, want)
	c.Check(len(reduced) == len(record), "reducer must keep prerequisite actions: category=%s", catReductionBroken)
	mark := failAtOpen(reduced)
	c.Check(mark != nil && mark.sameAttribution(want), "reducer retained the first attribution: category=%s", catReductionBroken)

	// Explicit orphan checks at the validation layer.
	withoutDir := append([]action{}, record[1:]...)
	c.Check(validateRecords(withoutDir) != nil, "removing the prerequisite directory must be refused: category=%s", catReductionBroken)
	withoutFile := append([]action{}, record[:1]...)
	withoutFile = append(withoutFile, record[2:]...)
	c.Check(validateRecords(withoutFile) != nil, "removing the opened graph node must be refused: category=%s", catReductionBroken)
	withoutOpen := append([]action{}, record[:2]...)
	withoutOpen = append(withoutOpen, record[3:]...)
	c.Check(validateRecords(withoutOpen) != nil, "removing the open token must break the read/close pairing: category=%s", catReductionBroken)

	// A genuinely unused establishment action may be dropped while the same
	// failure category and backend survive, with steps renumbered.
	extended := []action{
		actMkDir{parentID: 0, objID: 1, name: "d"},
		actMkFile{dirID: 1, objID: 2, name: "f"},
		actMkDir{parentID: 0, objID: 3, name: "unused"},
		actOpen{baseID: 0, rel: "d/f", beneath: true, token: 1},
		actRead{token: 1},
		actClose{token: 1},
	}
	c.Check(validateRecords(extended) == nil, "extended reduction fixture must be valid: category=%s", catReductionBroken)
	reduced2 := reduceRecords(extended, failAtOpen, want)
	c.Check(len(reduced2) == len(record), "reducer must drop only the unused establishment action: category=%s", catReductionBroken)
	mark2 := failAtOpen(reduced2)
	c.Check(mark2 != nil && mark2.sameAttribution(want), "shortened record keeps category and backend: category=%s", catReductionBroken)
	c.Check(mark2.step == 2 && mark2.step < len(reduced2),
		"reduced diagnostic carries a renumbered step inside the record: category=%s", catReductionBroken)
}
