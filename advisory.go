package semver

import (
	"fmt"
	"sort"
	"strings"
	"time"
)

// Advisory fix planning status values reported in AdvisoryFixPlan.Status.
const (
	// AdvisoryFixPlanned means a complete, safe joint upgrade was found.
	// AdvisoryFixPlan.Selected contains one version for every module.
	AdvisoryFixPlanned = "planned"

	// AdvisoryFixAlreadySafe means the installed combination is already free
	// of the known advisories and satisfies all constraints, so no upgrade is
	// needed.
	AdvisoryFixAlreadySafe = "already-safe"

	// AdvisoryFixImpossible means no joint upgrade exists. No partial plan is
	// reported; AdvisoryFixPlan.Exclusions describes locally admissible
	// releases that dependency requirements rule out.
	AdvisoryFixImpossible = "impossible"

	// AdvisoryFixAmbiguous means the optimal version vector is known but at
	// least one module's selected version can be implemented by more than one
	// actual digest. AdvisoryFixPlan.Ambiguous names the possible digests.
	AdvisoryFixAmbiguous = "ambiguous"
)

// FixModule describes one installed module together with the offline release
// index observed for it.
type FixModule struct {
	// ID identifies the module. Release requirements name other modules by
	// this ID.
	ID string

	// Current is the installed version string. The release index must contain
	// a release with the same semantic version.
	Current string

	// Compatibility is a SemVer constraint that every selectable release must
	// satisfy.
	Compatibility string

	// IncludePrerelease admits prerelease releases as candidates for this
	// module when true. It does not change how the advisory ranges in Affected
	// interpret prereleases.
	IncludePrerelease bool

	// Affected lists advisory ranges. A release matching any range is filtered
	// out. These ranges keep the package's ordinary constraint prerelease
	// interpretation.
	Affected []string

	// Releases is the module's offline release index.
	Releases []FixRelease
}

// FixRelease is one release in a module's offline index.
type FixRelease struct {
	// Version is the release's semantic version string.
	Version string

	// Digest identifies the actual artifact. Releases with the same version
	// precedence but different digests are distinct implementations.
	Digest string

	// ReleasedAt is when the release became available. A zero value means the
	// release is considered published at every observation time.
	ReleasedAt time.Time

	// WithdrawnAt is when the release was withdrawn. A zero value means the
	// release has not been withdrawn.
	WithdrawnAt time.Time

	// Requires maps another module ID to a SemVer constraint that the selected
	// release of that module must satisfy when this release is selected.
	// References may be mutual.
	Requires map[string]string
}

// AdvisoryFixPlan is the result of PlanAdvisoryFixes.
type AdvisoryFixPlan struct {
	// Status is one of AdvisoryFixPlanned, AdvisoryFixAlreadySafe,
	// AdvisoryFixImpossible, or AdvisoryFixAmbiguous.
	Status string

	// Selected maps module IDs to selected version strings. It is populated
	// only for complete plans: AdvisoryFixPlanned, AdvisoryFixAlreadySafe, and
	// AdvisoryFixAmbiguous.
	Selected map[string]string

	// Ambiguous maps a module ID to the sorted actual digests that could
	// implement its selected version in the optimal plan. It is populated only
	// for AdvisoryFixAmbiguous.
	Ambiguous map[string][]string

	// Exclusions describes locally admissible releases that cannot be part of
	// a safe joint plan. It is populated only for AdvisoryFixImpossible.
	Exclusions []FixExclusion
}

// FixExclusion identifies a release that passes its module's own filters but
// cannot participate in any safe joint plan.
type FixExclusion struct {
	// Module is the excluded module's ID.
	Module string

	// Version is the excluded release's original version string.
	Version string

	// Digest is the excluded release's actual artifact digest.
	Digest string

	// Reasons describes the dependency requirements that rule the release out.
	Reasons []FixExclusionReason
}

// FixExclusionReason locates a dependency interaction that excludes a release.
type FixExclusionReason struct {
	// Module is the release that supplies the conflicting requirement.
	Module string

	// Version is that release's original version string.
	Version string

	// Digest is that release's actual artifact digest.
	Digest string

	// Constraint is the requirement responsible for the exclusion.
	Constraint string

	// Detail is a human-readable explanation.
	Detail string
}

// fixReleaseRecord is a validated release index entry.
type fixReleaseRecord struct {
	release  FixRelease
	version  *Version
	requires map[string]*Constraints
	canon    string
}

// fixModuleState is a validated module together with its parsed index.
type fixModuleState struct {
	def           FixModule
	current       *Version
	compatibility *Constraints
	affected      []*Constraints
	includePre    bool
	asOf          time.Time
	releases      []*fixReleaseRecord
	installed     *fixReleaseRecord
	candidates    []*fixCandidate
}

// fixCandidate is a filtered release that may be selected.
type fixCandidate struct {
	module   int
	rec      *fixReleaseRecord
	version  *Version
	original string
	digest   string
	changed  bool
	reqByID  map[int]*Constraints
}

// PlanAdvisoryFixes chooses a joint upgrade for a whole release line from an
// offline release index observed at asOf.
//
// Releases that are not yet published, withdrawn, incompatible with their
// module's Compatibility constraint, or covered by an Affected advisory range
// are filtered out. Prereleases are admitted only for modules whose
// IncludePrerelease flag is set. Selected releases never move a module below
// its installed version and must satisfy every requirement attached to the
// other selected releases.
//
// When a solution exists, the plan changes as few modules as possible and,
// among those plans, chooses the lexicographically smallest vector of SemVer
// precedences in ascending module ID order. Build metadata alone therefore
// never turns an otherwise unchanged module into an upgrade. If the installed
// combination is already safe and mutually compatible, no upgrade is planned.
//
// A unique optimal version vector may still admit more than one actual digest
// for a module; such plans are reported as AdvisoryFixAmbiguous. When no joint
// solution exists, no partial selection is returned and Exclusions explains
// locally admissible releases that dependency requirements rule out.
func PlanAdvisoryFixes(modules []FixModule, asOf time.Time) (AdvisoryFixPlan, error) {
	if len(modules) == 0 {
		return AdvisoryFixPlan{
			Status:   AdvisoryFixAlreadySafe,
			Selected: map[string]string{},
		}, nil
	}

	idIndex := make(map[string]int, len(modules))
	for i, m := range modules {
		if _, ok := idIndex[m.ID]; ok {
			return AdvisoryFixPlan{}, fmt.Errorf("duplicate module ID %q", m.ID)
		}
		idIndex[m.ID] = i
	}

	states := make([]*fixModuleState, len(modules))
	for i, m := range modules {
		state, err := buildFixModuleState(m, i, idIndex, modules, asOf)
		if err != nil {
			return AdvisoryFixPlan{}, err
		}
		states[i] = state
	}

	if installedCombinationSafe(states) {
		selected := make(map[string]string, len(states))
		for _, state := range states {
			selected[state.def.ID] = state.def.Current
		}
		return AdvisoryFixPlan{
			Status:   AdvisoryFixAlreadySafe,
			Selected: selected,
		}, nil
	}

	order := make([]int, 0, len(states))
	for i := range states {
		order = append(order, i)
	}
	sort.Slice(order, func(a, b int) bool {
		return states[order[a]].def.ID < states[order[b]].def.ID
	})

	best := searchOptimalFix(states, order)
	if best == nil {
		return AdvisoryFixPlan{
			Status:     AdvisoryFixImpossible,
			Exclusions: buildFixExclusions(states, order),
		}, nil
	}

	optimalVersion := make(map[int]*Version, len(order))
	for depth, idx := range order {
		optimalVersion[idx] = best[depth].version
	}

	// A module's selected version may be implemented by several digests in
	// different optimal assignments. Collect those viable digests so the plan
	// can report ambiguity instead of silently picking one.
	ambiguous := make(map[string][]string)
	viable := make(map[int][]string, len(order))
	for depth, idx := range order {
		state := states[idx]
		seen := make(map[string]bool)
		for _, cand := range state.candidates {
			if cand.version.Compare(optimalVersion[idx]) != 0 || seen[cand.digest] {
				continue
			}
			seen[cand.digest] = true
			if _, ok := solveFixAssignment(states, order, optimalVersion, map[int]string{idx: cand.digest}); ok {
				viable[idx] = append(viable[idx], cand.digest)
			}
		}
		if len(viable[idx]) == 0 {
			// The optimizer's own solution always keeps its digest.
			viable[idx] = []string{best[depth].digest}
		}
		sort.Strings(viable[idx])
		if len(viable[idx]) > 1 {
			ambiguous[state.def.ID] = viable[idx]
		}
	}

	// Choose one consistent assignment, preferring each module's installed
	// artifact, and fall back to the optimizer's own solution.
	preferred := make(map[int]string, len(order))
	for _, idx := range order {
		preferred[idx] = preferredFixDigest(states[idx], viable[idx])
	}
	chosen := make(map[int]*fixCandidate, len(order))
	if assignment, ok := solveFixAssignment(states, order, optimalVersion, preferred); ok {
		for _, idx := range order {
			chosen[idx] = assignment[idx]
		}
	} else {
		for depth, idx := range order {
			chosen[idx] = best[depth]
		}
	}

	selected := make(map[string]string, len(order))
	for _, idx := range order {
		state := states[idx]
		if state.installed != nil && chosen[idx].digest == state.installed.release.Digest &&
			chosen[idx].version.Compare(state.current) == 0 {
			// Keeping the installed original record is a zero-change result.
			selected[state.def.ID] = state.def.Current
		} else {
			selected[state.def.ID] = chosen[idx].original
		}
	}

	status := AdvisoryFixPlanned
	if len(ambiguous) != 0 {
		status = AdvisoryFixAmbiguous
	}
	return AdvisoryFixPlan{
		Status:    status,
		Selected:  selected,
		Ambiguous: ambiguous,
	}, nil
}

// buildFixModuleState validates and filters one module's release index.
func buildFixModuleState(def FixModule, idx int, idIndex map[string]int, modules []FixModule, asOf time.Time) (*fixModuleState, error) {
	current, err := NewVersion(def.Current)
	if err != nil {
		return nil, fmt.Errorf("module %q: invalid current version %q: %w", def.ID, def.Current, err)
	}
	compatibility, err := NewConstraint(fixConstraintText(def.Compatibility))
	if err != nil {
		return nil, fmt.Errorf("module %q: invalid compatibility constraint %q: %w", def.ID, def.Compatibility, err)
	}
	compatibility.IncludePrerelease = def.IncludePrerelease

	affected := make([]*Constraints, 0, len(def.Affected))
	for _, raw := range def.Affected {
		// An empty advisory range would otherwise match everything and is
		// rejected as invalid input rather than silently hiding releases.
		cs, err := NewConstraint(raw)
		if err != nil {
			return nil, fmt.Errorf("module %q: invalid affected range %q: %w", def.ID, raw, err)
		}
		affected = append(affected, cs)
	}

	state := &fixModuleState{
		def:           def,
		current:       current,
		compatibility: compatibility,
		affected:      affected,
		includePre:    def.IncludePrerelease,
		asOf:          asOf,
	}

	digestRequirements := make(map[string]string)
	for _, rel := range def.Releases {
		v, err := NewVersion(rel.Version)
		if err != nil {
			return nil, fmt.Errorf("module %q: invalid release version %q: %w", def.ID, rel.Version, err)
		}

		requires := make(map[string]*Constraints, len(rel.Requires))
		for depID, raw := range rel.Requires {
			target, ok := idIndex[depID]
			if !ok {
				return nil, fmt.Errorf("module %q release %q: unknown dependency module ID %q", def.ID, rel.Version, depID)
			}
			if strings.TrimSpace(raw) == "" {
				// An empty requirement still records the reference, but places
				// no constraint on the target module.
				continue
			}
			cs, err := NewConstraint(raw)
			if err != nil {
				return nil, fmt.Errorf("module %q release %q: invalid requirement %q on %q: %w", def.ID, rel.Version, raw, depID, err)
			}
			// The target module's admission policy decides whether its own
			// prereleases may satisfy a requirement. Advisory ranges are not
			// affected by that policy.
			cs.IncludePrerelease = modules[target].IncludePrerelease
			requires[depID] = cs
		}

		record := &fixReleaseRecord{
			release:  rel,
			version:  v,
			requires: requires,
			canon:    canonicalRequirements(requires),
		}

		// Releases sharing an actual artifact must also share the dependency
		// requirements that come with it.
		if previous, ok := digestRequirements[rel.Digest]; ok {
			if previous != record.canon {
				return nil, fmt.Errorf("module %q digest %q has conflicting dependency requirements", def.ID, rel.Digest)
			}
		} else {
			digestRequirements[rel.Digest] = record.canon
		}
		state.releases = append(state.releases, record)
	}

	state.installed = findInstalledFixRecord(state, def)
	if state.installed == nil {
		return nil, fmt.Errorf("module %q: current version %q is not present in the release index", def.ID, def.Current)
	}

	state.candidates = buildFixCandidates(state, idx, idIndex)
	return state, nil
}

// findInstalledFixRecord locates the release record named by the installed
// original version string. The record is part of the release index; aliases of
// the same precedence do not substitute for it.
func findInstalledFixRecord(state *fixModuleState, def FixModule) *fixReleaseRecord {
	var exact []*fixReleaseRecord
	for _, record := range state.releases {
		if record.release.Version == def.Current {
			exact = append(exact, record)
		}
	}
	if len(exact) == 0 {
		return nil
	}
	sort.Slice(exact, func(a, b int) bool {
		return exact[a].release.Digest < exact[b].release.Digest
	})
	return exact[0]
}

// buildFixCandidates applies the per-module filters and alias preference.
func buildFixCandidates(state *fixModuleState, idx int, idIndex map[string]int) []*fixCandidate {
	type group struct {
		record *fixReleaseRecord
		order  int
	}
	groups := make(map[string]*group)
	keys := make([]string, 0, len(state.releases))

	for _, record := range state.releases {
		if !fixReleaseAvailable(record.release, state.asOf) {
			continue
		}
		if record.version.Prerelease() != "" && !state.includePre {
			continue
		}
		if !state.compatibility.Check(record.version) {
			continue
		}
		if fixReleaseAffected(state, record.version) {
			continue
		}
		if record.version.Compare(state.current) < 0 {
			continue
		}

		// Original aliases share an actual artifact and dependency
		// requirements. Keep one deterministic representative: the installed
		// record first, then the smallest original version string.
		key := versionPrecedenceKey(record.version) + "\x00" + record.release.Digest
		if existing, ok := groups[key]; ok {
			existing.record = preferredAlias(existing.record, record, state.def.Current)
			continue
		}
		groups[key] = &group{record: record, order: len(keys)}
		keys = append(keys, key)
	}

	candidates := make([]*fixCandidate, 0, len(keys))
	for _, key := range keys {
		record := groups[key].record
		cand := &fixCandidate{
			module:   idx,
			rec:      record,
			version:  record.version,
			original: record.release.Version,
			digest:   record.release.Digest,
			changed:  record.version.Compare(state.current) != 0,
			reqByID:  make(map[int]*Constraints, len(record.requires)),
		}
		for depID, cs := range record.requires {
			cand.reqByID[idIndex[depID]] = cs
		}
		candidates = append(candidates, cand)
	}

	sort.Slice(candidates, func(a, b int) bool {
		ca, cb := candidates[a], candidates[b]
		if ca.changed != cb.changed {
			return !ca.changed
		}
		if cmp := ca.version.Compare(cb.version); cmp != 0 {
			return cmp < 0
		}
		if ca.original != cb.original {
			return ca.original < cb.original
		}
		return ca.digest < cb.digest
	})
	return candidates
}

// preferredAlias applies the installed-record-first, then original-string rule.
func preferredAlias(a, b *fixReleaseRecord, current string) *fixReleaseRecord {
	if a.release.Version == current {
		return a
	}
	if b.release.Version == current {
		return b
	}
	if b.release.Version < a.release.Version {
		return b
	}
	if b.release.Version == a.release.Version && b.release.Digest < a.release.Digest {
		return b
	}
	return a
}

// preferredFixDigest picks a deterministic implementation among viable
// digests, preferring the installed artifact.
func preferredFixDigest(state *fixModuleState, digests []string) string {
	if state.installed != nil && containsString(digests, state.installed.release.Digest) {
		return state.installed.release.Digest
	}
	if len(digests) == 0 {
		return ""
	}
	return digests[0]
}

// fixReleaseAvailable reports whether a release is visible in the index at asOf.
func fixReleaseAvailable(rel FixRelease, asOf time.Time) bool {
	if !rel.ReleasedAt.IsZero() && rel.ReleasedAt.After(asOf) {
		return false
	}
	if !rel.WithdrawnAt.IsZero() && !rel.WithdrawnAt.After(asOf) {
		return false
	}
	return true
}

// fixReleaseAffected reports whether any advisory range covers version.
func fixReleaseAffected(state *fixModuleState, version *Version) bool {
	for _, cs := range state.affected {
		if cs.Check(version) {
			return true
		}
	}
	return false
}

// fixConstraintText treats an absent constraint as unconstrained while leaving
// malformed text to the ordinary parser.
func fixConstraintText(raw string) string {
	if strings.TrimSpace(raw) == "" {
		return "*"
	}
	return raw
}

// versionPrecedenceKey identifies a version ignoring build metadata.
func versionPrecedenceKey(v *Version) string {
	return fmt.Sprintf("%d.%d.%d-%s", v.Major(), v.Minor(), v.Patch(), v.Prerelease())
}

// canonicalRequirements produces a stable representation of parsed
// requirements so aliases of one artifact can be compared semantically.
func canonicalRequirements(requires map[string]*Constraints) string {
	if len(requires) == 0 {
		return ""
	}
	keys := make([]string, 0, len(requires))
	for k := range requires {
		keys = append(keys, k)
	}
	sort.Strings(keys)
	var b strings.Builder
	for _, k := range keys {
		b.WriteString(k)
		b.WriteByte('=')
		b.WriteString(requires[k].String())
		b.WriteByte('\x00')
	}
	return b.String()
}

// installedCombinationSafe reports whether the installed combination needs no
// upgrade at all.
func installedCombinationSafe(states []*fixModuleState) bool {
	for _, state := range states {
		record := state.installed
		if !state.compatibility.Check(record.version) {
			return false
		}
		if fixReleaseAffected(state, record.version) {
			return false
		}
		for depID, cs := range record.requires {
			target := findFixStateByID(states, depID)
			if target == nil || target.installed == nil || !cs.Check(target.installed.version) {
				return false
			}
		}
	}
	return true
}

func findFixStateByID(states []*fixModuleState, id string) *fixModuleState {
	for _, state := range states {
		if state.def.ID == id {
			return state
		}
	}
	return nil
}

// searchOptimalFix explores the joint assignment space with branch and bound.
func searchOptimalFix(states []*fixModuleState, order []int) []*fixCandidate {
	var best []*fixCandidate
	bestChanged := 0
	current := make([]*fixCandidate, 0, len(order))

	var dfs func(depth, changed int)
	dfs = func(depth, changed int) {
		if depth == len(order) {
			if best == nil || fixSolutionBetter(current, best) {
				best = append([]*fixCandidate(nil), current...)
				bestChanged = fixSolutionChanges(best)
			}
			return
		}
		if best != nil {
			if changed > bestChanged {
				return
			}
			if changed == bestChanged {
				for i := 0; i < depth; i++ {
					if cmp := current[i].version.Compare(best[i].version); cmp != 0 {
						if cmp > 0 {
							return
						}
						break
					}
				}
			}
		}

		idx := order[depth]
		for _, cand := range states[idx].candidates {
			if !fixCandidateConsistent(cand, idx, current, order, depth) {
				continue
			}
			delta := 0
			if cand.changed {
				delta = 1
			}
			current = append(current, cand)
			dfs(depth+1, changed+delta)
			current = current[:len(current)-1]
		}
	}
	dfs(0, 0)
	return best
}

func fixSolutionChanges(solution []*fixCandidate) int {
	n := 0
	for _, cand := range solution {
		if cand.changed {
			n++
		}
	}
	return n
}

func fixSolutionBetter(a, b []*fixCandidate) bool {
	ca, cb := fixSolutionChanges(a), fixSolutionChanges(b)
	if ca != cb {
		return ca < cb
	}
	for i := range a {
		if cmp := a[i].version.Compare(b[i].version); cmp != 0 {
			return cmp < 0
		}
	}
	return false
}

// fixCandidateConsistent checks cand against itself and every module already
// assigned. Requirements are checked in both directions so mutual references
// work regardless of assignment order.
func fixCandidateConsistent(cand *fixCandidate, idx int, assigned []*fixCandidate, order []int, depth int) bool {
	if cs, ok := cand.reqByID[idx]; ok && !cs.Check(cand.version) {
		return false
	}
	for d := 0; d < depth; d++ {
		prevIdx := order[d]
		prev := assigned[d]
		if cs, ok := prev.reqByID[idx]; ok && !cs.Check(cand.version) {
			return false
		}
		if cs, ok := cand.reqByID[prevIdx]; ok && !cs.Check(prev.version) {
			return false
		}
	}
	return true
}

// solveFixAssignment reports whether an assignment exists under optional
// per-module version-precedence and digest restrictions.
func solveFixAssignment(states []*fixModuleState, order []int, restrictVersion map[int]*Version, restrictDigest map[int]string) ([]*fixCandidate, bool) {
	assigned := make([]*fixCandidate, 0, len(order))

	var dfs func(depth int) bool
	dfs = func(depth int) bool {
		if depth == len(order) {
			return true
		}
		idx := order[depth]
		rv := restrictVersion[idx]
		rd, hasDigest := restrictDigest[idx]
		for _, cand := range states[idx].candidates {
			if rv != nil && cand.version.Compare(rv) != 0 {
				continue
			}
			if hasDigest && cand.digest != rd {
				continue
			}
			if !fixCandidateConsistent(cand, idx, assigned, order, depth) {
				continue
			}
			assigned = append(assigned, cand)
			if dfs(depth + 1) {
				return true
			}
			assigned = assigned[:len(assigned)-1]
		}
		return false
	}

	if !dfs(0) {
		return nil, false
	}
	// Rebuild in module-ID order: search order is an internal detail.
	byID := make([]*fixCandidate, len(order))
	for depth, idx := range order {
		byID[idx] = assigned[depth]
	}
	return byID, true
}

// buildFixExclusions describes locally admissible releases that cannot take
// part in a safe joint plan.
func buildFixExclusions(states []*fixModuleState, order []int) []FixExclusion {
	var exclusions []FixExclusion
	for _, idx := range order {
		state := states[idx]
		if len(state.candidates) == 0 {
			exclusions = append(exclusions, FixExclusion{
				Module:  state.def.ID,
				Version: state.def.Current,
				Digest:  installedDigest(state),
				Reasons: localFixExclusionReasons(state),
			})
			continue
		}
		for _, cand := range state.candidates {
			reasons := explainFixExclusion(states, idx, cand)
			if len(reasons) == 0 {
				reasons = []FixExclusionReason{{
					Module:  state.def.ID,
					Version: cand.original,
					Digest:  cand.digest,
					Detail: fmt.Sprintf("no joint assignment containing %s %s satisfies all dependency requirements",
						state.def.ID, cand.original),
				}}
			}
			sortFixReasons(reasons)
			exclusions = append(exclusions, FixExclusion{
				Module:  state.def.ID,
				Version: cand.original,
				Digest:  cand.digest,
				Reasons: reasons,
			})
		}
	}
	return exclusions
}

func installedDigest(state *fixModuleState) string {
	if state.installed == nil {
		return ""
	}
	return state.installed.release.Digest
}

// localFixExclusionReasons explains why a module has no admissible release.
func localFixExclusionReasons(state *fixModuleState) []FixExclusionReason {
	var reasons []FixExclusionReason
	for _, record := range state.releases {
		detail := ""
		switch {
		case !fixReleaseAvailable(record.release, state.asOf):
			if !record.release.WithdrawnAt.IsZero() {
				detail = fmt.Sprintf("%s %s is withdrawn at the observation time", state.def.ID, record.release.Version)
			} else {
				detail = fmt.Sprintf("%s %s is not published at the observation time", state.def.ID, record.release.Version)
			}
		case record.version.Prerelease() != "" && !state.includePre:
			detail = fmt.Sprintf("%s %s is a prerelease and prereleases are not admitted", state.def.ID, record.release.Version)
		case !state.compatibility.Check(record.version):
			detail = fmt.Sprintf("%s %s does not satisfy compatibility %s", state.def.ID, record.release.Version, state.def.Compatibility)
		case fixReleaseAffected(state, record.version):
			detail = fmt.Sprintf("%s %s is covered by an advisory range", state.def.ID, record.release.Version)
		case record.version.Compare(state.current) < 0:
			detail = fmt.Sprintf("%s %s is below the installed version %s", state.def.ID, record.release.Version, state.def.Current)
		}
		if detail != "" {
			reasons = append(reasons, FixExclusionReason{
				Module:  state.def.ID,
				Version: record.release.Version,
				Digest:  record.release.Digest,
				Detail:  detail,
			})
		}
	}
	if len(reasons) == 0 {
		reasons = append(reasons, FixExclusionReason{
			Module:  state.def.ID,
			Version: state.def.Current,
			Digest:  installedDigest(state),
			Detail:  fmt.Sprintf("no release at or above installed version %s is admissible", state.def.Current),
		})
	}
	sortFixReasons(reasons)
	return reasons
}

// explainFixExclusion locates dependency requirements that rule a candidate out.
func explainFixExclusion(states []*fixModuleState, idx int, cand *fixCandidate) []FixExclusionReason {
	var reasons []FixExclusionReason
	state := states[idx]

	// A requirement of the candidate itself may have no admissible target.
	for depID, cs := range cand.rec.requires {
		target := findFixStateByID(states, depID)
		if fixAnyCandidateSatisfies(target, cs) {
			continue
		}
		reasons = append(reasons, FixExclusionReason{
			Module:     state.def.ID,
			Version:    cand.original,
			Digest:     cand.digest,
			Constraint: cs.String(),
			Detail: fmt.Sprintf("%s %s requires %s %s, but %s",
				state.def.ID, cand.original, depID, cs.String(), fixAvailabilityDetail(target, cs)),
		})
	}

	// A requirement from another release may reject this candidate's version.
	for _, other := range states {
		for _, rc := range other.candidates {
			cs, ok := rc.reqByID[idx]
			if !ok || cs.Check(cand.version) {
				continue
			}
			reasons = append(reasons, FixExclusionReason{
				Module:     other.def.ID,
				Version:    rc.original,
				Digest:     rc.digest,
				Constraint: cs.String(),
				Detail: fmt.Sprintf("%s %s requires %s %s, which excludes %s %s",
					other.def.ID, rc.original, state.def.ID, cs.String(), state.def.ID, cand.original),
			})
		}
	}

	// Mutual references: every target candidate compatible with this
	// candidate's requirement may itself demand an incompatible version here.
	for depID, cs := range cand.rec.requires {
		target := findFixStateByID(states, depID)
		if target == nil {
			continue
		}
		var compatible, blocked []*fixCandidate
		for _, rc := range target.candidates {
			if !cs.Check(rc.version) {
				continue
			}
			compatible = append(compatible, rc)
			if back, ok := rc.reqByID[idx]; ok && !back.Check(cand.version) {
				blocked = append(blocked, rc)
			}
		}
		if len(compatible) != 0 && len(compatible) == len(blocked) {
			for _, rc := range blocked {
				back := rc.reqByID[idx]
				reasons = append(reasons, FixExclusionReason{
					Module:     target.def.ID,
					Version:    rc.original,
					Digest:     rc.digest,
					Constraint: back.String(),
					Detail: fmt.Sprintf("%s %s is the only kind of release satisfying %s %s, but it requires %s %s and excludes %s %s",
						target.def.ID, rc.original, state.def.ID, cs.String(), state.def.ID, back.String(), state.def.ID, cand.original),
				})
			}
		}
	}
	return reasons
}

func sortFixReasons(reasons []FixExclusionReason) {
	sort.SliceStable(reasons, func(a, b int) bool {
		ra, rb := reasons[a], reasons[b]
		if ra.Module != rb.Module {
			return ra.Module < rb.Module
		}
		if ra.Version != rb.Version {
			return ra.Version < rb.Version
		}
		if ra.Digest != rb.Digest {
			return ra.Digest < rb.Digest
		}
		if ra.Constraint != rb.Constraint {
			return ra.Constraint < rb.Constraint
		}
		return ra.Detail < rb.Detail
	})
}

func fixAnyCandidateSatisfies(state *fixModuleState, cs *Constraints) bool {
	if state == nil {
		return false
	}
	for _, cand := range state.candidates {
		if cs.Check(cand.version) {
			return true
		}
	}
	return false
}

// fixAvailabilityDetail summarizes why no admissible release matches cs.
func fixAvailabilityDetail(state *fixModuleState, cs *Constraints) string {
	if state == nil {
		return "the module is missing"
	}
	var matching []string
	for _, record := range state.releases {
		if !cs.Check(record.version) {
			continue
		}
		status := "admissible"
		switch {
		case !fixReleaseAvailable(record.release, state.asOf):
			if !record.release.WithdrawnAt.IsZero() {
				status = "withdrawn"
			} else {
				status = "not yet published"
			}
		case record.version.Prerelease() != "" && !state.includePre:
			status = "prerelease not admitted"
		case !state.compatibility.Check(record.version):
			status = "outside compatibility range"
		case fixReleaseAffected(state, record.version):
			status = "known affected"
		case record.version.Compare(state.current) < 0:
			status = "below installed version"
		}
		if status != "admissible" {
			matching = append(matching, fmt.Sprintf("%s (%s)", record.release.Version, status))
			continue
		}
		admissible := false
		for _, cand := range state.candidates {
			if cand.version.Compare(record.version) == 0 && cand.digest == record.release.Digest {
				admissible = true
				break
			}
		}
		if admissible {
			matching = append(matching, fmt.Sprintf("%s (admissible)", record.release.Version))
		} else {
			matching = append(matching, fmt.Sprintf("%s (alias of an admissible release)", record.release.Version))
		}
	}
	if len(matching) == 0 {
		return "no release matches the requirement"
	}
	return "matching releases are " + strings.Join(matching, ", ")
}

func containsString(values []string, want string) bool {
	for _, value := range values {
		if value == want {
			return true
		}
	}
	return false
}
