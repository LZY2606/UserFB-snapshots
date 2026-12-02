// Package audit builds immutable, offline compliance snapshots of an
// ssh_config Include graph.
//
// The package is the engine behind the offline compliance page: it lists
// the Include relationships of an audited configuration and later answers
// where every effective option value came from, all from one confirmed
// snapshot.
//
// The engine never opens files itself, never reads the default ssh
// directories, never starts ssh and never contacts a target. Every byte
// and every Include match set is supplied by the caller through a
// read-only Loader. The command-line/example caller may back the Loader
// with a read-only store; the tests use an in-memory implementation.
//
// Option resolution keeps the upstream github.com/kevinburke/ssh_config
// first-value rule and the on-disk file/line order: each confirmed leaf
// is parsed with ssh_config.DecodeBytes (after its Include lines are
// blanked so the library never performs its own filesystem expansion),
// Host pattern matching is delegated to *ssh_config.Host.Matches, and
// the Include expansion order is the order recorded in the snapshot.
package audit

import (
	"errors"
	"fmt"
)

// Loader is the read-only boundary between the audit engine and the
// caller's configuration store. Generate and Reaudit both receive one.
//
// Implementations must not mutate store state; the engine copies every
// returned byte slice and match set before binding it to a snapshot.
type Loader interface {
	// MatchSet returns the ordered canonical logical names matched by
	// one logical Include rule. rule is the raw directive token as it
	// appears on an Include line (for example "conf.d/*.conf" or a
	// caller-defined rule identifier). The returned order is both the
	// order in which the matched leaves are read and the order used when
	// option values are resolved.
	//
	// A rule that matches nothing returns an empty slice and a nil
	// error. Such a zero-match rule and its Include line are still
	// preserved in the snapshot.
	MatchSet(rule string) ([]string, error)

	// ReadFile returns the exact bytes of the single canonical logical
	// name. Each canonical name is bound to exactly one byte copy and
	// digest in a snapshot, even when several source edges (different
	// Include rules or entry points) reach the same leaf.
	ReadFile(name string) ([]byte, error)
}

// FuncLoader adapts plain functions to the Loader interface. Both
// functions must be non-nil when the corresponding method is called.
type FuncLoader struct {
	MatchSetFn func(rule string) ([]string, error)
	ReadFileFn func(name string) ([]byte, error)
}

// MatchSet implements Loader.
func (f FuncLoader) MatchSet(rule string) ([]string, error) {
	if f.MatchSetFn == nil {
		return nil, errors.New("audit: FuncLoader.MatchSetFn is nil")
	}
	return f.MatchSetFn(rule)
}

// ReadFile implements Loader.
func (f FuncLoader) ReadFile(name string) ([]byte, error) {
	if f.ReadFileFn == nil {
		return nil, errors.New("audit: FuncLoader.ReadFileFn is nil")
	}
	return f.ReadFileFn(name)
}

// Limits applied while walking an Include graph. Zero values are
// replaced by the Default* constants by normalizeOptions.
type Options struct {
	// MaxDepth is the maximum Include nesting depth. The main config is
	// depth 0; a leaf reached through one Include edge is depth 1.
	MaxDepth int

	// MaxFileReads caps the number of ReadFile calls (one per distinct
	// canonical leaf attempted). Leaves already bound through another
	// edge are not read again.
	MaxFileReads int

	// MaxRuleCalls caps the number of MatchSet calls (one per Include
	// directive token encountered).
	MaxRuleCalls int
}

// Default limits are deliberately small enough to make runaway or
// cyclic graphs stop quickly.
const (
	DefaultMaxDepth     = 10
	DefaultMaxFileReads = 128
	DefaultMaxRuleCalls = 128
)

// Option configures a build.
type Option func(*Options)

// WithMaxDepth sets the maximum Include nesting depth.
func WithMaxDepth(n int) Option {
	return func(o *Options) { o.MaxDepth = n }
}

// WithMaxFileReads caps total ReadFile calls.
func WithMaxFileReads(n int) Option {
	return func(o *Options) { o.MaxFileReads = n }
}

// WithMaxRuleCalls caps total MatchSet calls.
func WithMaxRuleCalls(n int) Option {
	return func(o *Options) { o.MaxRuleCalls = n }
}

func normalizeOptions(o Options) Options {
	if o.MaxDepth <= 0 {
		o.MaxDepth = DefaultMaxDepth
	}
	if o.MaxFileReads <= 0 {
		o.MaxFileReads = DefaultMaxFileReads
	}
	if o.MaxRuleCalls <= 0 {
		o.MaxRuleCalls = DefaultMaxRuleCalls
	}
	return o
}

func applyOptions(base Options, opts []Option) Options {
	o := base
	for _, opt := range opts {
		if opt != nil {
			opt(&o)
		}
	}
	return normalizeOptions(o)
}

// IssueKind classifies a single build problem.
type IssueKind string

const (
	// IssueReadFailed: Loader.ReadFile returned an error for a leaf.
	IssueReadFailed IssueKind = "read-failed"
	// IssueRuleFailed: Loader.MatchSet returned an error for a rule.
	IssueRuleFailed IssueKind = "rule-failed"
	// IssueCycle: the Include graph revisited a name on the active
	// DFS stack.
	IssueCycle IssueKind = "cycle"
	// IssueDepthLimit: MaxDepth would be exceeded.
	IssueDepthLimit IssueKind = "depth-limit"
	// IssueReadLimit: MaxFileReads would be exceeded.
	IssueReadLimit IssueKind = "read-limit"
	// IssueRuleLimit: MaxRuleCalls would be exceeded.
	IssueRuleLimit IssueKind = "rule-call-limit"
	// IssueParseFailed: a confirmed leaf's bytes could not be parsed by
	// the upstream ssh_config library.
	IssueParseFailed IssueKind = "parse-failed"
)

// Location pinpoints an Include rule occurrence inside a parent leaf.
type Location struct {
	// Parent is the canonical name of the file containing the line.
	Parent string
	// Line and Column are 1-based positions of the Include key.
	Line   int
	Column int
	// Rule is the raw directive token passed to MatchSet.
	Rule string
	// TokenIndex is the token's position within the Include line
	// (Include lines may carry several directive tokens).
	TokenIndex int
	// MatchIndex is the child's position within the rule's match set.
	MatchIndex int
}

func (l Location) String() string {
	if l.Parent == "" && l.Line == 0 {
		return "<root>"
	}
	s := fmt.Sprintf("%s:%d", l.Parent, l.Line)
	if l.Rule != "" {
		s += " Include " + l.Rule
	}
	return s
}

// Issue is one retained failure reason. The builder keeps collecting
// issues where possible instead of stopping at the first problem.
type Issue struct {
	Kind     IssueKind
	Message  string
	Name     string
	Location Location
	// Path is the active canonical-name chain when the problem was
	// detected; for cycles it ends with the repeated name.
	Path []string
	// Err is the underlying loader/parser error, if any.
	Err error
}

func (i Issue) Error() string {
	if i.Message != "" {
		return i.Message
	}
	return string(i.Kind)
}

// BuildError is returned by Generate/Reaudit when a candidate snapshot
// could not be completed. It carries every failure reason collected
// during the walk; callers must not publish the candidate.
type BuildError struct {
	Issues    []Issue
	FileReads int
	RuleCalls int
	MaxDepth  int
}

// Error implements error.
func (e *BuildError) Error() string {
	if e == nil {
		return "audit: snapshot build failed"
	}
	if len(e.Issues) == 0 {
		return "audit: snapshot build failed"
	}
	return fmt.Sprintf("audit: snapshot build failed with %d issue(s); first at %s: %s",
		len(e.Issues), e.Issues[0].Location, e.Issues[0].Message)
}

// Unwrap exposes the first underlying loader/parser error, if any.
func (e *BuildError) Unwrap() error {
	if e == nil || len(e.Issues) == 0 {
		return nil
	}
	return e.Issues[0].Err
}

// AsBuildError reports whether err is a *BuildError and returns it.
func AsBuildError(err error) (*BuildError, bool) {
	var be *BuildError
	if errors.As(err, &be) {
		return be, true
	}
	return nil, false
}
