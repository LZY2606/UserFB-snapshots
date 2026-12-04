// Package lang defines the small borrowing-graph language used by the course
// tool: the material surface syntax (instruction strings + if nodes), its
// parser, the read-only boolean condition grammar, location assignment and the
// stable document fingerprint shared with the browser-side modules.
package lang

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"sort"
	"strings"
)

// FingerprintVersion prefixes the canonical text so future grammar changes do
// not silently collide with old witnesses.
const FingerprintVersion = "borrow-doc-v1"

// MaxFlags is the hard limit of read-only boolean switches.
const MaxFlags = 8

// MaxInstructions is the hard limit of leaf instructions per document.
const MaxInstructions = 150

// Doc is the material document: a flag list plus an ordered program tree.
// A program item is either an instruction string or an *If node.
type Doc struct {
	Flags   []string `json:"flags,omitempty"`
	Program []Node   `json:"program"`
}

// Node is one program item. A leaf carries Text (the raw instruction line);
// an if-node carries If and its two branch lists.
type Node struct {
	Text string `json:"-"`
	If   string `json:"if,omitempty"`
	Then []Node `json:"then,omitempty"`
	Else []Node `json:"else,omitempty"`
	IsIf bool   `json:"-"`

	// Assigned by AssignLocations; never part of the wire/material shape.
	Seq   int    `json:"-"` // 1-based ordinal among leaf instructions, DFS pre-order
	Path  string `json:"-"` // stable tree path, e.g. program[2].then[0]
	Depth int    `json:"-"`
}

// UnmarshalJSON accepts both the material shape (string instruction or
// {"if":...,"then":...,"else":...}) and the plain object form.
func (n *Node) UnmarshalJSON(data []byte) error {
	var s string
	if err := json.Unmarshal(data, &s); err == nil {
		n.Text = s
		n.IsIf = false
		return nil
	}
	var o struct {
		If   string `json:"if"`
		Then []Node `json:"then"`
		Else []Node `json:"else"`
	}
	if err := json.Unmarshal(data, &o); err != nil {
		return err
	}
	if strings.TrimSpace(o.If) == "" {
		return fmt.Errorf("if 节点缺少条件表达式")
	}
	n.If = o.If
	n.Then = o.Then
	n.Else = o.Else
	n.IsIf = true
	return nil
}

// MarshalJSON renders nodes back in the material shape (used by tests/tooling).
func (n Node) MarshalJSON() ([]byte, error) {
	if !n.IsIf {
		return json.Marshal(n.Text)
	}
	return json.Marshal(struct {
		If   string `json:"if"`
		Then []Node `json:"then"`
		Else []Node `json:"else"`
	}{If: n.If, Then: n.Then, Else: n.Else})
}

// Loc identifies one instruction occurrence in a document.
type Loc struct {
	Seq   int    `json:"seq"`
	Path  string `json:"path"`
	Text  string `json:"text"`
	Op    string `json:"op,omitempty"`
	Depth int    `json:"depth"`
}

// FieldError describes one syntactic document problem.
type FieldError struct {
	Path    string `json:"path"`
	Message string `json:"message"`
}

// DocError aggregates document-level (non-diagnostic) problems.
type DocError struct {
	Errors []FieldError `json:"errors"`
}

func (e *DocError) Error() string {
	parts := make([]string, 0, len(e.Errors))
	for _, fe := range e.Errors {
		parts = append(parts, fe.Path+": "+fe.Message)
	}
	return "文档无效: " + strings.Join(parts, "; ")
}

// IsIdent reports whether s is a language identifier.
func IsIdent(s string) bool {
	if s == "" {
		return false
	}
	for i, r := range s {
		if r == '_' || (r >= 'a' && r <= 'z') || (r >= 'A' && r <= 'Z') {
			continue
		}
		if i > 0 && r >= '0' && r <= '9' {
			continue
		}
		return false
	}
	return true
}

// CollapseWS normalizes whitespace runs to single spaces and trims.
func CollapseWS(s string) string {
	return strings.Join(strings.Fields(s), " ")
}

// Instr is a parsed instruction line.
type Instr struct {
	Op   string
	Args []string
}

var knownOps = map[string]bool{
	"own": true, "shared": true, "mut": true, "read": true,
	"write": true, "end": true, "move": true,
}

// ParseInstr parses one surface instruction line. Op keywords are accepted
// case-insensitively; names are case-sensitive.
func ParseInstr(line string) (*Instr, error) {
	toks := strings.Fields(line)
	if len(toks) == 0 {
		return nil, fmt.Errorf("空指令")
	}
	op := strings.ToLower(toks[0])
	if !knownOps[op] {
		return nil, fmt.Errorf("未知指令「%s」（支持 own/shared/mut/read/write/end/move）", toks[0])
	}
	args := toks[1:]
	switch op {
	case "own":
		if len(args) != 1 || !IsIdent(args[0]) {
			return nil, fmt.Errorf("用法: own <名称>，例如 own A")
		}
	case "read", "write", "end":
		if len(args) != 1 || !IsIdent(args[0]) {
			return nil, fmt.Errorf("用法: %s <名称>", op)
		}
	case "shared", "mut":
		if len(args) != 3 || strings.ToLower(args[1]) != "as" || !IsIdent(args[0]) || !IsIdent(args[2]) {
			return nil, fmt.Errorf("用法: %s <源> as <新名称>，例如 %s A as r", op, op)
		}
	case "move":
		if len(args) != 3 || strings.ToLower(args[1]) != "as" || !IsIdent(args[0]) || !IsIdent(args[2]) {
			return nil, fmt.Errorf("用法: move <源所有者> as <目标名称>，例如 move A as B")
		}
	}
	return &Instr{Op: op, Args: args}, nil
}

// AssignLocations walks the whole tree and assigns stable paths and leaf
// sequence numbers. Sequence counts every leaf in DFS pre-order, including
// leaves inside branches that a particular flag valuation will not visit.
func AssignLocations(d *Doc) {
	seq := 0
	var walk func(nodes []Node, prefix string, depth int)
	walk = func(nodes []Node, prefix string, depth int) {
		for i := range nodes {
			n := &nodes[i]
			n.Path = fmt.Sprintf("%s[%d]", prefix, i)
			n.Depth = depth
			if n.IsIf {
				walk(n.Then, n.Path+".then", depth+1)
				walk(n.Else, n.Path+".else", depth+1)
				continue
			}
			seq++
			n.Seq = seq
		}
	}
	walk(d.Program, "program", 0)
}

// LeafCount returns the number of leaf instructions.
func LeafCount(d *Doc) int {
	n := 0
	var walk func([]Node)
	walk = func(nodes []Node) {
		for _, nd := range nodes {
			if nd.IsIf {
				walk(nd.Then)
				walk(nd.Else)
			} else {
				n++
			}
		}
	}
	walk(d.Program)
	return n
}

// Validate checks the document shape, flag limits and every parseable line /
// condition. It returns a *DocError (possibly with multiple field errors).
func Validate(d *Doc) error {
	var errs []FieldError
	if d == nil {
		return &DocError{Errors: []FieldError{{Path: "$", Message: "缺少文档"}}}
	}
	seenFlags := map[string]bool{}
	for i, f := range d.Flags {
		if !IsIdent(f) {
			errs = append(errs, FieldError{Path: fmt.Sprintf("flags[%d]", i), Message: fmt.Sprintf("flag 名「%s」不是合法标识符", f)})
			continue
		}
		if isCondKeyword(f) {
			errs = append(errs, FieldError{Path: fmt.Sprintf("flags[%d]", i), Message: "flag 名不能是条件关键字 and/or/not/true/false"})
		}
		if seenFlags[f] {
			errs = append(errs, FieldError{Path: fmt.Sprintf("flags[%d]", i), Message: fmt.Sprintf("flag「%s」重复声明", f)})
		}
		seenFlags[f] = true
	}
	if len(d.Flags) > MaxFlags {
		errs = append(errs, FieldError{Path: "flags", Message: fmt.Sprintf("最多 %d 个只读布尔 flag，当前 %d", MaxFlags, len(d.Flags))})
	}
	if LeafCount(d) > MaxInstructions {
		errs = append(errs, FieldError{Path: "program", Message: fmt.Sprintf("最多 %d 条指令，当前 %d", MaxInstructions, LeafCount(d))})
	}
	var walk func(nodes []Node)
	walk = func(nodes []Node) {
		for _, n := range nodes {
			if n.IsIf {
				if _, err := ParseCond(n.If); err != nil {
					errs = append(errs, FieldError{Path: n.Path + " (if)", Message: err.Error()})
				}
				walk(n.Then)
				walk(n.Else)
				continue
			}
			if _, err := ParseInstr(n.Text); err != nil {
				errs = append(errs, FieldError{Path: n.Path, Message: err.Error()})
			}
		}
	}
	// Paths are not assigned yet when Validate runs first; assign a lightweight
	// path here for error reporting.
	AssignLocations(d)
	walk(d.Program)
	if len(errs) > 0 {
		return &DocError{Errors: errs}
	}
	return nil
}

// EffectiveFlags returns the sorted union of declared flags and flag
// identifiers referenced by conditions. The sorted order is the canonical
// ordering used by the minimal-witness rule.
func EffectiveFlags(d *Doc) ([]string, error) {
	set := map[string]bool{}
	for _, f := range d.Flags {
		if IsIdent(f) && !isCondKeyword(f) {
			set[f] = true
		}
	}
	var walk func(nodes []Node) error
	walk = func(nodes []Node) error {
		for _, n := range nodes {
			if n.IsIf {
				c, err := ParseCond(n.If)
				if err != nil {
					return err
				}
				for _, r := range c.Refs {
					if r != "true" && r != "false" {
						set[r] = true
					}
				}
				if err := walk(n.Then); err != nil {
					return err
				}
				if err := walk(n.Else); err != nil {
					return err
				}
			}
		}
		return nil
	}
	if err := walk(d.Program); err != nil {
		return nil, err
	}
	out := make([]string, 0, len(set))
	for f := range set {
		out = append(out, f)
	}
	sort.Strings(out)
	if len(out) > MaxFlags {
		return nil, fmt.Errorf("最多 %d 个 flag，实际引用/声明 %d", MaxFlags, len(out))
	}
	return out, nil
}

// EnumerateAssignments yields every total assignment in the canonical order:
// flags sorted by ID, each flag false before true, lexicographic.
func EnumerateAssignments(flags []string) []map[string]bool {
	out := make([]map[string]bool, 0, 1<<len(flags))
	var rec func(i int, a map[string]bool)
	rec = func(i int, a map[string]bool) {
		if i == len(flags) {
			cp := make(map[string]bool, len(a))
			for k, v := range a {
				cp[k] = v
			}
			out = append(out, cp)
			return
		}
		a[flags[i]] = false
		rec(i+1, a)
		a[flags[i]] = true
		rec(i+1, a)
	}
	rec(0, map[string]bool{})
	return out
}

// ConditionString renders a total assignment as a canonical conjunction of
// literals in sorted flag order (empty for a flag-less document).
func ConditionString(flags []string, a map[string]bool) string {
	parts := make([]string, 0, len(flags))
	for _, f := range flags {
		if a[f] {
			parts = append(parts, f)
		} else {
			parts = append(parts, "!"+f)
		}
	}
	return strings.Join(parts, " and ")
}

// CanonicalText is the exact, language-independent text that is hashed for
// witness binding. The browser module web/canonical.mjs implements the same
// format byte-for-byte.
func CanonicalText(d *Doc) string {
	var b strings.Builder
	b.WriteString(FingerprintVersion)
	b.WriteByte('\n')
	flags := append([]string(nil), d.Flags...)
	sort.Strings(flags)
	b.WriteString("FLAGS:")
	b.WriteString(strings.Join(flags, ","))
	b.WriteByte('\n')
	writeCanonicalNodes(&b, d.Program, 0)
	return b.String()
}

func writeCanonicalNodes(b *strings.Builder, nodes []Node, depth int) {
	pad := strings.Repeat("  ", depth)
	for _, n := range nodes {
		if n.IsIf {
			fmt.Fprintf(b, "%sif %s\n", pad, CollapseWS(n.If))
			b.WriteString(pad + "then\n")
			writeCanonicalNodes(b, n.Then, depth+1)
			b.WriteString(pad + "else\n")
			writeCanonicalNodes(b, n.Else, depth+1)
			continue
		}
		fmt.Fprintf(b, "%s%s\n", pad, CollapseWS(n.Text))
	}
}

// Fingerprint returns the hex sha256 of CanonicalText.
func Fingerprint(d *Doc) string {
	sum := sha256.Sum256([]byte(CanonicalText(d)))
	return hex.EncodeToString(sum[:])
}

func isCondKeyword(s string) bool {
	switch strings.ToLower(s) {
	case "and", "or", "not", "true", "false":
		return true
	}
	return false
}
