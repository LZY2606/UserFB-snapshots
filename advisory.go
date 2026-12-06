/*
Copyright (c) the purl authors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
of the Software, and to permit persons to whom the Software is furnished to do
so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/

package packageurl

import (
	"errors"
	"fmt"
	"reflect"
	"slices"
	"strings"
)

// AdvisoryStatus is the aggregate verdict of one install record against one
// advisory, or the special status returned for an install record that has no
// matching advisory data.
type AdvisoryStatus string

const (
	// StatusConfirmedAffected means at least one rule was confirmed to apply
	// to the install record (确认命中).
	StatusConfirmedAffected AdvisoryStatus = "confirmed_affected"

	// StatusInsufficient means no rule was confirmed to apply and at least one
	// rule could not be decided because a condition was missing or a version
	// could not be compared (信息不足).
	StatusInsufficient AdvisoryStatus = "insufficient_information"

	// StatusOutOfScope means every rule was confirmed not to apply (全部范围外).
	StatusOutOfScope AdvisoryStatus = "out_of_scope"

	// StatusNoAdvisoryData means no reviewed advisory targets the normalized
	// package identity of the install record (未有通告数据). It is not a
	// safety verdict: missing advisory data must not be read as "not affected".
	StatusNoAdvisoryData AdvisoryStatus = "no_advisory_data"
)

// RuleVerdict is the three-valued outcome of evaluating a single rule against
// one install record.
type RuleVerdict string

const (
	// RuleHit means every applicability condition was confirmed and satisfied.
	RuleHit RuleVerdict = "hit"
	// RuleUnknown means no condition was known to fail but at least one
	// condition could not be confirmed (missing qualifier/version,
	// unregistered comparator strategy or uncomparable version).
	RuleUnknown RuleVerdict = "unknown"
	// RuleOutOfScope means at least one applicability condition was known not
	// to hold.
	RuleOutOfScope RuleVerdict = "out_of_scope"
)

// Stable reason codes attached to [Reason] values. These codes are part of the
// library contract and must not be renamed casually.
const (
	ReasonRuleMatched               = "rule_matched"
	ReasonQualifierMissing          = "qualifier_missing"
	ReasonQualifierMismatch         = "qualifier_mismatch"
	ReasonVersionMissing            = "version_missing"
	ReasonStrategyNotRegistered     = "comparator_strategy_not_registered"
	ReasonVersionUncomparable       = "version_uncomparable"
	ReasonVersionOutOfRange         = "version_out_of_range"
	ReasonFixedVersionReached       = "fixed_version_reached"
	ReasonAdvisoryConfirmed         = "advisory_confirmed_affected"
	ReasonAdvisoryInsufficient      = "advisory_insufficient_information"
	ReasonAdvisoryAllOutOfScope     = "advisory_all_rules_out_of_scope"
	ReasonInstallRollup             = "install_rollup"
	ReasonNoAdvisoryData            = "no_advisory_data"
	ReasonDuplicateRuleConflict     = "duplicate_rule_number_conflict"
	ReasonDuplicateAdvisoryConflict = "duplicate_advisory_id_conflict"
)

// InstallRecord is one row of the offline installation manifest.
type InstallRecord struct {
	// PURL is the package URL of the installed artifact. It is parsed with
	// [FromString] and normalized; only the normalized type, namespace and
	// name form the package identity key. Version and subpath are deliberately
	// not part of that key.
	PURL string `json:"purl"`

	// Ref is an optional stable label of the manifest row (for example a row
	// id). It is carried into the result for traceability and never affects
	// matching or ordering.
	Ref string `json:"ref,omitempty"`
}

// QualifierConstraint is one explicitly listed qualifier condition of a rule,
// such as channel=stable or arch=arm64. All qualifier constraints of a rule
// are combined with logical AND together with the version conditions.
type QualifierConstraint struct {
	// Key is the qualifier key. Matching reuses the library normalization, so
	// key casing and qualifier ordering in the PURL do not matter.
	Key string `json:"key"`

	// Value is the qualifier value that the install PURL must carry.
	Value string `json:"value"`

	// Exclude inverts the constraint: when true the install qualifier must not
	// equal Value. The default (false) requires an exact match.
	Exclude bool `json:"exclude,omitempty"`
}

// VersionEndpoint is one end of a rule's version interval.
type VersionEndpoint struct {
	// Version is the boundary version under the rule's comparator strategy.
	// An empty Version means the endpoint is open (unbounded) on that side;
	// a nil [VersionEndpoint] is equivalent.
	Version string `json:"version"`

	// Inclusive notes whether the boundary version itself is included in the
	// interval (包含). When false the boundary is excluded (排除).
	Inclusive bool `json:"inclusive"`
}

// Rule is a single stable-numbered applicability rule of an [Advisory].
type Rule struct {
	// ID is the stable rule number. It is unique within an advisory; repeated
	// identical numbers with identical content are deduplicated, while the
	// same number with conflicting content is advisory data error.
	ID string `json:"id"`

	// Strategy names the caller-registered [VersionComparator] strategy used
	// for every version comparison performed by this rule (endpoints and the
	// fixed point).
	Strategy string `json:"strategy"`

	// Lower is the lower interval endpoint. nil or an empty Version means the
	// lower side is open.
	Lower *VersionEndpoint `json:"lower,omitempty"`

	// Upper is the upper interval endpoint. nil or an empty Version means the
	// upper side is open.
	Upper *VersionEndpoint `json:"upper,omitempty"`

	// FixedVersion is the optional "this rule is fixed starting from this
	// version" point. At the fixed version and any later version, this rule no
	// longer applies. It scopes to this rule only and never affects other
	// rules of the same advisory.
	FixedVersion string `json:"fixed_version,omitempty"`

	// Qualifiers are the explicit channel/architecture (and any other)
	// qualifier restrictions of the rule.
	Qualifiers []QualifierConstraint `json:"qualifiers,omitempty"`
}

// Advisory is a team-reviewed dependency vulnerability announcement.
type Advisory struct {
	// ID is the stable announcement number.
	ID string `json:"id"`

	// PURL identifies the package the announcement concerns. Only the
	// normalized type/namespace/name are used as the identity key; version
	// and subpath are ignored. Qualifier order and key casing are normalized
	// away, so differently ordered qualifier PURLs still resolve to the same
	// identity.
	PURL string `json:"purl"`

	// Rules are the stable-numbered rules evaluated for every matching install
	// record.
	Rules []Rule `json:"rules"`
}

// VersionComparator compares two versions under a caller-supplied strategy.
// It returns -1 when a is before b, 0 when they compare equal and +1 when a
// is after b, mirroring [strings.Compare]. It returns an error when either
// version cannot be compared under the strategy's grammar. The engine never
// falls back to lexicographic string ordering.
type VersionComparator func(a, b string) (int, error)

// Comparators is a registry of named version-comparator strategies. Rules
// reference a strategy by name via [Rule.Strategy]. The caller may register
// any number of strategy implementations; the task check registers the two
// strategies exercised by its fixed manifest.
type Comparators map[string]VersionComparator

// Reason is a stable, machine-readable explanation attached to a verdict.
type Reason struct {
	// Code is a stable reason code (see the Reason* constants).
	Code string `json:"code"`
	// Message is a human-readable, self-contained explanation of the verdict.
	Message string `json:"message"`
}

func (r Reason) String() string {
	if r.Message == "" {
		return r.Code
	}
	return r.Code + ": " + r.Message
}

// PackageIdentity is the normalized package identity key: type, namespace and
// name only. Version and subpath are intentionally excluded.
type PackageIdentity struct {
	Type      string `json:"type"`
	Namespace string `json:"namespace"`
	Name      string `json:"name"`
}

func (id PackageIdentity) key() string {
	return id.Type + "\x00" + id.Namespace + "\x00" + id.Name
}

func identityFromPackage(p PackageURL) PackageIdentity {
	return PackageIdentity{Type: p.Type, Namespace: p.Namespace, Name: p.Name}
}

// RuleResult is the judgment of one rule for one install record.
type RuleResult struct {
	// RuleID is the stable rule number.
	RuleID string `json:"rule_id"`
	// Strategy is the comparator strategy referenced by the rule.
	Strategy string `json:"strategy"`
	// Verdict is the three-valued rule outcome.
	Verdict RuleVerdict `json:"verdict"`
	// Reason is the decisive reason for the verdict (the first known failure
	// or the first missing/uncomparable item in canonical condition order).
	Reason Reason `json:"reason"`
}

// AdvisoryResult is the per-announcement judgment for one install record.
type AdvisoryResult struct {
	// AdvisoryID is the stable announcement number.
	AdvisoryID string `json:"advisory_id"`
	// Status aggregates the rule verdicts with priority confirmed hit over
	// insufficient information over all out of scope.
	Status AdvisoryStatus `json:"status"`
	// Rules contains one [RuleResult] per deduplicated rule, sorted by rule
	// number.
	Rules []RuleResult `json:"rules"`
	// HitRuleIDs lists all rule numbers that actually hit, sorted.
	HitRuleIDs []string `json:"hit_rule_ids"`
	// UnknownRuleIDs lists all rule numbers that left an information gap,
	// sorted.
	UnknownRuleIDs []string `json:"unknown_rule_ids"`
	// Reason is the effective reason for the aggregate advisory status.
	Reason Reason `json:"reason"`
}

// InstallResult is the complete ordered judgment for one manifest row.
type InstallResult struct {
	// Index is the zero-based position of the record in the input manifest.
	Index int `json:"index"`
	// Ref is the optional manifest row label carried from [InstallRecord.Ref].
	Ref string `json:"ref,omitempty"`
	// PURL is the canonical normalized PURL of the installed record.
	PURL string `json:"purl"`
	// Identity is the normalized type/namespace/name key used for matching.
	Identity PackageIdentity `json:"identity"`
	// Status is the roll-up across matching advisories, or
	// [StatusNoAdvisoryData] when no advisory shares the identity.
	Status AdvisoryStatus `json:"status"`
	// Advisories contains one [AdvisoryResult] per matching announcement,
	// sorted by stable advisory number. It is empty for no-advisory records.
	Advisories []AdvisoryResult `json:"advisories"`
	// Reason is the effective reason for the install-level status.
	Reason Reason `json:"reason"`
}

// preparedAdvisory is a validated, canonicalized advisory grouped by identity.
type preparedAdvisory struct {
	advisory Advisory
	identity PackageIdentity
	rules    []Rule
}

// Evaluate runs the offline release check: for every installation record in
// input order it evaluates every reviewed advisory whose normalized package
// identity (type/namespace/name) matches, and returns one [InstallResult] per
// record.
//
// All advisory data is parsed, normalized and validated before any install
// record is evaluated. In particular, identical repeated rule numbers are
// deduplicated while the same rule number with conflicting content is reported
// as advisory data error (before any install item is processed). Advisory and
// rule output are sorted by stable advisory number and rule number; install
// results stay in manifest input order.
//
// Version comparisons use the caller-registered strategy named by each rule.
// An unregistered strategy, an uncomparable version or a missing required
// condition yields an [RuleUnknown] reason rather than a string comparison.
func Evaluate(records []InstallRecord, advisories []Advisory, comparators Comparators) ([]InstallResult, error) {
	byIdentity, err := prepareAdvisories(advisories)
	if err != nil {
		return nil, err
	}

	results := make([]InstallResult, 0, len(records))
	for i, record := range records {
		result, err := evaluateRecord(i, record, byIdentity, comparators)
		if err != nil {
			return nil, fmt.Errorf("install record %d (%q): %w", i, record.PURL, err)
		}
		results = append(results, result)
	}
	return results, nil
}

// prepareAdvisories parses and normalizes every advisory PURL, canonicalizes
// and validates its rules (including same-number deduplication/conflict), and
// groups the prepared advisories by package identity. The returned slices are
// sorted by stable advisory ID.
func prepareAdvisories(advisories []Advisory) (map[string][]preparedAdvisory, error) {
	byIdentity := make(map[string][]preparedAdvisory)
	seenAdvisory := make(map[string]Advisory)

	for _, adv := range advisories {
		if strings.TrimSpace(adv.ID) == "" {
			return nil, errors.New("advisory is missing its stable id")
		}

		purl, err := FromString(adv.PURL)
		if err != nil {
			return nil, fmt.Errorf("advisory %s: invalid purl %q: %w", adv.ID, adv.PURL, err)
		}
		// FromString already normalizes; run Normalize explicitly so the
		// identity components and qualifiers are guaranteed canonical.
		if err := purl.Normalize(); err != nil {
			return nil, fmt.Errorf("advisory %s: normalize purl %q: %w", adv.ID, adv.PURL, err)
		}
		identity := identityFromPackage(purl)

		rules, err := prepareRules(adv.ID, adv.Rules)
		if err != nil {
			return nil, err
		}

		canonical := Advisory{
			ID:    adv.ID,
			PURL:  purl.ToString(),
			Rules: rules,
		}

		if previous, ok := seenAdvisory[adv.ID]; ok {
			if !advisoriesEqual(previous, canonical) {
				return nil, fmt.Errorf("advisory %s: %s: duplicate advisory id carries conflicting content",
					adv.ID, ReasonDuplicateAdvisoryConflict)
			}
			// The same announcement repeated with identical content is kept
			// exactly once.
			continue
		}
		seenAdvisory[adv.ID] = canonical

		byIdentity[identity.key()] = append(byIdentity[identity.key()], preparedAdvisory{
			advisory: canonical,
			identity: identity,
			rules:    rules,
		})
	}

	for key := range byIdentity {
		slices.SortFunc(byIdentity[key], func(a, b preparedAdvisory) int {
			return strings.Compare(a.advisory.ID, b.advisory.ID)
		})
	}
	return byIdentity, nil
}

// prepareRules canonicalizes rules, deduplicates identical repeated rule
// numbers and rejects conflicting same-number rules. The returned rules are
// sorted by stable rule ID.
func prepareRules(advisoryID string, rules []Rule) ([]Rule, error) {
	byID := make(map[string]Rule, len(rules))
	ids := make([]string, 0, len(rules))

	for _, rule := range rules {
		if strings.TrimSpace(rule.ID) == "" {
			return nil, fmt.Errorf("advisory %s: rule is missing its stable id", advisoryID)
		}
		canonical, err := canonicalizeRule(rule)
		if err != nil {
			return nil, fmt.Errorf("advisory %s rule %s: %w", advisoryID, rule.ID, err)
		}

		if previous, exists := byID[canonical.ID]; exists {
			if rulesEqual(previous, canonical) {
				// Same rule number and identical content: keep one copy.
				continue
			}
			return nil, fmt.Errorf("advisory %s: %s: rule number %q appears with conflicting content",
				advisoryID, ReasonDuplicateRuleConflict, canonical.ID)
		}
		byID[canonical.ID] = canonical
		ids = append(ids, canonical.ID)
	}

	slices.Sort(ids)
	out := make([]Rule, 0, len(ids))
	for _, id := range ids {
		out = append(out, byID[id])
	}
	return out, nil
}

// canonicalizeRule normalizes qualifier keys through the existing qualifier
// handling and puts qualifier constraints in a canonical order so that
// content equality and evaluation reasons do not depend on input ordering.
func canonicalizeRule(rule Rule) (Rule, error) {
	rule.Strategy = strings.TrimSpace(rule.Strategy)
	constraints := make([]QualifierConstraint, 0, len(rule.Qualifiers))
	for _, qc := range rule.Qualifiers {
		key := toLowerASCII(qc.Key)
		if key == "" || !validQualifierKey(key) {
			return Rule{}, fmt.Errorf("invalid qualifier key %q", qc.Key)
		}
		constraints = append(constraints, QualifierConstraint{
			Key:     key,
			Value:   qc.Value,
			Exclude: qc.Exclude,
		})
	}
	slices.SortFunc(constraints, func(a, b QualifierConstraint) int {
		if c := strings.Compare(a.Key, b.Key); c != 0 {
			return c
		}
		return strings.Compare(a.Value, b.Value)
	})
	rule.Qualifiers = constraints
	return rule, nil
}

func rulesEqual(a, b Rule) bool {
	return reflect.DeepEqual(a, b)
}

func advisoriesEqual(a, b Advisory) bool {
	return reflect.DeepEqual(a, b)
}

// evaluateRecord parses and normalizes one manifest row and evaluates every
// advisory sharing its identity.
func evaluateRecord(index int, record InstallRecord, byIdentity map[string][]preparedAdvisory, comparators Comparators) (InstallResult, error) {
	purl, err := FromString(record.PURL)
	if err != nil {
		return InstallResult{}, err
	}
	if err := purl.Normalize(); err != nil {
		return InstallResult{}, err
	}

	identity := identityFromPackage(purl)
	qualifiers := purl.Qualifiers.Map()

	result := InstallResult{
		Index:      index,
		Ref:        record.Ref,
		PURL:       purl.ToString(),
		Identity:   identity,
		Advisories: []AdvisoryResult{},
	}

	matched := byIdentity[identity.key()]
	if len(matched) == 0 {
		result.Status = StatusNoAdvisoryData
		result.Reason = Reason{
			Code: ReasonNoAdvisoryData,
			Message: fmt.Sprintf(
				"no reviewed advisory targets normalized identity %s/%s/%s; this is absence of advisory data and does not assert that the package is safe",
				identity.Type, identity.Namespace, identity.Name),
		}
		return result, nil
	}

	for _, prepared := range matched {
		result.Advisories = append(result.Advisories, evaluateAdvisory(purl.Version, qualifiers, prepared, comparators))
	}

	result.Status = rollupAdvisoryStatuses(result.Advisories)
	result.Reason = installRollupReason(result.Status, result.Advisories)
	return result, nil
}

// evaluateAdvisory evaluates all rules of one advisory for one install record
// and aggregates the rule verdicts.
func evaluateAdvisory(version string, qualifiers map[string]string, prepared preparedAdvisory, comparators Comparators) AdvisoryResult {
	result := AdvisoryResult{
		AdvisoryID:     prepared.advisory.ID,
		Rules:          make([]RuleResult, 0, len(prepared.rules)),
		HitRuleIDs:     []string{},
		UnknownRuleIDs: []string{},
	}

	for _, rule := range prepared.rules {
		ruleResult := evaluateRule(version, qualifiers, rule, comparators)
		result.Rules = append(result.Rules, ruleResult)
		switch ruleResult.Verdict {
		case RuleHit:
			result.HitRuleIDs = append(result.HitRuleIDs, rule.ID)
		case RuleUnknown:
			result.UnknownRuleIDs = append(result.UnknownRuleIDs, rule.ID)
		}
	}

	switch {
	case len(result.HitRuleIDs) > 0:
		result.Status = StatusConfirmedAffected
		result.Reason = Reason{
			Code: ReasonAdvisoryConfirmed,
			Message: fmt.Sprintf("confirmed by rule(s) %s%s",
				strings.Join(result.HitRuleIDs, ", "),
				unknownGapSuffix(result.UnknownRuleIDs)),
		}
	case len(result.UnknownRuleIDs) > 0:
		result.Status = StatusInsufficient
		result.Reason = Reason{
			Code: ReasonAdvisoryInsufficient,
			Message: fmt.Sprintf("no rule confirmed a hit; rule(s) %s left information gaps",
				strings.Join(result.UnknownRuleIDs, ", ")),
		}
	default:
		result.Status = StatusOutOfScope
		result.Reason = Reason{
			Code:    ReasonAdvisoryAllOutOfScope,
			Message: fmt.Sprintf("all %d rule(s) confirmed out of scope", len(result.Rules)),
		}
	}
	return result
}

func unknownGapSuffix(unknownIDs []string) string {
	if len(unknownIDs) == 0 {
		return ""
	}
	return fmt.Sprintf("; rule(s) %s left information gaps and are retained", strings.Join(unknownIDs, ", "))
}

// rollupAdvisoryStatuses applies the priority confirmed hit > insufficient
// information > all out of scope across the matching advisories of a record.
func rollupAdvisoryStatuses(advisories []AdvisoryResult) AdvisoryStatus {
	sawUnknown := false
	for _, advisory := range advisories {
		switch advisory.Status {
		case StatusConfirmedAffected:
			return StatusConfirmedAffected
		case StatusInsufficient:
			sawUnknown = true
		}
	}
	if sawUnknown {
		return StatusInsufficient
	}
	return StatusOutOfScope
}

func installRollupReason(status AdvisoryStatus, advisories []AdvisoryResult) Reason {
	ids := make([]string, 0, len(advisories))
	for _, advisory := range advisories {
		ids = append(ids, advisory.AdvisoryID)
	}
	switch status {
	case StatusConfirmedAffected:
		return Reason{Code: ReasonInstallRollup, Message: fmt.Sprintf("confirmed affected by advisory(ies) %s", strings.Join(ids, ", "))}
	case StatusInsufficient:
		return Reason{Code: ReasonInstallRollup, Message: fmt.Sprintf("advisory(ies) %s require more information", strings.Join(ids, ", "))}
	default:
		return Reason{Code: ReasonInstallRollup, Message: fmt.Sprintf("all matching advisory(ies) %s judge the record out of scope", strings.Join(ids, ", "))}
	}
}

// conditionState is the three-valued outcome of one applicability condition.
type conditionState int

const (
	conditionTrue conditionState = iota
	conditionFalse
	conditionUnknown
)

// evaluateRule evaluates the AND of all applicability conditions of one rule:
// explicit qualifier constraints, the rule-scoped fixed point and the two
// version endpoints. A single known failure makes the rule out of scope; with
// no known failure but any missing/uncomparable item the rule is unknown; only
// when every condition is confirmable and satisfied does the rule hit.
func evaluateRule(version string, qualifiers map[string]string, rule Rule, comparators Comparators) RuleResult {
	result := RuleResult{RuleID: rule.ID, Strategy: rule.Strategy}

	var falseReason *Reason
	var unknownReason *Reason
	noteFalse := func(reason Reason) {
		if falseReason == nil {
			r := reason
			falseReason = &r
		}
	}
	noteUnknown := func(reason Reason) {
		if unknownReason == nil {
			r := reason
			unknownReason = &r
		}
	}

	// Qualifier conditions first (canonical key order).
	for _, constraint := range rule.Qualifiers {
		state, reason := evaluateQualifierConstraint(constraint, qualifiers)
		switch state {
		case conditionFalse:
			noteFalse(reason)
		case conditionUnknown:
			noteUnknown(reason)
		}
	}

	// Version conditions are only decisive when no qualifier condition is
	// already known to fail; unknowns are still collected so that a later
	// known failure keeps the out-of-scope verdict.
	if falseReason == nil {
		comparator, comparatorRegistered := comparators[rule.Strategy]

		// The fixed point is the rule-scoped exemption: at the fixed version
		// and later the rule no longer applies.
		if rule.FixedVersion != "" {
			state, reason := evaluateFixedPoint(version, rule.FixedVersion, comparator, comparatorRegistered, rule.Strategy)
			switch state {
			case conditionFalse:
				noteFalse(reason)
			case conditionUnknown:
				noteUnknown(reason)
			}
		}

		if falseReason == nil {
			if rule.Lower != nil && rule.Lower.Version != "" {
				state, reason := evaluateEndpoint("lower", version, rule.Lower, comparator, comparatorRegistered, rule.Strategy)
				switch state {
				case conditionFalse:
					noteFalse(reason)
				case conditionUnknown:
					noteUnknown(reason)
				}
			}
			if rule.Upper != nil && rule.Upper.Version != "" {
				state, reason := evaluateEndpoint("upper", version, rule.Upper, comparator, comparatorRegistered, rule.Strategy)
				switch state {
				case conditionFalse:
					noteFalse(reason)
				case conditionUnknown:
					noteUnknown(reason)
				}
			}
		}
	}

	switch {
	case falseReason != nil:
		result.Verdict = RuleOutOfScope
		result.Reason = *falseReason
	case unknownReason != nil:
		result.Verdict = RuleUnknown
		result.Reason = *unknownReason
	default:
		result.Verdict = RuleHit
		result.Reason = Reason{
			Code:    ReasonRuleMatched,
			Message: fmt.Sprintf("rule %s: all qualifier and version conditions confirmed", rule.ID),
		}
	}
	return result
}

// evaluateQualifierConstraint evaluates one explicit qualifier restriction
// against the normalized qualifier map of the install PURL.
func evaluateQualifierConstraint(constraint QualifierConstraint, qualifiers map[string]string) (conditionState, Reason) {
	actual, present := qualifiers[constraint.Key]
	if !present {
		return conditionUnknown, Reason{
			Code:    ReasonQualifierMissing,
			Message: fmt.Sprintf("rule requires qualifier %q but the install purl does not carry it", constraint.Key),
		}
	}
	if constraint.Exclude {
		if actual == constraint.Value {
			return conditionFalse, Reason{
				Code:    ReasonQualifierMismatch,
				Message: fmt.Sprintf("qualifier %q=%q is excluded by the rule", constraint.Key, actual),
			}
		}
		return conditionTrue, Reason{}
	}
	if actual != constraint.Value {
		return conditionFalse, Reason{
			Code:    ReasonQualifierMismatch,
			Message: fmt.Sprintf("qualifier %q=%q does not match required %q", constraint.Key, actual, constraint.Value),
		}
	}
	return conditionTrue, Reason{}
}

// evaluateFixedPoint checks whether the install version has reached the
// rule's fixed version. At the fixed version and later the rule is confirmed
// not to apply (conditionFalse for the rule's applicability).
func evaluateFixedPoint(version, fixed string, comparator VersionComparator, registered bool, strategy string) (conditionState, Reason) {
	if version == "" {
		return conditionUnknown, Reason{
			Code:    ReasonVersionMissing,
			Message: "install purl has no version; cannot determine whether the fixed version " + fixed + " is reached",
		}
	}
	if !registered {
		return conditionUnknown, Reason{
			Code:    ReasonStrategyNotRegistered,
			Message: fmt.Sprintf("comparator strategy %q referenced by the rule is not registered", strategy),
		}
	}
	cmp, err := comparator(version, fixed)
	if err != nil {
		return conditionUnknown, Reason{
			Code:    ReasonVersionUncomparable,
			Message: fmt.Sprintf("strategy %q cannot compare install version %q with fixed version %q: %v", strategy, version, fixed, err),
		}
	}
	if cmp >= 0 {
		return conditionFalse, Reason{
			Code:    ReasonFixedVersionReached,
			Message: fmt.Sprintf("install version %q is at or after the fixed version %q; this rule no longer applies", version, fixed),
		}
	}
	return conditionTrue, Reason{}
}

// evaluateEndpoint checks one version interval endpoint with its include/
// exclude boundary flag.
func evaluateEndpoint(side string, version string, endpoint *VersionEndpoint, comparator VersionComparator, registered bool, strategy string) (conditionState, Reason) {
	if endpoint == nil || endpoint.Version == "" {
		return conditionTrue, Reason{} // open endpoint
	}
	boundary := endpoint.Version
	if version == "" {
		return conditionUnknown, Reason{
			Code:    ReasonVersionMissing,
			Message: fmt.Sprintf("install purl has no version; cannot compare against %s endpoint %q", side, boundary),
		}
	}
	if !registered {
		return conditionUnknown, Reason{
			Code:    ReasonStrategyNotRegistered,
			Message: fmt.Sprintf("comparator strategy %q referenced by the rule is not registered", strategy),
		}
	}
	cmp, err := comparator(version, boundary)
	if err != nil {
		return conditionUnknown, Reason{
			Code:    ReasonVersionUncomparable,
			Message: fmt.Sprintf("strategy %q cannot compare install version %q against %s endpoint %q: %v", strategy, version, side, boundary, err),
		}
	}

	boundaryWord := "included"
	if !endpoint.Inclusive {
		boundaryWord = "excluded"
	}
	outside := false
	switch side {
	case "lower":
		// Inclusive lower: version >= boundary. Exclusive lower: version > boundary.
		if endpoint.Inclusive {
			outside = cmp < 0
		} else {
			outside = cmp <= 0
		}
	case "upper":
		// Inclusive upper: version <= boundary. Exclusive upper: version < boundary.
		if endpoint.Inclusive {
			outside = cmp > 0
		} else {
			outside = cmp >= 0
		}
	default:
		return conditionUnknown, Reason{
			Code:    ReasonVersionUncomparable,
			Message: fmt.Sprintf("unknown endpoint side %q", side),
		}
	}
	if outside {
		return conditionFalse, Reason{
			Code: ReasonVersionOutOfRange,
			Message: fmt.Sprintf("install version %q is outside the %s endpoint %q (boundary %s)",
				version, side, boundary, boundaryWord),
		}
	}
	return conditionTrue, Reason{}
}
