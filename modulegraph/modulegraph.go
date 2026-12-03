// This file implements the Manager and Snapshot types declared by the
// package doc: a versioned, atomically published graph of Starlark modules.
//
// A Manager owns a virtual source tree addressed by slash-separated paths
// relative to a virtual root. Each successful Reload builds a complete
// candidate graph from the current sources and publishes it atomically as a
// Snapshot; snapshots already handed out keep working against the frozen
// module values they were built from.
package modulegraph

import (
	"errors"
	"fmt"
	"path"
	"strings"
	"sync"
	"sync/atomic"

	"go.starlark.net/starlark"
)

// ErrStale is returned by Reload when its base argument does not match the
// version of the currently published snapshot, either at the start of the
// reload or at the moment of publication.
var ErrStale = errors.New("modulegraph: stale reload base")

// Options configures a Manager.
type Options struct {
	// Print receives every message produced by a top-level print statement,
	// together with the name of the module that produced it. The callback may
	// block; doing so never prevents Current from returning the published
	// snapshot. A nil Print leaves Starlark's default behavior in place.
	Print func(module, message string)
}

// A module is one parsed program together with the frozen globals produced by
// its top-level code in a particular candidate build.
type module struct {
	name    string
	src     string
	prog    *starlark.Program
	deps    []string // resolved module names, in load-statement order
	globals starlark.StringDict
}

// Snapshot is an immutable, published generation of the module graph.
//
// Every value reachable from a snapshot is frozen. Old snapshots remain valid
// indefinitely: functions obtained from an old snapshot keep closing over the
// module values of their own generation.
type Snapshot struct {
	version uint64
	modules map[string]*module // only modules reachable from the roots
}

// Version returns the generation number of the snapshot. The first
// successfully published generation is 1.
func (s *Snapshot) Version() uint64 { return s.version }

// Globals returns a copy of the frozen global dictionary of the named module.
// The returned map may be modified by the caller without affecting the
// snapshot; the values inside it stay frozen and shared with the snapshot.
// It reports false when the module is not part of the snapshot.
func (s *Snapshot) Globals(moduleName string) (starlark.StringDict, bool) {
	mod, ok := s.modules[moduleName]
	if !ok {
		return nil, false
	}
	out := make(starlark.StringDict, len(mod.globals))
	for name, v := range mod.globals {
		out[name] = v
	}
	return out, true
}

// Manager serializes reloads and holds the published snapshot.
type Manager struct {
	mu      sync.Mutex
	roots   []string
	opts    Options
	sources map[string]string // full source table, including unreachable modules

	// prev holds the modules of the currently published snapshot, and is the
	// cache the next candidate build reuses frozen export values from. It is
	// only ever read or written while mu is held.
	prev map[string]*module

	current atomic.Pointer[Snapshot]
}

// New creates a Manager and publishes its first snapshot (version 1) by
// loading the fixed roots, in order, from sources.
//
// The sources map, its strings and the roots slice are copied: later mutation
// by the caller has no effect on the Manager.
func New(sources map[string]string, roots []string, opts Options) (*Manager, error) {
	m := &Manager{
		opts:    opts,
		sources: make(map[string]string, len(sources)),
		roots:   make([]string, len(roots)),
	}

	for name, src := range sources {
		clean, err := cleanName(name)
		if err != nil {
			return nil, fmt.Errorf("modulegraph: invalid source key: %v", err)
		}
		m.sources[clean] = src
	}
	for i, r := range roots {
		clean, err := cleanName(r)
		if err != nil {
			return nil, fmt.Errorf("modulegraph: invalid root: %v", err)
		}
		m.roots[i] = clean
	}

	mods, err := m.build(m.sources, nil)
	if err != nil {
		return nil, err
	}

	m.prev = mods
	m.current.Store(&Snapshot{version: 1, modules: mods})
	return m, nil
}

// Current returns the most recently published snapshot. It never blocks on a
// Reload in progress, even one blocked inside an Options.Print callback.
func (m *Manager) Current() *Snapshot {
	return m.current.Load()
}

// Reload applies changes to the source table and publishes a new snapshot.
//
// A nil change value deletes the named source; a non-nil value replaces the
// whole source. The changes map and every string it points at are copied.
// base must equal the current snapshot's Version; otherwise ErrStale is
// returned. A change that leaves every source byte in place (same-content
// replacement or deletion of an absent module) is an empty update: the same
// snapshot is returned and no module code is re-executed.
//
// A candidate is published only if the whole graph parses, resolves and
// initializes. On failure the published snapshot is untouched and nothing
// initialized while building the candidate is retained for later builds.
func (m *Manager) Reload(base uint64, changes map[string]*string) (*Snapshot, error) {
	// Take the build lock for the whole construction. Current does not need
	// this lock, so in-flight reads and requests keep being served while a
	// reload (and any blocking Print callback) is in progress.
	m.mu.Lock()
	defer m.mu.Unlock()

	cur := m.current.Load()
	if cur.Version() != base {
		return nil, ErrStale
	}

	// Copy the change set and fold it into a working copy of the source table,
	// remembering whether it actually alters any source byte.
	next := make(map[string]string, len(m.sources)+len(changes))
	for name, src := range m.sources {
		next[name] = src
	}
	effective := false
	for name, change := range changes {
		clean, err := cleanName(name)
		if err != nil {
			return nil, fmt.Errorf("modulegraph: invalid change key: %v", err)
		}
		if change == nil {
			if _, exists := next[clean]; exists {
				delete(next, clean)
				effective = true
			}
			continue
		}
		src := *change // copy the pointed-to string value
		if old, exists := next[clean]; !exists || old != src {
			next[clean] = src
			effective = true
		}
	}

	if !effective {
		// Empty update: hand back the very same snapshot, run nothing.
		return cur, nil
	}

	mods, err := m.build(next, m.prev)
	if err != nil {
		return nil, err
	}

	// Re-check at publication time. The build lock makes this unconditional in
	// practice, but the version contract is explicit.
	if m.current.Load().Version() != base {
		return nil, ErrStale
	}

	snap := &Snapshot{version: base + 1, modules: mods}
	m.prev = mods
	m.sources = next
	m.current.Store(snap)
	return snap, nil
}

// builder runs one candidate construction. It parses the whole reachable
// graph first (so parse/resolve failures happen before any top-level code
// runs), then initializes modules in dependency order.
type builder struct {
	mgr     *Manager
	sources map[string]string
	prev    map[string]*module

	mods   map[string]*module // every module parsed in this candidate
	active map[string]bool    // modules on the current DFS stack
	stack  []string           // import path under construction
	order  []string           // postorder: dependencies before dependents
}

func (m *Manager) build(sources map[string]string, prev map[string]*module) (map[string]*module, error) {
	b := &builder{
		mgr:     m,
		sources: sources,
		prev:    prev,
		mods:    make(map[string]*module),
		active:  make(map[string]bool),
	}

	// Phase 1: parse every module reachable from the roots and validate the
	// import graph (missing modules, escaping loads and cycles).
	for _, root := range m.roots {
		if err := b.parse(root); err != nil {
			return nil, err
		}
	}

	// Phase 2: initialize in postorder, reusing frozen export identities
	// whenever the source and every dependency stayed identical.
	reused := make(map[string]bool, len(b.order))
	for _, name := range b.order {
		mod := b.mods[name]

		canReuse := false
		if old, ok := b.prev[name]; ok && old != nil && old.src == mod.src {
			canReuse = true
			for _, dep := range mod.deps {
				if !reused[dep] {
					canReuse = false
					break
				}
			}
		}

		if canReuse {
			// Adopt the old frozen globals: same value identity, no print and
			// no re-execution.
			mod.globals = b.prev[name].globals
			reused[name] = true
			continue
		}

		if err := b.init(mod); err != nil {
			return nil, err
		}
		reused[name] = false
	}

	return b.mods, nil
}

// parse parses name and recursively validates its imports. Results are
// memoized in b.mods, so a shared module (a diamond) is parsed once.
func (b *builder) parse(name string) error {
	if _, ok := b.mods[name]; ok {
		return nil
	}
	if b.active[name] {
		return fmt.Errorf("modulegraph: import cycle: %s", strings.Join(b.importPath(name), " -> "))
	}

	src, ok := b.sources[name]
	if !ok {
		return fmt.Errorf("modulegraph: missing module %q (import path: %s)",
			name, strings.Join(b.importPath(name), " -> "))
	}

	_, prog, err := starlark.SourceProgram(name, src, func(string) bool { return false })
	if err != nil {
		return err
	}
	mod := &module{name: name, src: src, prog: prog}

	b.active[name] = true
	b.stack = append(b.stack, name)

	for i := 0; i < prog.NumLoads(); i++ {
		raw, _ := prog.Load(i)
		dep, err := resolveName(name, raw)
		if err != nil {
			b.pop()
			return err
		}
		mod.deps = append(mod.deps, dep)
		if err := b.parse(dep); err != nil {
			b.pop()
			return err
		}
	}

	b.pop()
	b.mods[name] = mod
	b.order = append(b.order, name)
	return nil
}

func (b *builder) pop() {
	delete(b.active, b.stack[len(b.stack)-1])
	b.stack = b.stack[:len(b.stack)-1]
}

// importPath returns the active import chain followed by name, without
// mutating the builder's stack.
func (b *builder) importPath(name string) []string {
	p := make([]string, 0, len(b.stack)+1)
	p = append(p, b.stack...)
	return append(p, name)
}

// init executes mod's top-level code, satisfying load statements from the
// candidate's already-initialized dependency modules.
func (b *builder) init(mod *module) error {
	thread := &starlark.Thread{
		Name: mod.name,
		Load: func(_ *starlark.Thread, raw string) (starlark.StringDict, error) {
			dep, err := resolveName(mod.name, raw)
			if err != nil {
				return nil, err
			}
			depMod, ok := b.mods[dep]
			if !ok || depMod.globals == nil {
				// Unreachable given phase-1 validation and postorder init.
				return nil, fmt.Errorf("modulegraph: internal error: dependency %q not initialized", dep)
			}
			return depMod.globals, nil
		},
	}
	if b.mgr.opts.Print != nil {
		name := mod.name
		thread.Print = func(_ *starlark.Thread, msg string) {
			b.mgr.opts.Print(name, msg)
		}
	}

	globals, err := mod.prog.Init(thread, nil)
	if err != nil {
		return err
	}
	globals.Freeze()
	mod.globals = globals
	return nil
}

// cleanName validates a source key or root: it must be a non-empty, already
// clean slash path relative to the virtual root.
func cleanName(name string) (string, error) {
	if name == "" {
		return "", errors.New("empty module name")
	}
	if path.IsAbs(name) {
		return "", fmt.Errorf("module %q must not be absolute", name)
	}
	clean := path.Clean(name)
	if clean != name {
		return "", fmt.Errorf("module %q is not a clean relative path (use %q)", name, clean)
	}
	if clean == "." || clean == ".." || strings.HasPrefix(clean, "../") {
		return "", fmt.Errorf("module %q escapes the virtual root or names the root itself", name)
	}
	return clean, nil
}

// resolveName resolves a load name relative to the importing module's
// directory. Internal "." and ".." components are allowed, but the cleaned
// result must stay inside the virtual root.
func resolveName(importer, raw string) (string, error) {
	if raw == "" {
		return "", fmt.Errorf("modulegraph: %q loads an empty module name", importer)
	}
	if path.IsAbs(raw) {
		return "", fmt.Errorf("modulegraph: %q loads absolute path %q", importer, raw)
	}
	joined := path.Clean(path.Join(path.Dir(importer), raw))
	if joined == "." || joined == ".." || strings.HasPrefix(joined, "../") {
		return "", fmt.Errorf("modulegraph: load %q from %q escapes the virtual root", raw, importer)
	}
	return joined, nil
}
