// Package modulegraph hosts versioned application module graphs.
//
// See doc.go and the Manager and Snapshot types for details.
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

// ErrStale is returned by Reload when base does not match the current
// version, either at the start of the update or at publish time
// because another update was published first.
var ErrStale = errors.New("modulegraph: stale base version")

// Options configures a Manager.
type Options struct {
	// Print receives the output of top-level print calls made while
	// initializing a module. It may be nil. The callback may block;
	// Current remains usable while it runs.
	Print func(module, message string)
}

// Manager owns the current source table and the published snapshot.
type Manager struct {
	roots []string
	opts  Options

	current atomic.Pointer[Snapshot]

	mu sync.Mutex // serializes publication only, never held during builds
}

// Snapshot is an immutable, published module graph. It needs no
// explicit release.
type Snapshot struct {
	version uint64
	sources map[string]string              // full source table of this generation
	deps    map[string][]string            // resolved imports of reachable modules
	globals map[string]starlark.StringDict // frozen globals of reachable modules
}

// New creates a Manager from sources and roots, building and
// publishing the initial graph as version 1. Roots are fixed and are
// loaded in the given order. The sources map is copied.
func New(sources map[string]string, roots []string, opts Options) (*Manager, error) {
	src, err := copySources(sources)
	if err != nil {
		return nil, err
	}
	r := make([]string, len(roots))
	for i, root := range roots {
		name, err := checkName(root)
		if err != nil {
			return nil, fmt.Errorf("modulegraph: invalid root: %v", err)
		}
		r[i] = name
	}
	m := &Manager{roots: r, opts: opts}
	snap, err := m.build(nil, src)
	if err != nil {
		return nil, err
	}
	snap.version = 1
	m.current.Store(snap)
	return m, nil
}

// Current returns the currently published snapshot. It never blocks
// on an in-progress build.
func (m *Manager) Current() *Snapshot {
	return m.current.Load()
}

// Reload applies changes to a copy of the source table of the
// generation identified by base and, if any source effectively
// changed, builds a candidate graph and publishes it atomically as
// version base+1. A nil change deletes the module; a non-nil change
// replaces its entire source. The changes map and its values are
// copied during the call.
//
// If no source effectively changes, Reload returns the current
// snapshot unchanged. If the build fails, nothing is published and a
// later retry re-executes the candidate initializations. If base is
// stale when Reload starts or another update is published first,
// Reload returns ErrStale.
func (m *Manager) Reload(base uint64, changes map[string]*string) (*Snapshot, error) {
	old := m.current.Load()
	if old.version != base {
		return nil, ErrStale
	}

	// Copy and validate the change set.
	src := make(map[string]string, len(old.sources))
	for k, v := range old.sources {
		src[k] = v
	}
	effective := false
	for name, repl := range changes {
		if _, err := checkName(name); err != nil {
			return nil, fmt.Errorf("modulegraph: invalid module name in changes: %v", err)
		}
		prev, ok := src[name]
		if repl == nil {
			if !ok {
				continue // deleting a nonexistent source: no-op
			}
			delete(src, name)
			effective = true
			continue
		}
		if ok && prev == *repl {
			continue // same content: no-op
		}
		src[name] = *repl
		effective = true
	}
	if !effective {
		return old, nil
	}

	cand, err := m.build(old, src)
	if err != nil {
		return nil, err
	}
	cand.version = base + 1

	m.mu.Lock()
	defer m.mu.Unlock()
	if m.current.Load().version != base {
		return nil, ErrStale
	}
	m.current.Store(cand)
	return cand, nil
}

// Version returns the snapshot's version. The first published
// version is 1.
func (s *Snapshot) Version() uint64 {
	return s.version
}

// Globals returns a copy of the frozen globals of a reachable
// module. The values inside are frozen; mutating the returned map
// does not affect the snapshot.
func (s *Snapshot) Globals(module string) (starlark.StringDict, bool) {
	g, ok := s.globals[module]
	if !ok {
		return nil, false
	}
	cp := make(starlark.StringDict, len(g))
	for k, v := range g {
		cp[k] = v
	}
	return cp, true
}

// checkName validates a root entry or source table key: it must be a
// cleaned, non-empty, relative slash path inside the virtual root.
func checkName(name string) (string, error) {
	if name == "" {
		return "", fmt.Errorf("empty module name")
	}
	if strings.HasPrefix(name, "/") {
		return "", fmt.Errorf("module name %q is not relative", name)
	}
	if path.Clean(name) != name {
		return "", fmt.Errorf("module name %q is not clean", name)
	}
	if name == ".." || strings.HasPrefix(name, "../") {
		return "", fmt.Errorf("module name %q escapes the virtual root", name)
	}
	return name, nil
}

// resolveLoad resolves a load name relative to the importer's
// directory. Interior "." and ".." elements are allowed, but the
// result must stay inside the virtual root.
func resolveLoad(importer, name string) (string, error) {
	if name == "" {
		return "", fmt.Errorf("empty load name in %q", importer)
	}
	if strings.HasPrefix(name, "/") {
		return "", fmt.Errorf("load name %q in %q is not relative", name, importer)
	}
	r := path.Clean(path.Join(path.Dir(importer), name))
	if r == ".." || strings.HasPrefix(r, "../") {
		return "", fmt.Errorf("load name %q in %q escapes the virtual root", name, importer)
	}
	return r, nil
}

func copySources(sources map[string]string) (map[string]string, error) {
	src := make(map[string]string, len(sources))
	for name, code := range sources {
		if _, err := checkName(name); err != nil {
			return nil, fmt.Errorf("modulegraph: invalid source name: %v", err)
		}
		src[name] = code
	}
	return src, nil
}

func chainString(chain []string) string {
	return strings.Join(chain, " -> ")
}

// build constructs a candidate snapshot from src. If old is non-nil,
// modules whose source bytes are unchanged and that are not
// reverse-reachable from changed modules in the old graph reuse the
// old frozen globals by identity. Nothing in old is mutated; a failed
// build leaves no trace for later updates.
func (m *Manager) build(old *Snapshot, src map[string]string) (*Snapshot, error) {
	// Parse and link every module reachable from the roots, in root
	// order, detecting missing modules and cycles with full import
	// paths.
	progs := map[string]*starlark.Program{}
	deps := map[string][]string{}
	order := []string{} // topological: dependencies before importers
	const (
		white = 0 // unvisited
		gray  = 1 // on the current import stack
		black = 2 // fully linked
	)
	color := map[string]int{}
	var link func(name string, chain []string) error
	link = func(name string, chain []string) error {
		switch color[name] {
		case black:
			return nil
		case gray:
			return fmt.Errorf("modulegraph: import cycle: %s", chainString(append(chain, name)))
		}
		code, ok := src[name]
		if !ok {
			return fmt.Errorf("modulegraph: missing module %q (import path: %s)",
				name, chainString(append(chain, name)))
		}
		_, prog, err := starlark.SourceProgram(name, code, func(string) bool { return false })
		if err != nil {
			return fmt.Errorf("modulegraph: %s: %v", chainString(append(chain, name)), err)
		}
		color[name] = gray
		chain = append(chain, name)
		var ds []string
		for i := 0; i < prog.NumLoads(); i++ {
			loadName, pos := prog.Load(i)
			dep, err := resolveLoad(name, loadName)
			if err != nil {
				return fmt.Errorf("modulegraph: %s: %s: %v", chainString(chain), pos, err)
			}
			if err := link(dep, chain); err != nil {
				return err
			}
			ds = append(ds, dep)
		}
		color[name] = black
		progs[name] = prog
		deps[name] = ds
		order = append(order, name)
		return nil
	}
	for _, root := range m.roots {
		if err := link(root, nil); err != nil {
			return nil, err
		}
	}

	// Compute the invalid set: modules whose source bytes changed,
	// plus everything reverse-reachable from them in the OLD graph.
	invalid := map[string]bool{}
	if old != nil {
		changed := map[string]bool{}
		for name := range old.deps {
			code, ok := src[name]
			if !ok || code != old.sources[name] {
				changed[name] = true
			}
		}
		rev := map[string][]string{}
		for importer, ds := range old.deps {
			for _, dep := range ds {
				rev[dep] = append(rev[dep], importer)
			}
		}
		var stack []string
		for name := range changed {
			if !invalid[name] {
				invalid[name] = true
				stack = append(stack, name)
			}
		}
		for len(stack) > 0 {
			n := stack[len(stack)-1]
			stack = stack[:len(stack)-1]
			for _, dependent := range rev[n] {
				if !invalid[dependent] {
					invalid[dependent] = true
					stack = append(stack, dependent)
				}
			}
		}
	}

	// Initialize modules in dependency order. Each module is
	// initialized at most once per candidate build, so a shared
	// module in a diamond runs once. Uninvalidated modules reuse the
	// old frozen globals by identity.
	globals := make(map[string]starlark.StringDict, len(order))
	for _, name := range order {
		if old != nil && !invalid[name] {
			if g, ok := old.globals[name]; ok {
				globals[name] = g
				continue
			}
		}
		prog := progs[name]
		thread := &starlark.Thread{Name: name}
		if m.opts.Print != nil {
			module := name
			thread.Print = func(_ *starlark.Thread, msg string) {
				m.opts.Print(module, msg)
			}
		}
		thread.Load = func(_ *starlark.Thread, loadName string) (starlark.StringDict, error) {
			dep, err := resolveLoad(name, loadName)
			if err != nil {
				return nil, err
			}
			g, ok := globals[dep]
			if !ok {
				return nil, fmt.Errorf("module %q not yet initialized", dep)
			}
			return g, nil
		}
		g, err := prog.Init(thread, nil)
		if err != nil {
			return nil, fmt.Errorf("modulegraph: initializing %q: %v", name, err)
		}
		g.Freeze()
		globals[name] = g
	}

	return &Snapshot{
		sources: src,
		deps:    deps,
		globals: globals,
	}, nil
}
