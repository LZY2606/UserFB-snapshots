package modulegraph

import (
	"errors"
	"fmt"
	"path"
	"strings"
	"sync"

	"go.starlark.net/starlark"
)

// ErrStale is returned by Reload when base does not match the version of
// the currently published snapshot, either at the start of the reload or
// at the moment the rebuilt graph is about to be published.
var ErrStale = errors.New("modulegraph: reload base does not match the current snapshot version")

// Options configures a Manager.
type Options struct {
	// Print receives every message produced by a top-level print statement
	// while a module is initialized. module is the virtual path of the
	// module executing the print. The callback may block: doing so never
	// prevents Manager.Current from returning the published snapshot.
	Print func(module, message string)
}

// Snapshot is an immutable, published generation of the module graph.
//
// A snapshot keeps every exported value reachable from the configured roots
// alive and frozen, even after the Manager has published newer generations.
// Functions obtained from an old snapshot keep running against that
// snapshot's module graph for as long as the snapshot is referenced.
type Snapshot struct {
	version uint64
	// mods holds the frozen global dictionaries of exactly the modules
	// reachable from the roots, keyed by virtual module path.
	mods map[string]starlark.StringDict
}

// Version returns the published generation number. The first successful
// generation is 1; empty updates do not change the version.
func (s *Snapshot) Version() uint64 { return s.version }

// Globals returns a copy of the frozen global dictionary of the named
// module, together with ok=false when the module is not part of this
// snapshot. Mutating the returned dictionary cannot pollute the snapshot;
// the values inside it remain frozen.
func (s *Snapshot) Globals(module string) (starlark.StringDict, bool) {
	g, ok := s.mods[module]
	if !ok {
		return nil, false
	}
	out := make(starlark.StringDict, len(g))
	for name, v := range g {
		out[name] = v
	}
	return out, true
}

// Manager maintains the published snapshot and the source table from which
// candidate graphs are built.
type Manager struct {
	// mu guards current and sources. It is never held while a candidate
	// graph is being built, so Current stays available while reloads run.
	mu      sync.RWMutex
	current *Snapshot
	sources map[string]string

	// reloadMu serializes candidate builds. It is separate from mu so that
	// a blocked build does not block Current, and concurrent reloads queue
	// instead of being silently merged.
	reloadMu sync.Mutex

	roots []string
	opts  Options
}

// New builds and publishes the first generation (version 1) from sources.
// The source table, roots and options are copied; the Manager never retains
// the caller's maps or slices. Every source key and root must be a clean,
// non-empty slash-separated path relative to the virtual module root.
func New(sources map[string]string, roots []string, opts Options) (*Manager, error) {
	src := make(map[string]string, len(sources))
	for name, code := range sources {
		clean, err := cleanModuleName(name)
		if err != nil {
			return nil, err
		}
		src[clean] = code
	}

	rs := make([]string, len(roots))
	for i, r := range roots {
		clean, err := cleanModuleName(r)
		if err != nil {
			return nil, err
		}
		rs[i] = clean
	}

	m := &Manager{
		sources: src,
		roots:   rs,
		opts:    opts,
	}

	snap, err := m.build(src, nil, nil)
	if err != nil {
		return nil, err
	}
	snap.version = 1
	m.current = snap
	return m, nil
}

// Current returns the most recently published snapshot. It always returns
// the same snapshot until a reload publishes a new generation, and never
// blocks on an in-progress build.
func (m *Manager) Current() *Snapshot {
	m.mu.RLock()
	snap := m.current
	m.mu.RUnlock()
	return snap
}

// Reload applies changes to the source table and publishes a rebuilt graph.
// A nil change value deletes the named source; a non-nil value replaces the
// whole source. The change map is copied and the pointed-to strings are
// dereferenced during the call.
//
// base must equal the current version, otherwise ErrStale is returned.
// Replacements identical to the current source, and deletions of names that
// do not exist, are empty updates: they return the current snapshot without
// rebuilding or bumping the version. A failed build publishes nothing and
// leaves both the source table and the current snapshot untouched.
func (m *Manager) Reload(base uint64, changes map[string]*string) (*Snapshot, error) {
	m.reloadMu.Lock()
	defer m.reloadMu.Unlock()

	m.mu.RLock()
	cur := m.current
	oldSrc := m.sources
	if cur.Version() != base {
		m.mu.RUnlock()
		return cur, ErrStale
	}
	m.mu.RUnlock()

	next := make(map[string]string, len(oldSrc)+len(changes))
	for name, code := range oldSrc {
		next[name] = code
	}
	for name, val := range changes {
		clean, err := cleanModuleName(name)
		if err != nil {
			return cur, err
		}
		if val == nil {
			delete(next, clean)
		} else {
			next[clean] = *val
		}
	}

	if mapsEqual(next, oldSrc) {
		return cur, nil
	}

	snap, err := m.build(next, oldSrc, cur)
	if err != nil {
		return cur, err
	}

	m.mu.Lock()
	if m.current.Version() != base {
		published := m.current
		m.mu.Unlock()
		return published, ErrStale
	}
	m.current = snap
	m.sources = next
	m.mu.Unlock()
	return snap, nil
}

// program records one compiled module and its resolved dependencies within
// a candidate build.
type program struct {
	prog    *starlark.Program
	deps    []string // resolved virtual paths, in source load order
	globals starlark.StringDict
}

// builder owns all state of a single candidate generation. Nothing it
// produces outlives a failed build: the Manager caches no candidate state.
type builder struct {
	mgr *Manager
	src map[string]string
	// old is the source table of the base generation, or nil for the first
	// generation. It is only read, never replaced or mutated.
	old     map[string]string
	base    *Snapshot // nil for the first generation
	progs   map[string]*program
	active  map[string]bool
	stack   []string
	invalid map[string]bool
}

// build compiles every module reachable from the roots, works out which
// modules must be re-initialized, then initializes the graph in dependency
// order. The whole candidate is discarded on the first error.
func (m *Manager) build(src, old map[string]string, base *Snapshot) (*Snapshot, error) {
	b := &builder{
		mgr:    m,
		src:    src,
		old:    old,
		base:   base,
		progs:  make(map[string]*program),
		active: make(map[string]bool),
	}

	// Phase 1: parse, resolve and compile every reachable module, following
	// the load edges. Duplicate loads are served from the cache and cycles
	// are reported with the full import path.
	for _, r := range m.roots {
		if err := b.compile(r); err != nil {
			return nil, err
		}
	}

	// Phase 2: decide which initialized exports must be recomputed.
	b.invalid = b.invalidationSet()

	// Every module that survives unchanged reuses the base snapshot's frozen
	// exports by identity. Assigning them up front means initializing an
	// invalidated module only has to recurse into its invalidated
	// dependencies, while transitive shared deps stay wired correctly.
	for name, p := range b.progs {
		if b.invalid[name] {
			continue
		}
		g, ok := b.baseExports(name)
		if !ok {
			return nil, fmt.Errorf("modulegraph: internal error: no reusable exports for %q", name)
		}
		p.globals = g
	}

	// Phase 3: initialize the invalidated modules in postorder. Unchanged
	// modules already carry their reused frozen exports, so a diamond
	// initializes its shared module exactly once and no stale print runs.
	for _, r := range m.roots {
		if err := b.initialize(r); err != nil {
			return nil, err
		}
	}

	mods := make(map[string]starlark.StringDict, len(b.progs))
	for name, p := range b.progs {
		if p.globals == nil {
			return nil, fmt.Errorf("modulegraph: internal error: module %q compiled but not initialized", name)
		}
		mods[name] = p.globals
	}

	version := uint64(1)
	if base != nil {
		version = base.Version() + 1
	}
	return &Snapshot{version: version, mods: mods}, nil
}

// compile recursively compiles name and everything it loads.
func (b *builder) compile(name string) error {
	// An in-progress module on the active stack is an import cycle; it is
	// also present in progs, so the active check must precede the cache hit.
	if b.active[name] {
		return b.cycleError(name)
	}
	if _, ok := b.progs[name]; ok {
		return nil
	}

	code, ok := b.src[name]
	if !ok {
		return fmt.Errorf("modulegraph: missing module %q (import path: %s)",
			name, strings.Join(append(append([]string{}, b.stack...), name), " -> "))
	}

	_, prog, err := starlark.SourceProgram(name, code, func(string) bool { return false })
	if err != nil {
		return fmt.Errorf("modulegraph: compile %q: %w", name, err)
	}
	p := &program{prog: prog}
	b.progs[name] = p

	b.active[name] = true
	b.stack = append(b.stack, name)
	for i := 0; i < prog.NumLoads(); i++ {
		raw, _ := prog.Load(i)
		dep, err := resolveImport(name, raw)
		if err != nil {
			return err
		}
		if err := b.compile(dep); err != nil {
			return err
		}
		p.deps = append(p.deps, dep)
	}
	b.stack = b.stack[:len(b.stack)-1]
	delete(b.active, name)
	return nil
}

func (b *builder) cycleError(name string) error {
	i := indexString(b.stack, name)
	if i < 0 {
		i = 0
	}
	cycle := append(append([]string{}, b.stack[i:]...), name)
	full := append(append([]string{}, b.stack...), name)
	return fmt.Errorf("modulegraph: import cycle detected: %s (import path: %s)",
		strings.Join(cycle, " -> "), strings.Join(full, " -> "))
}

// invalidationSet returns the modules that need a fresh Init in this
// generation: modules with changed bytes, modules newly reachable from the
// roots, and every module that reverse-depends on one of them in the new
// graph.
func (b *builder) invalidationSet() map[string]bool {
	inv := make(map[string]bool)
	rev := make(map[string][]string)
	for name, p := range b.progs {
		for _, dep := range p.deps {
			rev[dep] = append(rev[dep], name)
		}
	}

	var queue []string
	for name := range b.progs {
		_, inBase := b.baseExports(name)
		if !inBase {
			inv[name] = true
			queue = append(queue, name)
			continue
		}
		if b.baseSource(name) != b.src[name] {
			inv[name] = true
			queue = append(queue, name)
		}
	}

	for len(queue) > 0 {
		x := queue[0]
		queue = queue[1:]
		for _, dependent := range rev[x] {
			if !inv[dependent] {
				inv[dependent] = true
				queue = append(queue, dependent)
			}
		}
	}
	return inv
}

// initialize runs the module toplevel for an invalidated module and its
// invalidated dependencies, in postorder. Reused modules already carry
// their base exports, so the walk skips them.
func (b *builder) initialize(name string) error {
	p := b.progs[name]
	if p.globals != nil {
		return nil // reused module, or already initialized in this build
	}

	for _, dep := range p.deps {
		if err := b.initialize(dep); err != nil {
			return err
		}
	}

	thread := &starlark.Thread{
		Name:  name,
		Load:  b.threadLoad,
		Print: b.threadPrint,
	}
	g, err := p.prog.Init(thread, nil)
	if err != nil {
		return fmt.Errorf("modulegraph: initialize %q: %w", name, err)
	}
	g.Freeze()
	p.globals = g
	return nil
}

// threadLoad resolves the load relative to the importing thread's module and
// serves its already initialized, frozen exports. Repeated loads of the same
// module always return the same dictionary.
func (b *builder) threadLoad(thread *starlark.Thread, raw string) (starlark.StringDict, error) {
	name, err := resolveImport(thread.Name, raw)
	if err != nil {
		return nil, err
	}
	p, ok := b.progs[name]
	if !ok || p.globals == nil {
		return nil, fmt.Errorf("modulegraph: cannot load %q from %q: module not initialized",
			name, thread.Name)
	}
	return p.globals, nil
}

func (b *builder) threadPrint(thread *starlark.Thread, msg string) {
	if b.mgr.opts.Print != nil {
		b.mgr.opts.Print(thread.Name, msg)
	}
}

func (b *builder) baseExports(name string) (starlark.StringDict, bool) {
	if b.base == nil {
		return nil, false
	}
	g, ok := b.base.mods[name]
	return g, ok
}

func (b *builder) baseSource(name string) string {
	return b.old[name]
}

// resolveImport turns a load name into a clean virtual path relative to the
// importing module's directory. Internal "." and ".." segments are allowed,
// but a load that resolves outside the virtual root is rejected.
func resolveImport(importer, raw string) (string, error) {
	if raw == "" {
		return "", fmt.Errorf("modulegraph: empty load name in %q", importer)
	}
	cleaned := path.Clean(path.Join(path.Dir(importer), raw))
	if cleaned == "." || cleaned == ".." || path.IsAbs(cleaned) || strings.HasPrefix(cleaned, "../") {
		return "", fmt.Errorf("modulegraph: load %q from %q escapes the virtual module root", raw, importer)
	}
	return cleaned, nil
}

// cleanModuleName validates a source key or root: a non-empty, clean,
// relative slash path staying inside the virtual root.
func cleanModuleName(name string) (string, error) {
	if name == "" {
		return "", errors.New("modulegraph: empty module name")
	}
	cleaned := path.Clean(name)
	if cleaned == "." || cleaned == ".." || path.IsAbs(cleaned) ||
		strings.HasPrefix(cleaned, "../") || cleaned != name {
		return "", fmt.Errorf("modulegraph: invalid module name %q: must be a clean relative slash path", name)
	}
	return cleaned, nil
}

func mapsEqual(a, b map[string]string) bool {
	if len(a) != len(b) {
		return false
	}
	for k, v := range a {
		if w, ok := b[k]; !ok || w != v {
			return false
		}
	}
	return true
}

func indexString(xs []string, want string) int {
	for i, x := range xs {
		if x == want {
			return i
		}
	}
	return -1
}
