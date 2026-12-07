package modulegraph

import (
	"errors"
	"fmt"
	"path"
	"strings"
	"sync/atomic"

	"go.starlark.net/starlark"
)

// ErrStale reports that the base version supplied to Reload was not the
// published version, either when the update began or when it was ready to
// publish because a concurrent update won the race.
var ErrStale = errors.New("modulegraph: stale base version")

// Options controls optional behaviour of a Manager.
type Options struct {
	// Print receives a message emitted by a top-level print statement of
	// the named module during initialization. It may block; it is never
	// called while the manager's published snapshot is being held.
	Print func(module, message string)
}

// A Manager owns a sequence of published module-graph snapshots.
type Manager struct {
	opts    Options
	current atomic.Pointer[Snapshot]
}

// A Snapshot is an immutable published generation of the module graph.
// It contains only modules reachable from the roots. A snapshot remains
// usable without manual release; the manager only drops it when it is no
// longer current and no caller retains it.
type Snapshot struct {
	version uint64
	roots   []string
	sources map[string]string
	modules map[string]*moduleEntry
}

type moduleEntry struct {
	source  string
	deps    []string
	globals starlark.StringDict
}

// Version returns the generation number of the snapshot. The first
// successfully published generation has version 1.
func (s *Snapshot) Version() uint64 { return s.version }

// Globals returns a copy of the frozen exported globals of the named
// module. It reports false if the module is not reachable from the roots
// of the snapshot. Mutating the returned dictionary does not affect the
// snapshot; all values in it are frozen.
func (s *Snapshot) Globals(module string) (starlark.StringDict, bool) {
	m, ok := s.modules[module]
	if !ok {
		return nil, false
	}
	d := make(starlark.StringDict, len(m.globals))
	for name, value := range m.globals {
		d[name] = value
	}
	return d, true
}

// New builds the first published snapshot from the supplied source table.
// Module keys and root entries must be cleaned, non-empty paths relative
// to the virtual root. Roots retain their order. The manager takes copies
// of the source table and root slice.
func New(sources map[string]string, roots []string, opts Options) (*Manager, error) {
	sourceCopy := make(map[string]string, len(sources))
	for name, src := range sources {
		if err := validateModuleName(name); err != nil {
			return nil, fmt.Errorf("modulegraph: source %q: %w", name, err)
		}
		sourceCopy[name] = src
	}
	rootCopy := make([]string, len(roots))
	copy(rootCopy, roots)
	for _, root := range rootCopy {
		if err := validateModuleName(root); err != nil {
			return nil, fmt.Errorf("modulegraph: root %q: %w", root, err)
		}
	}

	m := &Manager{opts: opts}
	snap, err := buildSnapshot(nil, rootCopy, sourceCopy, 1, opts)
	if err != nil {
		return nil, err
	}
	m.current.Store(snap)
	return m, nil
}

// Current returns the currently published snapshot. It never blocks on an
// in-progress build.
func (m *Manager) Current() *Snapshot { return m.current.Load() }

// Reload applies source changes relative to the snapshot whose version is
// base and publishes a new generation if the source table actually changed.
// A nil change value deletes the module; a non-nil value replaces its whole
// source. The change map and pointed-to strings are copied before the call
// returns.
//
// A replacement with identical bytes, or deletion of a module that is not
// present, leaves the source table unchanged and returns the same snapshot.
// If base is not the published version, or a concurrent Reload publishes
// first, Reload returns ErrStale. A failed build publishes nothing and
// caches nothing from the failed candidate.
func (m *Manager) Reload(base uint64, changes map[string]*string) (*Snapshot, error) {
	cur := m.current.Load()
	if cur == nil || cur.version != base {
		return nil, ErrStale
	}

	next := make(map[string]string, len(cur.sources)+len(changes))
	for name, src := range cur.sources {
		next[name] = src
	}
	for name, src := range changes {
		if err := validateModuleName(name); err != nil {
			return nil, fmt.Errorf("modulegraph: source %q: %w", name, err)
		}
		if src == nil {
			delete(next, name)
		} else {
			next[name] = *src
		}
	}

	if sameSourceTable(cur.sources, next) {
		// There is nothing new to publish. CompareAndSwap reports failure if a
		// concurrent update replaced the snapshot while we were checking, so a
		// no-op can never succeed against a superseded base.
		if !m.current.CompareAndSwap(cur, cur) {
			return nil, ErrStale
		}
		return cur, nil
	}

	snap, err := buildSnapshot(cur, cur.roots, next, cur.version+1, m.opts)
	if err != nil {
		return nil, err
	}
	if !m.current.CompareAndSwap(cur, snap) {
		return nil, ErrStale
	}
	return snap, nil
}

func sameSourceTable(a, b map[string]string) bool {
	if len(a) != len(b) {
		return false
	}
	for name, src := range a {
		if other, ok := b[name]; !ok || other != src {
			return false
		}
	}
	return true
}

// validateModuleName accepts only cleaned, non-empty relative slash paths.
func validateModuleName(name string) error {
	if name == "" {
		return fmt.Errorf("module name is empty")
	}
	if strings.HasPrefix(name, "/") || path.IsAbs(name) {
		return fmt.Errorf("module name must be relative")
	}
	clean := path.Clean(name)
	if clean != name {
		return fmt.Errorf("module name is not clean")
	}
	if clean == "." || clean == ".." || strings.HasPrefix(clean, "../") {
		return fmt.Errorf("module name must not escape the virtual root")
	}
	return nil
}

// resolveImport resolves a load name relative to the importing module's
// directory. Internal "." and ".." components are permitted; escaping the
// virtual root is not.
func resolveImport(importer, loadName string) (string, error) {
	if loadName == "" {
		return "", fmt.Errorf("load name is empty")
	}
	if strings.HasPrefix(loadName, "/") || path.IsAbs(loadName) {
		return "", fmt.Errorf("load name must be relative")
	}
	resolved := path.Join(path.Dir(importer), loadName)
	if resolved == "" || resolved == "." || resolved == ".." || strings.HasPrefix(resolved, "../") || strings.HasPrefix(resolved, "/") {
		return "", fmt.Errorf("load %q from %q escapes the virtual root", loadName, importer)
	}
	return resolved, nil
}

type buildNode struct {
	source  string
	program *starlark.Program
	deps    []string
}

type builder struct {
	sources map[string]string
	opts    Options

	nodes  map[string]*buildNode
	colors map[string]uint8 // 1 while visiting, 2 when complete
	stack  []string
}

func buildSnapshot(prev *Snapshot, roots []string, sources map[string]string, version uint64, opts Options) (*Snapshot, error) {
	b := &builder{
		sources: sources,
		opts:    opts,
		nodes:   make(map[string]*buildNode),
		colors:  make(map[string]uint8),
	}
	for _, root := range roots {
		if err := b.visit(root); err != nil {
			return nil, err
		}
	}

	needInit := b.initializationSet(prev, sources)

	// Initialize (or reuse) reachable modules in dependency order. The
	// candidate's globals stay local until the whole candidate succeeds.
	globals := make(map[string]starlark.StringDict, len(b.nodes))
	state := make(map[string]uint8, len(b.nodes)) // 1 initializing, 2 complete
	var ensure func(string) (starlark.StringDict, error)
	ensure = func(name string) (starlark.StringDict, error) {
		switch state[name] {
		case 2:
			return globals[name], nil
		case 1:
			return nil, fmt.Errorf("modulegraph: import cycle involving %q", name)
		}
		node := b.nodes[name]
		state[name] = 1
		// Resolve dependencies first even when this module is reused, so every
		// reachable module gets an entry in the new snapshot's export map.
		for _, dep := range node.deps {
			if _, err := ensure(dep); err != nil {
				return nil, err
			}
		}
		if !needInit[name] {
			// Reuse the identity of the old frozen export dictionary: the
			// source did not change and no dependency of it changed.
			globals[name] = prev.modules[name].globals
			state[name] = 2
			return globals[name], nil
		}

		thread := &starlark.Thread{Name: name}
		if b.opts.Print != nil {
			printFn := b.opts.Print
			thread.Print = func(_ *starlark.Thread, message string) {
				printFn(name, message)
			}
		}
		thread.Load = func(_ *starlark.Thread, loadName string) (starlark.StringDict, error) {
			resolved, err := resolveImport(name, loadName)
			if err != nil {
				return nil, err
			}
			return ensure(resolved)
		}
		g, err := node.program.Init(thread, nil)
		if err != nil {
			return nil, fmt.Errorf("modulegraph: initialize %q: %w", name, err)
		}
		g.Freeze()
		globals[name] = g
		state[name] = 2
		return g, nil
	}

	for _, root := range roots {
		if _, err := ensure(root); err != nil {
			return nil, err
		}
	}

	snap := &Snapshot{
		version: version,
		roots:   roots,
		sources: sources,
		modules: make(map[string]*moduleEntry, len(b.nodes)),
	}
	for name, node := range b.nodes {
		snap.modules[name] = &moduleEntry{
			source:  node.source,
			deps:    node.deps,
			globals: globals[name],
		}
	}
	return snap, nil
}

func (b *builder) visit(name string) error {
	switch b.colors[name] {
	case 1:
		return b.cycleError(name)
	case 2:
		return nil
	}

	src, ok := b.sources[name]
	if !ok {
		return b.missingError(name)
	}
	_, program, err := starlark.SourceProgram(name, src, func(string) bool { return false })
	if err != nil {
		return fmt.Errorf("modulegraph: build %q: %w", name, err)
	}

	node := &buildNode{source: src, program: program}
	b.nodes[name] = node
	b.colors[name] = 1
	b.stack = append(b.stack, name)

	seen := make(map[string]bool)
	for i := 0; i < program.NumLoads(); i++ {
		loadName, pos := program.Load(i)
		resolved, err := resolveImport(name, loadName)
		if err != nil {
			return fmt.Errorf("modulegraph: module %q: load %q at %s: %w", name, loadName, pos, err)
		}
		if !seen[resolved] {
			seen[resolved] = true
			node.deps = append(node.deps, resolved)
		}
	}
	for _, dep := range node.deps {
		if err := b.visit(dep); err != nil {
			return err
		}
	}

	b.colors[name] = 2
	b.stack = b.stack[:len(b.stack)-1]
	return nil
}

func (b *builder) missingError(name string) error {
	chain := append(append([]string(nil), b.stack...), name)
	return fmt.Errorf("modulegraph: missing module %q (import path: %s)", name, strings.Join(chain, " -> "))
}

func (b *builder) cycleError(name string) error {
	chain := append(append([]string(nil), b.stack...), name)
	return fmt.Errorf("modulegraph: import cycle: %s", strings.Join(chain, " -> "))
}

// initializationSet determines which modules of the new reachable graph
// must run their top-level code again. The invalidation closure is taken
// over the old graph: changed modules and everything that (transitively)
// depended on them there. Modules that were not reachable before are new
// and must be initialized as well.
func (b *builder) initializationSet(prev *Snapshot, sources map[string]string) map[string]bool {
	need := make(map[string]bool)
	if prev == nil {
		for name := range b.nodes {
			need[name] = true
		}
		return need
	}

	invalid := make(map[string]bool)
	queue := make([]string, 0)
	for name, old := range prev.modules {
		src, ok := sources[name]
		if !ok || src != old.source {
			invalid[name] = true
			queue = append(queue, name)
		}
	}

	reverse := make(map[string][]string)
	for name, old := range prev.modules {
		for _, dep := range old.deps {
			reverse[dep] = append(reverse[dep], name)
		}
	}
	for len(queue) > 0 {
		name := queue[0]
		queue = queue[1:]
		for _, dependent := range reverse[name] {
			if !invalid[dependent] {
				invalid[dependent] = true
				queue = append(queue, dependent)
			}
		}
	}

	for name := range b.nodes {
		if _, existed := prev.modules[name]; !existed || invalid[name] {
			need[name] = true
		}
	}
	return need
}
