package audit

import (
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"strings"

	sshcfg "github.com/kevinburke/ssh_config"
)

// Leaf is one canonical logical config name bound to exactly one byte
// copy and one digest inside a Snapshot. Several Edges may point at the
// same Leaf; the byte binding is never duplicated.
type Leaf struct {
	// Name is the canonical logical name used with Loader.ReadFile.
	Name string
	// Bytes are the exact confirmed bytes read for this name. They are
	// a private copy owned by the snapshot; do not mutate.
	Bytes []byte
	// SHA256 is hex-encoded sha256(Bytes).
	SHA256 string
	// Size is len(Bytes).
	Size int
	// ReadSeq is the 0-based order in which the ReadFile call that
	// bound this leaf was issued (the main config is 0).
	ReadSeq int
	// Depth is the Include nesting depth at which the leaf was bound
	// (main = 0).
	Depth int

	// config is the upstream library parse of the Include-blanked
	// bytes. It is produced while building the snapshot so resolution
	// never reopens anything.
	config *sshcfg.Config
}

// Edge is one source relationship: a single Include directive token in
// a parent leaf whose ordered match set contained a child canonical
// name. Every entry point is retained as its own Edge, even when two
// rules (or two parents) reach the same Leaf.
type Edge struct {
	ID         int
	Parent     string
	Line       int
	Column     int
	Rule       string
	TokenIndex int
	LineIndex  int
	MatchIndex int
	Child      string
	// ChildSeq is the ReadSeq of the bound child leaf, or -1 when the
	// child could not be read and the build failed.
	ChildSeq int
}

// RuleRecord preserves one logical Include rule encountered inside the
// audited scope, including rules whose ordered match set was empty.
// The Include line itself remains available as Parent+Line and in the
// parent leaf's confirmed Bytes.
type RuleRecord struct {
	ID         int
	Parent     string
	Line       int
	Column     int
	Rule       string
	TokenIndex int
	LineIndex  int
	CallSeq    int
	// Matches is the ordered canonical name set returned by the loader.
	Matches []string
	// Empty reports len(Matches)==0.
	Empty bool
}

// Snapshot is the confirmed, immutable audit object. Every option value
// and every page relationship is derived from it; building a report
// never calls the Loader again.
type Snapshot struct {
	// MainName is the canonical name of the entry configuration.
	MainName string

	Leaves    map[string]*Leaf
	LeafOrder []string // canonical names in ReadSeq order
	Edges     []*Edge  // discovery (DFS preorder) order
	Rules     []*RuleRecord

	FileReads int // ReadFile calls issued (including failed attempts)
	RuleCalls int // MatchSet calls issued

	options Options

	// includeByLine indexes edges by parent name then 1-based line.
	includeByLine map[string]map[int][]*Edge
}

// Leaf returns the bound leaf for name and whether it exists.
func (s *Snapshot) Leaf(name string) (*Leaf, bool) {
	if s == nil {
		return nil, false
	}
	l, ok := s.Leaves[name]
	return l, ok
}

// EdgesTo returns all edges whose Child is name, in discovery order.
// Multiple edges for one leaf are the distinct source entries.
func (s *Snapshot) EdgesTo(name string) []*Edge {
	if s == nil {
		return nil
	}
	var out []*Edge
	for _, e := range s.Edges {
		if e.Child == name {
			out = append(out, e)
		}
	}
	return out
}

// RulesFor returns the rule records declared in parent, in encounter
// order.
func (s *Snapshot) RulesFor(parent string) []*RuleRecord {
	if s == nil {
		return nil
	}
	var out []*RuleRecord
	for _, r := range s.Rules {
		if r.Parent == parent {
			out = append(out, r)
		}
	}
	return out
}

// ZeroMatchRules returns all preserved rules whose match set was empty.
func (s *Snapshot) ZeroMatchRules() []*RuleRecord {
	if s == nil {
		return nil
	}
	var out []*RuleRecord
	for _, r := range s.Rules {
		if r.Empty {
			out = append(out, r)
		}
	}
	return out
}

// IncludeEdgesAt returns the edges for the Include line at line in
// parent, ordered by token index then match index (the effective
// expansion order used by resolution).
func (s *Snapshot) IncludeEdgesAt(parent string, line int) []*Edge {
	if s == nil || s.includeByLine == nil {
		return nil
	}
	return s.includeByLine[parent][line]
}

// Generate builds the first confirmed snapshot for mainName using l as
// the sole read-only loading authority. It is the generation entry
// point. On any read/rule/cycle/limit/parse problem it returns nil and
// a *BuildError carrying all collected reasons; no half snapshot is
// returned.
func Generate(mainName string, l Loader, opts ...Option) (*Snapshot, error) {
	return buildSnapshot(mainName, l, applyOptions(Options{}, opts))
}

func buildSnapshot(mainName string, l Loader, o Options) (*Snapshot, error) {
	if l == nil {
		return nil, errors.New("audit: nil Loader must be supplied")
	}
	if strings.TrimSpace(mainName) == "" {
		return nil, errors.New("audit: empty main config canonical name")
	}
	o = normalizeOptions(o)

	b := &builder{
		loader: l,
		opt:    o,
		snap: &Snapshot{
			MainName:      mainName,
			Leaves:        make(map[string]*Leaf),
			includeByLine: make(map[string]map[int][]*Edge),
			options:       o,
		},
	}
	b.readLeaf(mainName, 0, Location{})
	if len(b.issues) > 0 {
		return nil, &BuildError{
			Issues:    b.issues,
			FileReads: b.snap.FileReads,
			RuleCalls: b.snap.RuleCalls,
			MaxDepth:  o.MaxDepth,
		}
	}
	b.indexEdges()
	return b.snap, nil
}

type builder struct {
	loader Loader
	opt    Options
	snap   *Snapshot

	issues  []Issue
	edgeID  int
	ruleID  int
	lineSeq map[string]int // number of Include lines already seen per parent
	active  []string       // canonical names on the current DFS stack
}

// readLeaf binds name (or returns the already-bound leaf) and expands
// its Include rules. depth is the nesting depth of name (main = 0).
// via locates the edge that reached name; it is used in problem reports.
func (b *builder) readLeaf(name string, depth int, via Location) *Leaf {
	if depth > b.opt.MaxDepth {
		b.addIssue(Issue{
			Kind:     IssueDepthLimit,
			Message:  fmt.Sprintf("audit: depth limit %d exceeded reaching %s via %s", b.opt.MaxDepth, name, via),
			Name:     name,
			Location: via,
			Path:     appendPath(b.active, name),
		})
		return nil
	}
	if b.snap.FileReads >= b.opt.MaxFileReads {
		b.addIssue(Issue{
			Kind:     IssueReadLimit,
			Message:  fmt.Sprintf("audit: total file read limit %d reached before reading %s via %s", b.opt.MaxFileReads, name, via),
			Name:     name,
			Location: via,
			Path:     appendPath(b.active, name),
		})
		return nil
	}
	if idx := indexOf(b.active, name); idx >= 0 {
		cycle := append(append([]string{}, b.active[idx:]...), name)
		b.addIssue(Issue{
			Kind:     IssueCycle,
			Message:  fmt.Sprintf("audit: Include cycle at %s: %s", via, strings.Join(cycle, " -> ")),
			Name:     name,
			Location: via,
			Path:     cycle,
		})
		return nil
	}
	if leaf, ok := b.snap.Leaves[name]; ok {
		// Diamond: the leaf is already bound through another entry;
		// the new Edge recorded by the caller keeps the source link.
		return leaf
	}

	data, err := b.loader.ReadFile(name)
	b.snap.FileReads++
	if err != nil {
		b.addIssue(Issue{
			Kind:     IssueReadFailed,
			Message:  fmt.Sprintf("audit: ReadFile(%q) failed via %s: %v", name, via, err),
			Name:     name,
			Location: via,
			Path:     appendPath(b.active, name),
			Err:      err,
		})
		return nil
	}
	// Own the bytes so later caller mutation cannot rewrite the
	// confirmed object.
	data = append([]byte(nil), data...)
	sum := sha256.Sum256(data)
	leaf := &Leaf{
		Name:    name,
		Bytes:   data,
		SHA256:  hex.EncodeToString(sum[:]),
		Size:    len(data),
		ReadSeq: len(b.snap.LeafOrder),
		Depth:   depth,
	}

	incs := extractIncludeLines(data)
	lineSet := make(map[int]bool, len(incs))
	for _, il := range incs {
		lineSet[il.line] = true
	}
	// Parse the confirmed bytes with the upstream library on a copy
	// where Include lines are blanked. This keeps the library's
	// Host/KV parsing and first-value machinery available while ensuring
	// it never expands Includes against the real filesystem.
	cfg, perr := sshcfg.DecodeBytes(blankLines(data, lineSet))
	leaf.config = cfg
	if perr != nil {
		b.addIssue(Issue{
			Kind:     IssueParseFailed,
			Message:  fmt.Sprintf("audit: parse failed for %s: %v", name, perr),
			Name:     name,
			Location: Location{Parent: name},
			Path:     appendPath(b.active, name),
			Err:      perr,
		})
	}

	b.snap.Leaves[name] = leaf
	b.snap.LeafOrder = append(b.snap.LeafOrder, name)
	b.active = append(b.active, name)
	defer func() { b.active = b.active[:len(b.active)-1] }()

	if b.lineSeq == nil {
		b.lineSeq = make(map[string]int)
	}
	for _, il := range incs {
		lineIndex := b.lineSeq[name]
		b.lineSeq[name] = lineIndex + 1
		for ti, rule := range il.tokens {
			loc := Location{
				Parent:     name,
				Line:       il.line,
				Column:     il.col,
				Rule:       rule,
				TokenIndex: ti,
			}
			if b.snap.RuleCalls >= b.opt.MaxRuleCalls {
				b.addIssue(Issue{
					Kind:     IssueRuleLimit,
					Message:  fmt.Sprintf("audit: MatchSet call limit %d reached for rule %q at %s", b.opt.MaxRuleCalls, rule, loc),
					Location: loc,
					Path:     appendPath(b.active),
				})
				continue
			}
			matches, merr := b.loader.MatchSet(rule)
			b.snap.RuleCalls++
			if merr != nil {
				b.addIssue(Issue{
					Kind:     IssueRuleFailed,
					Message:  fmt.Sprintf("audit: MatchSet(%q) failed at %s: %v", rule, loc, merr),
					Location: loc,
					Path:     appendPath(b.active),
					Err:      merr,
				})
				continue
			}
			matches = append([]string(nil), matches...)
			rec := &RuleRecord{
				ID:         b.ruleID,
				Parent:     name,
				Line:       il.line,
				Column:     il.col,
				Rule:       rule,
				TokenIndex: ti,
				LineIndex:  lineIndex,
				CallSeq:    b.snap.RuleCalls,
				Matches:    matches,
				Empty:      len(matches) == 0,
			}
			b.ruleID++
			b.snap.Rules = append(b.snap.Rules, rec)

			for mi, child := range matches {
				edge := &Edge{
					ID:         b.edgeID,
					Parent:     name,
					Line:       il.line,
					Column:     il.col,
					Rule:       rule,
					TokenIndex: ti,
					LineIndex:  lineIndex,
					MatchIndex: mi,
					Child:      child,
					ChildSeq:   -1,
				}
				b.edgeID++
				b.snap.Edges = append(b.snap.Edges, edge)
				childLoc := loc
				childLoc.MatchIndex = mi
				childLeaf := b.readLeaf(child, depth+1, childLoc)
				if childLeaf != nil {
					edge.ChildSeq = childLeaf.ReadSeq
				}
			}
		}
	}
	return leaf
}

func (b *builder) addIssue(i Issue) {
	b.issues = append(b.issues, i)
}

func (b *builder) indexEdges() {
	for _, e := range b.snap.Edges {
		byLine := b.snap.includeByLine[e.Parent]
		if byLine == nil {
			byLine = make(map[int][]*Edge)
			b.snap.includeByLine[e.Parent] = byLine
		}
		byLine[e.Line] = append(byLine[e.Line], e)
	}
	// Sort each line's edges into effective expansion order.
	for _, byLine := range b.snap.includeByLine {
		for line, edges := range byLine {
			sortEdges(edges)
			byLine[line] = edges
		}
	}
}

func sortEdges(edges []*Edge) {
	// Insertion sort is fine: groups are tiny and we avoid importing
	// sort just for this.
	for i := 1; i < len(edges); i++ {
		for j := i; j > 0 && edgeLess(edges[j], edges[j-1]); j-- {
			edges[j], edges[j-1] = edges[j-1], edges[j]
		}
	}
}

func edgeLess(a, b *Edge) bool {
	if a.TokenIndex != b.TokenIndex {
		return a.TokenIndex < b.TokenIndex
	}
	return a.MatchIndex < b.MatchIndex
}

func indexOf(xs []string, want string) int {
	for i, x := range xs {
		if x == want {
			return i
		}
	}
	return -1
}

func appendPath(active []string, extra ...string) []string {
	out := make([]string, 0, len(active)+len(extra))
	out = append(out, active...)
	out = append(out, extra...)
	return out
}

// includeLine is one Include directive found in raw bytes.
type includeLine struct {
	line   int
	col    int // 1-based column of the Include key
	tokens []string
}

// extractIncludeLines performs a line-oriented scan for Include
// directives. It mirrors the upstream lexer's line/key rules closely
// enough for graph extraction (leading spaces/tabs, optional '=' and a
// trailing '#' comment) while never invoking the library's filesystem
// backed Include expansion.
func extractIncludeLines(data []byte) []includeLine {
	var out []includeLine
	lineNo := 0
	off := 0
	for off < len(data) {
		lineNo++
		nl := indexByte(data[off:], '\n')
		var line []byte
		if nl >= 0 {
			line = data[off : off+nl]
			off += nl + 1
		} else {
			line = data[off:]
			off = len(data)
		}
		if len(line) > 0 && line[len(line)-1] == '\r' {
			line = line[:len(line)-1]
		}

		i := 0
		for i < len(line) && (line[i] == ' ' || line[i] == '\t') {
			i++
		}
		keyCol := i + 1
		keyStart := i
		for i < len(line) {
			ch := line[i]
			if ch == ' ' || ch == '\t' || ch == '=' || ch == '#' {
				break
			}
			i++
		}
		key := string(line[keyStart:i])
		if !strings.EqualFold(key, "Include") {
			continue
		}
		rest := line[i:]
		// Skip whitespace, then an optional '=' and surrounding space.
		rest = skipSpaces(rest)
		if len(rest) > 0 && rest[0] == '=' {
			rest = skipSpaces(rest[1:])
		}
		// The upstream lexer treats the first '#' inside the value as
		// the start of a trailing comment.
		if h := indexByte(rest, '#'); h >= 0 {
			rest = rest[:h]
		}
		tokens := strings.Fields(string(rest))
		out = append(out, includeLine{line: lineNo, col: keyCol, tokens: tokens})
	}
	return out
}

func skipSpaces(b []byte) []byte {
	for len(b) > 0 && (b[0] == ' ' || b[0] == '\t') {
		b = b[1:]
	}
	return b
}

func indexByte(b []byte, c byte) int {
	for i, x := range b {
		if x == c {
			return i
		}
	}
	return -1
}

// blankLines returns a copy of data in which the content of every line
// whose 1-based number is in blank is removed. Newline count and line
// numbers are preserved, so later KV Pos() values stay aligned.
func blankLines(data []byte, blank map[int]bool) []byte {
	out := make([]byte, 0, len(data))
	lineNo := 1
	off := 0
	for off < len(data) {
		nl := indexByte(data[off:], '\n')
		if nl < 0 {
			if !blank[lineNo] {
				out = append(out, data[off:]...)
			}
			break
		}
		seg := data[off : off+nl]
		if !blank[lineNo] {
			out = append(out, seg...)
		}
		out = append(out, '\n')
		off += nl + 1
		lineNo++
	}
	return out
}
