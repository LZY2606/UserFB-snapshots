package audit

import (
	"errors"
	"strings"

	sshcfg "github.com/kevinburke/ssh_config"
)

// Hop is one Include edge traversed while resolving an option.
type Hop struct {
	Parent     string
	Line       int
	Column     int
	Rule       string
	TokenIndex int
	MatchIndex int
	Child      string
}

// Source records where an effective option value came from inside the
// confirmed snapshot.
type Source struct {
	// Found is false when no matching declaration exists in the snapshot.
	Found bool
	Alias string
	Key   string
	// Value is the unquoted value as the upstream library parsed it.
	Value string
	// Leaf is the canonical name of the leaf containing the winning KV.
	Leaf string
	// Line/Column are the KV key position within that leaf's bytes.
	Line   int
	Column int
	// KeyText is the key spelling as written (matching is case-insensitive).
	KeyText string
	// ReadSeq is the leaf's bind order in the snapshot.
	ReadSeq int
	// Path is the canonical leaf chain from MainName to Leaf.
	Path []string
	// Hops is the Include edge chain taken, parallel to Path[1:].
	Hops []Hop
}

// Resolve returns the first value for key matching alias under the
// upstream ssh_config first-value rule, evaluated in the snapshot's
// recorded file/Include order, together with its source. The snapshot
// is the only data consulted; the Loader is never called.
func (s *Snapshot) Resolve(alias, key string) (Source, error) {
	if s == nil {
		return Source{}, errors.New("audit: cannot resolve from nil snapshot")
	}
	out := make([]Source, 0, 1)
	s.collect(s.MainName, alias, key, nil, nil, &out)
	if len(out) == 0 {
		return Source{Alias: alias, Key: key}, nil
	}
	src := out[0]
	src.Alias = alias
	src.Key = key
	return src, nil
}

// ResolveAll returns every matching key declaration in effective order
// (the analogue of ssh_config.Config.GetAll), each with its source. This
// is what the compliance page uses to show all origins for multi-value
// keys such as IdentityFile and to expose distinct source edges that
// converge on the same leaf.
func (s *Snapshot) ResolveAll(alias, key string) ([]Source, error) {
	if s == nil {
		return nil, errors.New("audit: cannot resolve from nil snapshot")
	}
	out := make([]Source, 0)
	s.collect(s.MainName, alias, key, nil, nil, &out)
	for i := range out {
		out[i].Alias = alias
		out[i].Key = key
	}
	return out, nil
}

// collect walks one leaf's parsed library Config in Host/node order and
// inserts Include expansions at the blanked Include-line positions.
// The ordering mirrors (*ssh_config.Config).Get: Host blocks in file
// order, only Hosts matching alias via Host.Matches, nodes in line order,
// first matching key wins for a single Get.
func (s *Snapshot) collect(name, alias, key string, path []string, hops []Hop, out *[]Source) {
	leaf := s.Leaves[name]
	if leaf == nil || leaf.config == nil {
		return
	}
	cfg := leaf.config
	lowerKey := strings.ToLower(key)
	nextPath := append(append([]string{}, path...), name)

	for _, host := range cfg.Hosts {
		if !host.Matches(alias) {
			continue
		}
		for _, node := range host.Nodes {
			switch n := node.(type) {
			case *sshcfg.KV:
				if strings.ToLower(n.Key) == lowerKey {
					src := Source{
						Found:   true,
						Value:   n.Value,
						Leaf:    name,
						Line:    n.Pos().Line,
						Column:  n.Pos().Col,
						KeyText: n.Key,
						ReadSeq: leaf.ReadSeq,
						Path:    append([]string{}, nextPath...),
						Hops:    append([]Hop{}, hops...),
					}
					*out = append(*out, src)
				}
			case *sshcfg.Empty:
				// Include lines were blanked before parsing, so each
				// recorded Include line shows up as an Empty node at
				// the same 1-based line. Expand its recorded edges in
				// effective match order at this exact position.
				for _, e := range s.IncludeEdgesAt(name, n.Pos().Line) {
					if _, ok := s.Leaves[e.Child]; !ok {
						continue
					}
					hop := Hop{
						Parent:     e.Parent,
						Line:       e.Line,
						Column:     e.Column,
						Rule:       e.Rule,
						TokenIndex: e.TokenIndex,
						MatchIndex: e.MatchIndex,
						Child:      e.Child,
					}
					nextHops := append(append([]Hop{}, hops...), hop)
					s.collect(e.Child, alias, key, nextPath, nextHops, out)
				}
			case *sshcfg.Include:
				// Unreachable for snapshot leaves: Include lines are
				// blanked before DecodeBytes. The snapshot graph is the
				// sole Include authority.
				continue
			default:
				// Unknown node types are ignored for resolution; the
				// upstream parser only produces KV/Empty/Include.
				continue
			}
		}
	}
}
