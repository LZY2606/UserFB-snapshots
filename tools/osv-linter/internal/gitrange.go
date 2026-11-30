package internal

import (
	"encoding/json"
	"fmt"
	"regexp"
)

// Assessment statuses returned by GitRangeEvaluator.Assess.
const (
	// StatusAffected means at least one applicable GIT range still covers the
	// queried commit with a definite conclusion.
	StatusAffected = "affected"
	// StatusUnaffected means every applicable GIT range places the queried
	// commit outside of its affected coverage with a definite conclusion.
	StatusUnaffected = "unaffected"
	// StatusUnknown means no definite conclusion could be reached, for example
	// because a shallow boundary hides part of the ancestry, the advisory has
	// no GIT range for the queried repository, or the advisory uses events the
	// evaluator does not support.
	StatusUnknown = "unknown"
)

// Per-range outcomes recorded in GitRangeEvidence.Outcome.
const (
	// OutcomeAffected: the range confirms the commit is still vulnerable.
	OutcomeAffected = "affected"
	// OutcomeUnaffected: the range confirms the commit is outside its coverage.
	OutcomeUnaffected = "unaffected"
	// OutcomeUnknown: the range cannot decide, usually because a shallow
	// boundary hides relevant ancestry.
	OutcomeUnknown = "unknown"
	// OutcomeUnsupported: the range contains an event kind the evaluator does
	// not implement, so the range cannot be assessed.
	OutcomeUnsupported = "unsupported"
)

// Per-commit ancestry states used while evaluating a single query.
const (
	reachYes     = "yes"     // an ancestor-or-self path to the target exists
	reachNo      = "no"      // every path ends at a known root without the target
	reachShallow = "shallow" // inconclusive paths are blocked by shallow boundaries
)

var commitIDPattern = regexp.MustCompile(`^[0-9a-f]{40}$`)

func validCommitID(id string) bool {
	return commitIDPattern.MatchString(id)
}

// GitRangeEvidence explains how one GIT range of the advisory contributed to
// the assessment of one queried commit.
type GitRangeEvidence struct {
	// AffectedIndex is the index of the entry in the advisory's top-level
	// "affected" array that contains the range.
	AffectedIndex int
	// RangeIndex is the index of the range inside that entry's "ranges" array.
	RangeIndex int
	// Outcome is the range-level conclusion: OutcomeAffected,
	// OutcomeUnaffected, OutcomeUnknown or OutcomeUnsupported.
	Outcome string
	// DecidingEvent identifies the event that settles the conclusion, using
	// the form "<kind>:<value>" where kind is introduced, fixed or limit (for
	// example "introduced:0000...", "fixed:abcd..." or "limit:*"). It is empty
	// when no single event decides: shallow ancestry, an unsupported range, or
	// coverage excluded only by the combined set of limit events.
	DecidingEvent string
}

// GitRangeAssessment is the result for one requested commit.
type GitRangeAssessment struct {
	// Commit is the queried commit identifier, echoed back in request order.
	Commit string
	// Status is the overall conclusion: StatusAffected, StatusUnaffected or
	// StatusUnknown.
	Status string
	// Ranges holds one evidence entry per GIT range in the advisory whose
	// "repo" matches the queried repository, ordered by affected/range index.
	Ranges []GitRangeEvidence
}

// GitRangeEvaluator answers OSV GIT range applicability questions against a
// fixed, in-memory commit graph. It never invokes Git or the network and the
// graph is immutable after construction, so one evaluator can be reused across
// concurrent Assess calls.
type GitRangeEvaluator struct {
	// parents maps each known commit to its parent commits. A commit with an
	// empty (or nil) parent list is a known root. A parent identifier that is
	// absent from the map is a shallow boundary: referenced but not provided.
	parents map[string][]string
}

// NewGitRangeEvaluator validates the parent table and builds an evaluator.
//
// The map keys are full 40-character lowercase hexadecimal commit identifiers;
// each value lists the parent commits, edges running from child to parent. A
// node listed as a parent but missing from the map represents a shallow
// boundary rather than an error. Construction rejects bad identifiers,
// duplicated parent edges, and any cycle reachable through known nodes.
func NewGitRangeEvaluator(parents map[string][]string) (*GitRangeEvaluator, error) {
	adjacency := make(map[string][]string, len(parents))
	for child, ps := range parents {
		if !validCommitID(child) {
			return nil, fmt.Errorf("invalid commit identifier %q", child)
		}
		deduped := make([]string, 0, len(ps))
		edgeSeen := make(map[string]bool, len(ps))
		for _, parent := range ps {
			if !validCommitID(parent) {
				return nil, fmt.Errorf("invalid parent identifier %q on commit %q", parent, child)
			}
			if edgeSeen[parent] {
				return nil, fmt.Errorf("duplicate edge %q -> %q", child, parent)
			}
			edgeSeen[parent] = true
			deduped = append(deduped, parent)
		}
		adjacency[child] = deduped
	}

	// A node missing from the map is a shallow boundary, never an error.
	// Reject cycles among known nodes with a three-color walk.
	const (
		white = 0
		gray  = 1
		black = 2
	)
	color := make(map[string]int, len(adjacency))
	var visit func(node string) error
	visit = func(node string) error {
		switch color[node] {
		case gray:
			return fmt.Errorf("cycle detected at commit %q", node)
		case black:
			return nil
		}
		color[node] = gray
		for _, parent := range adjacency[node] {
			if _, known := adjacency[parent]; !known {
				continue // shallow boundary, cannot participate in a cycle
			}
			if err := visit(parent); err != nil {
				return err
			}
		}
		color[node] = black
		return nil
	}
	for node := range adjacency {
		if color[node] == white {
			if err := visit(node); err != nil {
				return nil, err
			}
		}
	}

	return &GitRangeEvaluator{parents: adjacency}, nil
}

// osvAdvisory is the subset of the OSV document the evaluator consumes.
type osvAdvisory struct {
	Affected []struct {
		Ranges []struct {
			Type   string              `json:"type"`
			Repo   string              `json:"repo"`
			Events []map[string]string `json:"events"`
		} `json:"ranges"`
	} `json:"affected"`
}

type gitEventKind int

const (
	evIntroduced gitEventKind = iota
	evFixed
	evLimit
	evLastAffected
	evUnknown
)

type gitEvent struct {
	kind  gitEventKind
	value string
}

type gitRange struct {
	affectedIndex int
	rangeIndex    int
	repo          string
	events        []gitEvent
}

// Assess parses the OSV JSON in advisory and, for each requested commit,
// determines whether the advisory applies to it in the given repository.
//
// Only GIT ranges whose "repo" equals repo are evaluated. Each such range may
// contain one "introduced" event (the value "0" means the beginning of
// history) plus any number of "fixed" and "limit" events ("limit": "*" means
// no upper bound). Ranges containing other event kinds (for example
// "last_affected") are reported as unsupported evidence and never decide the
// result. A structurally invalid advisory yields an error with no partial
// results.
//
// Results are returned in the exact order of commits; repeated requests yield
// independent result values. Status is StatusAffected when at least one
// applicable range confirms the commit is still vulnerable, StatusUnaffected
// only when every applicable range confirms the commit is outside coverage,
// and StatusUnknown otherwise (including when no GIT range matches the repo).
func (e *GitRangeEvaluator) Assess(advisory []byte, repo string, commits []string) ([]GitRangeAssessment, error) {
	var doc osvAdvisory
	if err := json.Unmarshal(advisory, &doc); err != nil {
		return nil, fmt.Errorf("advisory is not valid JSON: %w", err)
	}

	ranges, err := collectGitRanges(&doc)
	if err != nil {
		return nil, err
	}
	for _, r := range ranges {
		if err := validateGitRange(r); err != nil {
			return nil, err
		}
	}

	results := make([]GitRangeAssessment, len(commits))
	for i, commit := range commits {
		if !validCommitID(commit) {
			return nil, fmt.Errorf("invalid queried commit identifier %q", commit)
		}
		if _, known := e.parents[commit]; !known {
			return nil, fmt.Errorf("queried commit %q is not present in the graph", commit)
		}
		results[i] = e.assessCommit(repo, commit, ranges)
	}
	return results, nil
}

func collectGitRanges(doc *osvAdvisory) ([]gitRange, error) {
	var ranges []gitRange
	for ai, affected := range doc.Affected {
		for ri, r := range affected.Ranges {
			if r.Type != "GIT" {
				continue
			}
			if r.Repo == "" {
				return nil, fmt.Errorf("affected[%d].ranges[%d]: GIT range is missing its repo", ai, ri)
			}
			gr := gitRange{affectedIndex: ai, rangeIndex: ri, repo: r.Repo}
			for ei, event := range r.Events {
				loc := fmt.Sprintf("affected[%d].ranges[%d].events[%d]", ai, ri, ei)
				if len(event) == 0 {
					return nil, fmt.Errorf("%s: event object has no fields", loc)
				}
				if len(event) > 1 {
					return nil, fmt.Errorf("%s: event object combines multiple events", loc)
				}
				for kind, value := range event {
					switch kind {
					case "introduced":
						gr.events = append(gr.events, gitEvent{kind: evIntroduced, value: value})
					case "fixed":
						gr.events = append(gr.events, gitEvent{kind: evFixed, value: value})
					case "limit":
						gr.events = append(gr.events, gitEvent{kind: evLimit, value: value})
					case "last_affected":
						gr.events = append(gr.events, gitEvent{kind: evLastAffected, value: value})
					default:
						// A structurally valid document may carry event kinds
						// this evaluator does not implement; report, do not fail.
						gr.events = append(gr.events, gitEvent{kind: evUnknown, value: value})
					}
				}
			}
			ranges = append(ranges, gr)
		}
	}
	return ranges, nil
}

func validateGitRange(r gitRange) error {
	loc := fmt.Sprintf("affected[%d].ranges[%d]", r.affectedIndex, r.rangeIndex)
	introduced := 0
	for _, event := range r.events {
		switch event.kind {
		case evIntroduced:
			introduced++
			if event.value != "0" && !validCommitID(event.value) {
				return fmt.Errorf("%s: introduced event %q is not \"0\" or a 40-character lowercase commit hash", loc, event.value)
			}
		case evFixed:
			if !validCommitID(event.value) {
				return fmt.Errorf("%s: fixed event %q is not a 40-character lowercase commit hash", loc, event.value)
			}
		case evLimit:
			if event.value != "*" && !validCommitID(event.value) {
				return fmt.Errorf("%s: limit event %q is not \"*\" or a 40-character lowercase commit hash", loc, event.value)
			}
		case evLastAffected:
			if !validCommitID(event.value) {
				return fmt.Errorf("%s: last_affected event %q is not a 40-character lowercase commit hash", loc, event.value)
			}
		}
	}
	if introduced != 1 {
		return fmt.Errorf("%s: GIT range must contain exactly one introduced event, found %d", loc, introduced)
	}
	return nil
}

func (e *GitRangeEvaluator) assessCommit(repo, commit string, ranges []gitRange) GitRangeAssessment {
	result := GitRangeAssessment{Commit: commit, Status: StatusUnknown}

	// Reachability memos are scoped to this queried commit so repeated or
	// concurrent queries never share mutable state. Forward searches start at
	// the query and look for an event commit; limit searches start at a limit
	// commit and look for the query, which is the opposite direction.
	forwardMemo := map[string]map[string]string{}
	limitMemo := map[string]map[string]string{}
	reachability := func(target string) string {
		memo := forwardMemo[target]
		if memo == nil {
			memo = map[string]string{}
			forwardMemo[target] = memo
		}
		return e.ancestorRelation(commit, target, memo)
	}
	withinLimit := func(limit string) string {
		memo := limitMemo[limit]
		if memo == nil {
			memo = map[string]string{}
			limitMemo[limit] = memo
		}
		return e.ancestorRelation(limit, commit, memo)
	}

	anyApplicable := false
	confirmedAffected := false
	allDefiniteOutside := true

	for _, r := range ranges {
		if r.repo != repo {
			continue
		}
		anyApplicable = true
		evidence := GitRangeEvidence{
			AffectedIndex: r.affectedIndex,
			RangeIndex:    r.rangeIndex,
			Outcome:       OutcomeUnknown,
		}

		unsupported := false
		for _, event := range r.events {
			if event.kind == evLastAffected || event.kind == evUnknown {
				unsupported = true
				break
			}
		}
		if unsupported {
			evidence.Outcome = OutcomeUnsupported
			result.Ranges = append(result.Ranges, evidence)
			allDefiniteOutside = false
			continue
		}

		outcome, deciding := e.evaluateRange(commit, r, reachability, withinLimit)
		evidence.Outcome = outcome
		evidence.DecidingEvent = deciding
		result.Ranges = append(result.Ranges, evidence)

		switch outcome {
		case OutcomeAffected:
			confirmedAffected = true
			allDefiniteOutside = false
		case OutcomeUnknown:
			allDefiniteOutside = false
		}
	}

	switch {
	case confirmedAffected:
		result.Status = StatusAffected
	case anyApplicable && allDefiniteOutside:
		result.Status = StatusUnaffected
	default:
		result.Status = StatusUnknown
	}
	return result
}

// evaluateRange applies one GIT range to a queried commit.
func (e *GitRangeEvaluator) evaluateRange(commit string, r gitRange, reachability func(target string) string, withinLimit func(limit string) string) (outcome, deciding string) {
	var introduced string
	var fixed []string
	var limits []string
	for _, event := range r.events {
		switch event.kind {
		case evIntroduced:
			introduced = event.value
		case evFixed:
			fixed = append(fixed, event.value)
		case evLimit:
			limits = append(limits, event.value)
		}
	}

	// A fixed commit equal to the query means the vulnerability is already
	// repaired there; definite evidence wins over any shallow uncertainty.
	for _, fix := range fixed {
		if fix == commit {
			return OutcomeUnaffected, "fixed:" + fix
		}
	}

	// Introduced == query counts as affected.
	if introduced != "0" && introduced == commit {
		return e.applyLimits(commit, limits, withinLimit, OutcomeAffected, "introduced:"+introduced)
	}

	// Reachability of the introduced commit. "0" is present in every history.
	introReach := reachYes
	introEvent := "introduced:0"
	if introduced != "0" {
		introReach = reachability(introduced)
		introEvent = "introduced:" + introduced
	}
	switch introReach {
	case reachNo:
		// Definitively before the vulnerable history starts. A definite
		// out-of-range fact is not overwritten by shallow uncertainty
		// encountered elsewhere.
		return OutcomeUnaffected, introEvent
	case reachShallow:
		return OutcomeUnknown, ""
	}

	// The commit descends from (or equals) the introduced commit. Check fixes.
	for _, fix := range fixed {
		switch reachability(fix) {
		case reachYes:
			return OutcomeUnaffected, "fixed:" + fix
		case reachShallow:
			return OutcomeUnknown, ""
		}
	}

	return e.applyLimits(commit, limits, withinLimit, OutcomeAffected, introEvent)
}

// applyLimits enforces range "limit" events: the queried commit must be a
// strict ancestor of at least one upper bound; "*" means no upper bound.
// withinLimit walks from a limit commit toward its ancestors and reports
// whether the query lies on that path.
func (e *GitRangeEvaluator) applyLimits(commit string, limits []string, withinLimit func(limit string) string, fallbackOutcome, fallbackEvent string) (outcome, deciding string) {
	if len(limits) == 0 {
		return fallbackOutcome, fallbackEvent
	}

	shallow := false
	for _, limit := range limits {
		if limit == "*" {
			// An unbounded limit admits every commit that reached this point.
			return fallbackOutcome, "limit:*"
		}
		if limit == commit {
			// The query is the limit commit itself, not a strict ancestor.
			continue
		}
		switch withinLimit(limit) {
		case reachYes:
			return fallbackOutcome, "limit:" + limit
		case reachShallow:
			shallow = true
		}
	}
	if shallow {
		return OutcomeUnknown, ""
	}
	// Outside every declared upper bound: confirmed out of this range's
	// coverage, but no single limit event decides it.
	return OutcomeUnaffected, ""
}

// ancestorRelation determines whether descendant is an ancestor-or-self of
// target using only the in-memory graph.
//
// It returns reachYes when an actual path exists (even if other branches end
// at shallow boundaries), reachNo only when every path has been followed down
// to a known root without finding target, and reachShallow when the negative
// answer is only blocked by one or more shallow boundaries. The memo map is
// scoped to one (queried commit, target) pair so repeated Assess calls stay
// independent.
func (e *GitRangeEvaluator) ancestorRelation(descendant, target string, memo map[string]string) string {
	if descendant == target {
		return reachYes
	}
	if state, ok := memo[descendant]; ok {
		return state
	}
	// Mark in-progress to guard against unexpected re-entry; construction
	// already rejects cycles among known nodes.
	memo[descendant] = reachShallow

	parents, known := e.parents[descendant]
	if !known {
		// A node referenced as a parent but not provided: shallow boundary.
		memo[descendant] = reachShallow
		return reachShallow
	}
	if len(parents) == 0 {
		memo[descendant] = reachNo
		return reachNo
	}

	shallow := false
	for _, parent := range parents {
		switch e.ancestorRelation(parent, target, memo) {
		case reachYes:
			memo[descendant] = reachYes
			return reachYes
		case reachShallow:
			shallow = true
		}
	}
	if shallow {
		memo[descendant] = reachShallow
		return reachShallow
	}
	memo[descendant] = reachNo
	return reachNo
}
