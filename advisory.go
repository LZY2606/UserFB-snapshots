/*
Copyright (c) the purl authors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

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
	"fmt"
	"reflect"
	"sort"
	"strings"
)

// This file implements the offline release-check advisory evaluation entry
// point. It matches installation manifest records against team-reviewed
// vulnerability advisories using the parsed package-url components:
//
//   - The package identity is the normalized (Type, Namespace, Name) triple.
//     Version and Subpath are intentionally not part of the identity key: the
//     same package distributed through different channels or installed at
//     different versions is still the same package family.
//   - Channel, architecture and any other discriminator are only constrained
//     through the qualifier conditions explicitly listed by a rule. Qualifier
//     order is irrelevant because every PURL is parsed with [FromString] and
//     normalized through [PackageURL.Normalize] and the existing qualifier
//     handling.
//   - Each rule carries a stable number, an optional two-ended version window
//     (each end states whether the bound is included; an empty end is open),
//     an optional per-rule "fixed from" version and explicit qualifier
//     conditions. All applicability conditions are combined with AND using
//     three-valued logic: a known mismatch makes the rule out of scope, all
//     conditions confirmed matching make it a hit, and no mismatch but missing
//     data leaves the rule unknown.
//   - Version ordering is never performed as a string comparison inside the
//     library. The caller registers named [VersionComparator] strategies and
//     each rule references one by name. An unregistered strategy, an
//     incomparable version pair or missing comparison input yields an unknown
//     judgment with a stable reason code instead of a guessed ordering.

// Identity is the normalized package identity key used to associate an
// installation record with advisories. Version and Subpath are not included.
type Identity struct {
	Type      string `json:"type"`
	Namespace string `json:"namespace"`
	Name      string `json:"name"`
}

// PackageIdentity returns the normalized identity of p. PackageURL values
// produced by [FromString] have already been normalized; callers building a
// [PackageURL] literal should call [PackageURL.Normalize] first.
func PackageIdentity(p PackageURL) Identity {
	return Identity{Type: p.Type, Namespace: p.Namespace, Name: p.Name}
}

// InstallRecord is one row of the offline installation manifest. PURL is the
// package-url recorded for the installation; Ref is an optional caller-side
// row label that is carried into the result for correlation.
type InstallRecord struct {
	Ref  string `json:"ref,omitempty"`
	PURL string `json:"purl"`
}

// Advisory is one team-reviewed vulnerability notice. Its PURL identifies the
// affected package family through its normalized type, namespace and name.
// The advisory number ID is the stable notice identifier used for output
// ordering and deduplication.
type Advisory struct {
	ID    string `json:"id"`
	PURL  string `json:"purl"`
	Rules []Rule `json:"rules"`
}

// EndpointBound is one end of a rule's version window. A nil pointer or an
// empty Version means that end is open (unbounded). Inclusive states whether
// the bound version itself belongs to the window: true means the bound is
// included (">=" for a lower end, "<=" for an upper end), false means it is
// excluded (">" or "<").
type EndpointBound struct {
	Version   string `json:"version"`
	Inclusive bool   `json:"inclusive"`
}

// QualifierCondition is one explicitly listed qualifier applicability
// condition. The installation PURL must carry a qualifier with Key whose
// normalized value equals Value for the condition to be confirmed. A missing
// key is a data gap (unknown), while a present but different value is a known
// mismatch (out of scope).
type QualifierCondition struct {
	Key   string `json:"key"`
	Value string `json:"value"`
}

// Rule is a stable-numbered applicability rule inside an [Advisory].
//
// Number is the stable rule identifier within the advisory and is used for
// sorting and duplicate detection. Strategy names the caller-registered
// [VersionComparator] used for every version comparison in this rule. Lower
// and Upper define the version window; either may be nil for an open end.
// FixedFrom optionally marks the version from which this rule is fixed:
// installations at or above FixedFrom (under Strategy) are no longer affected
// by THIS rule only; other rules of the same advisory are evaluated
// independently. Qualifiers lists the explicit AND qualifier conditions
// (channel, architecture, ...). Note is free-form reviewed content carried
// along for traceability.
type Rule struct {
	Number     string               `json:"number"`
	Strategy   string               `json:"strategy,omitempty"`
	Lower      *EndpointBound       `json:"lower,omitempty"`
	Upper      *EndpointBound       `json:"upper,omitempty"`
	FixedFrom  string               `json:"fixed_from,omitempty"`
	Qualifiers []QualifierCondition `json:"qualifiers,omitempty"`
	Note       string               `json:"note,omitempty"`
}

// VersionComparator compares two version strings using a caller-supplied
// strategy. It returns -1 when a < b, 0 when a == b and 1 when a > b. A
// non-nil error means the pair cannot be compared under this strategy; the
// evaluation then records an unknown reason and never falls back to string
// ordering.
type VersionComparator func(a, b string) (int, error)

// Comparators is a registry of named version comparison strategies supplied by
// the caller. A nil *Comparators behaves like an empty registry, so every
// version-dependent rule is reported unknown with the
// [ReasonComparatorUnregistered] reason.
type Comparators struct {
	strategies map[string]VersionComparator
}

// NewComparators creates an empty comparator registry.
func NewComparators() *Comparators {
	return &Comparators{strategies: make(map[string]VersionComparator)}
}

// Register adds (or replaces) the named strategy and returns the registry for
// chaining. A nil comparator is treated as "not registered" at evaluation
// time.
func (c *Comparators) Register(name string, cmp VersionComparator) *Comparators {
	if c == nil {
		return nil
	}
	if c.strategies == nil {
		c.strategies = make(map[string]VersionComparator)
	}
	c.strategies[name] = cmp
	return c
}

// Lookup returns the strategy registered under name.
func (c *Comparators) Lookup(name string) (VersionComparator, bool) {
	if c == nil || c.strategies == nil {
		return nil, false
	}
	cmp, ok := c.strategies[name]
	return cmp, ok
}

// RuleVerdict is the three-valued judgment of a single rule for one
// installation record.
type RuleVerdict string

const (
	// RuleHit means every applicable condition was confirmed and matched.
	RuleHit RuleVerdict = "hit"
	// RuleUnknown means no condition was known to mismatch, but one or more
	// required data items were missing or could not be compared.
	RuleUnknown RuleVerdict = "unknown"
	// RuleOutOfScope means at least one condition was known not to hold.
	RuleOutOfScope RuleVerdict = "out_of_scope"
)

// AdvisoryVerdict is the aggregated judgment of one advisory for one record.
// Aggregation priority is hit > unknown > out_of_scope.
type AdvisoryVerdict string

const (
	AdvisoryHit        AdvisoryVerdict = "hit"
	AdvisoryUnknown    AdvisoryVerdict = "unknown"
	AdvisoryOutOfScope AdvisoryVerdict = "out_of_scope"
)

// RecordStatus is the overall status of one installation record.
type RecordStatus string

const (
	// RecordHit means at least one matching advisory has a confirmed hit rule.
	RecordHit RecordStatus = "hit"
	// RecordUnknown means no advisory hit but at least one advisory has an
	// information gap.
	RecordUnknown RecordStatus = "unknown"
	// RecordOutOfScope means every identity-matching advisory is fully out of
	// scope for this record.
	RecordOutOfScope RecordStatus = "out_of_scope"
	// RecordNoAdvisoryData means no advisory shares the normalized identity.
	// This is an explicit data-coverage status: it must never be interpreted
	// as proof that the installed package is safe.
	RecordNoAdvisoryData RecordStatus = "no_advisory_data"
	// RecordInvalidPURL means the installation PURL could not be parsed.
	RecordInvalidPURL RecordStatus = "invalid_purl"
)

// ReasonCode is a stable machine-readable rationale code attached to rule
// judgments and result summaries. Callers may switch on these codes instead of
// parsing human-readable Reason strings.
type ReasonCode string

const (
	// ReasonMatched is the code for a fully confirmed rule hit.
	ReasonMatched ReasonCode = "matched"
	// ReasonQualifierMismatch means an explicitly listed qualifier is present
	// with a different value: a known mismatch.
	ReasonQualifierMismatch ReasonCode = "qualifier_mismatch"
	// ReasonQualifierMissing means an explicitly listed qualifier key is absent
	// from the installation PURL: a missing datum.
	ReasonQualifierMissing ReasonCode = "qualifier_missing"
	// ReasonEndpointMismatch means the installed version is outside a rule
	// endpoint window (or on an excluded bound).
	ReasonEndpointMismatch ReasonCode = "endpoint_mismatch"
	// ReasonFixed means the installed version is at or beyond the rule's
	// per-rule fix point, so the rule no longer applies.
	ReasonFixed ReasonCode = "fixed"
	// ReasonComparatorUnregistered means the rule references a strategy name
	// that the caller did not register.
	ReasonComparatorUnregistered ReasonCode = "comparator_not_registered"
	// ReasonVersionUncomparable means the registered comparator returned an
	// error for the version pair.
	ReasonVersionUncomparable ReasonCode = "version_uncomparable"
	// ReasonVersionMissing means the installation record has no version while
	// the rule needs a version comparison.
	ReasonVersionMissing ReasonCode = "version_missing"
	// ReasonNoAdvisoryData is the code for the dedicated no-coverage status.
	ReasonNoAdvisoryData ReasonCode = "no_advisory_data"
	// ReasonInvalidPURL is the code for an installation record whose PURL
	// could not be parsed.
	ReasonInvalidPURL ReasonCode = "invalid_purl"
)

// RuleJudgment is the evaluated outcome of one rule for one installation
// record, including the effective rationale.
type RuleJudgment struct {
	Number  string      `json:"number"`
	Verdict RuleVerdict `json:"verdict"`
	Code    ReasonCode  `json:"code"`
	Reason  string      `json:"reason"`
}

// AdvisoryAssessment is the judgment of one advisory for one installation
// record. Rules contains every evaluated rule sorted by stable rule number;
// callers that only need actionable items can filter for RuleHit and
// RuleUnknown, which are exactly the rule numbers the specification requires
// to be retained. Reason is the deterministic, rule-ordered effective
// rationale for the aggregated verdict.
type AdvisoryAssessment struct {
	AdvisoryID string          `json:"advisory_id"`
	Verdict    AdvisoryVerdict `json:"verdict"`
	Rules      []RuleJudgment  `json:"rules"`
	Reason     string          `json:"reason"`
}

// RecordAssessment is the complete result for one installation record.
// Advisories is sorted by stable advisory number and contains exactly one
// entry per identity-matching advisory. When Status is
// RecordNoAdvisoryData, Advisories is empty and Reason carries the explicit
// non-safety disclaimer.
type RecordAssessment struct {
	Index         int          `json:"index"`
	Ref           string       `json:"ref,omitempty"`
	PURL          string       `json:"purl"`
	CanonicalPURL string       `json:"canonical_purl,omitempty"`
	Identity      Identity     `json:"identity"`
	Status        RecordStatus `json:"status"`
	// Code is the stable machine-readable code for a terminal record status
	// (currently ReasonNoAdvisoryData or ReasonInvalidPURL). For records with
	// matching advisories the detailed codes live on each RuleJudgment.
	Code       ReasonCode           `json:"code,omitempty"`
	Advisories []AdvisoryAssessment `json:"advisories"`
	Reason     string               `json:"reason,omitempty"`
}

// AdvisoryDataError reports problems found in the advisory data before any
// installation record is processed. Problems contains one stable message per
// detected issue (for example a reused rule number with conflicting content),
// sorted so that the report is independent of input ordering.
type AdvisoryDataError struct {
	Problems []string
}

// Error implements the error interface.
func (e *AdvisoryDataError) Error() string {
	if e == nil || len(e.Problems) == 0 {
		return "invalid advisory data"
	}
	return "invalid advisory data:\n  - " + strings.Join(e.Problems, "\n  - ")
}

// Assess evaluates every installation record against the given advisories
// using the caller-supplied comparator registry.
//
// Advisory data is validated and deduplicated first: malformed advisory PURLs,
// empty stable identifiers and same-number rule conflicts are reported as an
// [AdvisoryDataError] and Assess returns nil results without processing any
// installation record. Duplicate rule entries with the same stable number and
// equal content (qualifier conditions compared order-independently) are
// collapsed to one; the same advisory appearing more than once with equal
// content is likewise returned once.
//
// Results are returned in installation input order. Within each record the
// matching advisory assessments are sorted by stable advisory number and their
// rule judgments by stable rule number.
func Assess(records []InstallRecord, advisories []Advisory, comparators *Comparators) ([]RecordAssessment, error) {
	byIdentity, err := prepareAdvisories(advisories)
	if err != nil {
		return nil, err
	}

	results := make([]RecordAssessment, 0, len(records))
	for i, record := range records {
		results = append(results, assessRecord(i, record, byIdentity, comparators))
	}
	return results, nil
}

// preparedAdvisory pairs a validated advisory with its parsed identity.
type preparedAdvisory struct {
	advisory Advisory
	identity Identity
}

// prepareAdvisories parses and validates all advisory data, collapses exact
// duplicates and builds the identity lookup table. It collects every problem
// it finds and returns a single [AdvisoryDataError] when any exist.
func prepareAdvisories(advisories []Advisory) (map[Identity][]Advisory, error) {
	problems := make([]string, 0)

	// advisoriesByID keeps the first occurrence of each stable advisory ID;
	// advisoryOrder preserves first-seen order for deterministic grouping.
	advisoriesByID := make(map[string]preparedAdvisory)
	advisoryOrder := make([]string, 0, len(advisories))

	for _, advisory := range advisories {
		if strings.TrimSpace(advisory.ID) == "" {
			problems = append(problems, "advisory is missing its stable id")
			continue
		}

		parsed, err := FromString(advisory.PURL)
		if err != nil {
			problems = append(problems, fmt.Sprintf("advisory %q has invalid purl %q: %v", advisory.ID, advisory.PURL, err))
			continue
		}
		identity := PackageIdentity(parsed)

		rules, ruleProblems := prepareRules(advisory.ID, advisory.Rules)
		problems = append(problems, ruleProblems...)

		normalized := Advisory{ID: advisory.ID, PURL: advisory.PURL, Rules: rules}
		if existing, ok := advisoriesByID[advisory.ID]; ok {
			if !advisoryContentEqual(existing.advisory, normalized) {
				problems = append(problems, fmt.Sprintf("advisory %q: stable advisory id reused with conflicting content", advisory.ID))
			}
			// Equal duplicate notice: keep the first copy so the advisory is
			// returned exactly once.
			continue
		}
		advisoriesByID[advisory.ID] = preparedAdvisory{advisory: normalized, identity: identity}
		advisoryOrder = append(advisoryOrder, advisory.ID)
	}

	if len(problems) > 0 {
		sort.Strings(problems)
		return nil, &AdvisoryDataError{Problems: problems}
	}

	byIdentity := make(map[Identity][]Advisory)
	for _, id := range advisoryOrder {
		prepared := advisoriesByID[id]
		byIdentity[prepared.identity] = append(byIdentity[prepared.identity], prepared.advisory)
	}
	for identity := range byIdentity {
		group := byIdentity[identity]
		sort.Slice(group, func(i, j int) bool { return group[i].ID < group[j].ID })
		byIdentity[identity] = group
	}
	return byIdentity, nil
}

// prepareRules normalizes rule qualifier keys, treats empty endpoint versions
// as open ends and deduplicates rules by stable number. Same-number rules with
// equal canonical content collapse to one; same-number rules with different
// content produce a data-error problem.
func prepareRules(advisoryID string, rules []Rule) ([]Rule, []string) {
	problems := make([]string, 0)
	seen := make(map[string]Rule)
	out := make([]Rule, 0, len(rules))

	for _, rule := range rules {
		if strings.TrimSpace(rule.Number) == "" {
			problems = append(problems, fmt.Sprintf("advisory %q: a rule is missing its stable number", advisoryID))
			continue
		}

		rule.Qualifiers = normalizeQualifierConditions(rule.Qualifiers, advisoryID, rule.Number, &problems)
		if rule.Lower != nil && strings.TrimSpace(rule.Lower.Version) == "" {
			rule.Lower = nil
		}
		if rule.Upper != nil && strings.TrimSpace(rule.Upper.Version) == "" {
			rule.Upper = nil
		}

		if existing, ok := seen[rule.Number]; ok {
			if rulesContentEqual(existing, rule) {
				// Exact same-number/same-content duplicate: keep one copy.
				continue
			}
			problems = append(problems, fmt.Sprintf("advisory %q: rule number %q reused with conflicting content", advisoryID, rule.Number))
			continue
		}
		seen[rule.Number] = rule
		out = append(out, rule)
	}

	return out, problems
}

func normalizeQualifierConditions(conditions []QualifierCondition, advisoryID, ruleNumber string, problems *[]string) []QualifierCondition {
	if len(conditions) == 0 {
		return nil
	}
	normalized := make([]QualifierCondition, 0, len(conditions))
	for _, condition := range conditions {
		key := toLowerASCII(strings.TrimSpace(condition.Key))
		if !validQualifierKey(key) {
			*problems = append(*problems, fmt.Sprintf("advisory %q rule %q: invalid qualifier key %q", advisoryID, ruleNumber, condition.Key))
			continue
		}
		normalized = append(normalized, QualifierCondition{Key: key, Value: condition.Value})
	}
	// Canonical order makes evaluation order, the first reported rationale and
	// duplicate-content comparison independent of how the reviewed data listed
	// the conditions (the same order-independence guarantee as normalized PURL
	// qualifiers).
	sort.Slice(normalized, func(i, j int) bool {
		if normalized[i].Key != normalized[j].Key {
			return normalized[i].Key < normalized[j].Key
		}
		return normalized[i].Value < normalized[j].Value
	})
	return normalized
}

// canonicalRule returns a copy of rule whose qualifier conditions are sorted
// by key then value, so duplicate-content comparisons are independent of the
// order in which conditions were authored.
func canonicalRule(rule Rule) Rule {
	cp := rule
	cp.Qualifiers = append([]QualifierCondition(nil), rule.Qualifiers...)
	sort.Slice(cp.Qualifiers, func(i, j int) bool {
		if cp.Qualifiers[i].Key != cp.Qualifiers[j].Key {
			return cp.Qualifiers[i].Key < cp.Qualifiers[j].Key
		}
		return cp.Qualifiers[i].Value < cp.Qualifiers[j].Value
	})
	return cp
}

func rulesContentEqual(a, b Rule) bool {
	return reflect.DeepEqual(canonicalRule(a), canonicalRule(b))
}

func advisoryContentEqual(a, b Advisory) bool {
	if a.ID != b.ID || a.PURL != b.PURL || len(a.Rules) != len(b.Rules) {
		return false
	}
	aRules := make([]Rule, len(a.Rules))
	bRules := make([]Rule, len(b.Rules))
	for i, rule := range a.Rules {
		aRules[i] = canonicalRule(rule)
	}
	for i, rule := range b.Rules {
		bRules[i] = canonicalRule(rule)
	}
	sort.Slice(aRules, func(i, j int) bool { return aRules[i].Number < aRules[j].Number })
	sort.Slice(bRules, func(i, j int) bool { return bRules[i].Number < bRules[j].Number })
	for i := range aRules {
		if !rulesContentEqual(aRules[i], bRules[i]) {
			return false
		}
	}
	return true
}

// assessRecord evaluates one installation record against the advisories sharing
// its normalized identity.
func assessRecord(index int, record InstallRecord, byIdentity map[Identity][]Advisory, comparators *Comparators) RecordAssessment {
	result := RecordAssessment{
		Index:      index,
		Ref:        record.Ref,
		PURL:       record.PURL,
		Advisories: make([]AdvisoryAssessment, 0),
	}

	parsed, err := FromString(record.PURL)
	if err != nil {
		result.Identity = Identity{}
		result.Status = RecordInvalidPURL
		result.Code = ReasonInvalidPURL
		result.Reason = fmt.Sprintf("installation purl %q cannot be parsed: %v", record.PURL, err)
		return result
	}

	identity := PackageIdentity(parsed)
	result.Identity = identity
	result.CanonicalPURL = parsed.ToString()

	advisories := byIdentity[identity]
	if len(advisories) == 0 {
		result.Status = RecordNoAdvisoryData
		result.Code = ReasonNoAdvisoryData
		result.Reason = fmt.Sprintf(
			"no advisory data for package identity type=%q namespace=%q name=%q; "+
				"this means no reviewed notice covers this identity, and absence of advisory data is not a safety assessment and must not be used to assert the package is safe",
			identity.Type, identity.Namespace, identity.Name)
		return result
	}

	for _, advisory := range advisories {
		result.Advisories = append(result.Advisories, assessAdvisory(advisory, parsed, comparators))
	}
	sort.Slice(result.Advisories, func(i, j int) bool {
		return result.Advisories[i].AdvisoryID < result.Advisories[j].AdvisoryID
	})

	result.Status = aggregateRecordStatus(result.Advisories)
	return result
}

// aggregateRecordStatus applies the cross-advisory priority hit > unknown >
// out_of_scope.
func aggregateRecordStatus(advisories []AdvisoryAssessment) RecordStatus {
	for _, assessment := range advisories {
		if assessment.Verdict == AdvisoryHit {
			return RecordHit
		}
	}
	for _, assessment := range advisories {
		if assessment.Verdict == AdvisoryUnknown {
			return RecordUnknown
		}
	}
	return RecordOutOfScope
}

// assessAdvisory evaluates every rule of one advisory for the record and
// aggregates the rule verdicts with priority hit > unknown > out_of_scope.
func assessAdvisory(advisory Advisory, purl PackageURL, comparators *Comparators) AdvisoryAssessment {
	qualifiers := purl.Qualifiers.Map()

	judgments := make([]RuleJudgment, 0, len(advisory.Rules))
	for _, rule := range advisory.Rules {
		judgments = append(judgments, assessRule(rule, purl.Version, qualifiers, comparators))
	}
	sort.Slice(judgments, func(i, j int) bool { return judgments[i].Number < judgments[j].Number })

	assessment := AdvisoryAssessment{
		AdvisoryID: advisory.ID,
		Rules:      judgments,
		Reason:     joinRuleRationales(judgments),
	}

	switch {
	case hasRuleVerdict(judgments, RuleHit):
		assessment.Verdict = AdvisoryHit
	case hasRuleVerdict(judgments, RuleUnknown):
		assessment.Verdict = AdvisoryUnknown
	default:
		assessment.Verdict = AdvisoryOutOfScope
	}
	return assessment
}

func hasRuleVerdict(judgments []RuleJudgment, want RuleVerdict) bool {
	for _, judgment := range judgments {
		if judgment.Verdict == want {
			return true
		}
	}
	return false
}

// joinRuleRationales renders the sorted per-rule judgments as the effective
// advisory rationale. Each segment is stable and self-contained:
// "<rule number> <verdict>/<code>: <reason>".
func joinRuleRationales(judgments []RuleJudgment) string {
	parts := make([]string, 0, len(judgments))
	for _, judgment := range judgments {
		parts = append(parts, fmt.Sprintf("%s %s/%s: %s", judgment.Number, judgment.Verdict, judgment.Code, judgment.Reason))
	}
	return strings.Join(parts, "; ")
}

// assessRule evaluates a single rule with AND semantics over its conditions
// and three-valued outcomes. A known mismatch takes precedence over missing
// data in the returned rationale (the rule is out of scope either way), while
// the first missing datum is reported as the unknown reason when nothing is
// known to mismatch.
func assessRule(rule Rule, installVersion string, qualifiers map[string]string, comparators *Comparators) RuleJudgment {
	judgment := RuleJudgment{Number: rule.Number}

	var mismatch *RuleJudgment
	var unknown *RuleJudgment

	noteMismatch := func(code ReasonCode, reason string) {
		if mismatch == nil {
			m := RuleJudgment{Number: rule.Number, Verdict: RuleOutOfScope, Code: code, Reason: reason}
			mismatch = &m
		}
	}
	noteUnknown := func(code ReasonCode, reason string) {
		if unknown == nil {
			u := RuleJudgment{Number: rule.Number, Verdict: RuleUnknown, Code: code, Reason: reason}
			unknown = &u
		}
	}

	// Qualifier conditions first: they are exact equality constraints on the
	// normalized qualifier map, independent of qualifier ordering.
	for _, condition := range rule.Qualifiers {
		actual, present := qualifiers[condition.Key]
		switch {
		case !present:
			noteUnknown(ReasonQualifierMissing,
				fmt.Sprintf("required qualifier %q=%q is absent from the installation purl", condition.Key, condition.Value))
		case actual != condition.Value:
			noteMismatch(ReasonQualifierMismatch,
				fmt.Sprintf("qualifier %q is %q but rule requires %q", condition.Key, actual, condition.Value))
		}
	}

	// Version window endpoints and the optional per-rule fix point all use the
	// strategy referenced by this rule. No version ordering is computed with
	// plain string comparison anywhere in this function.
	needsVersionComparison := rule.Lower != nil || rule.Upper != nil || rule.FixedFrom != ""
	if needsVersionComparison {
		comparator, registered := comparators.Lookup(rule.Strategy)
		switch {
		case !registered || comparator == nil:
			noteUnknown(ReasonComparatorUnregistered,
				fmt.Sprintf("rule references version strategy %q which is not registered by the caller", rule.Strategy))
		case installVersion == "":
			noteUnknown(ReasonVersionMissing,
				fmt.Sprintf("installation record has no version; strategy %q cannot evaluate the rule version conditions", rule.Strategy))
		default:
			if rule.Lower != nil {
				cmp, err := comparator(installVersion, rule.Lower.Version)
				switch {
				case err != nil:
					noteUnknown(ReasonVersionUncomparable,
						fmt.Sprintf("strategy %q cannot compare installed version %q with lower endpoint %q: %v", rule.Strategy, installVersion, rule.Lower.Version, err))
				case !endpointSatisfied(cmp, rule.Lower.Inclusive, false):
					noteMismatch(ReasonEndpointMismatch,
						fmt.Sprintf("version %q is outside the lower endpoint %s %q under strategy %q",
							installVersion, boundInclusionWord(rule.Lower.Inclusive), rule.Lower.Version, rule.Strategy))
				}
			}

			if rule.Upper != nil {
				cmp, err := comparator(installVersion, rule.Upper.Version)
				switch {
				case err != nil:
					noteUnknown(ReasonVersionUncomparable,
						fmt.Sprintf("strategy %q cannot compare installed version %q with upper endpoint %q: %v", rule.Strategy, installVersion, rule.Upper.Version, err))
				case !endpointSatisfied(cmp, rule.Upper.Inclusive, true):
					noteMismatch(ReasonEndpointMismatch,
						fmt.Sprintf("version %q is outside the upper endpoint %s %q under strategy %q",
							installVersion, boundInclusionWord(rule.Upper.Inclusive), rule.Upper.Version, rule.Strategy))
				}
			}

			if rule.FixedFrom != "" {
				cmp, err := comparator(installVersion, rule.FixedFrom)
				switch {
				case err != nil:
					noteUnknown(ReasonVersionUncomparable,
						fmt.Sprintf("strategy %q cannot compare installed version %q with fix point %q: %v", rule.Strategy, installVersion, rule.FixedFrom, err))
				case cmp >= 0:
					// At the fix point and beyond, this rule alone no longer
					// affects the installation.
					noteMismatch(ReasonFixed,
						fmt.Sprintf("version %q is at or after the per-rule fix point %q under strategy %q; rule %s no longer applies",
							installVersion, rule.FixedFrom, rule.Strategy, rule.Number))
				}
			}
		}
	}

	if mismatch != nil {
		return *mismatch
	}
	if unknown != nil {
		return *unknown
	}

	judgment.Verdict = RuleHit
	judgment.Code = ReasonMatched
	judgment.Reason = describeMatchedRule(rule, installVersion, qualifiers)
	return judgment
}

// endpointSatisfied reports whether a comparison result cmp of
// (installed, bound) satisfies an endpoint. For a lower endpoint the window
// requires installed >= bound (inclusive) or installed > bound (exclusive);
// for an upper endpoint it requires installed <= bound (inclusive) or
// installed < bound (exclusive).
func endpointSatisfied(cmp int, inclusive, upper bool) bool {
	if upper {
		if inclusive {
			return cmp <= 0
		}
		return cmp < 0
	}
	if inclusive {
		return cmp >= 0
	}
	return cmp > 0
}

func boundInclusionWord(inclusive bool) string {
	if inclusive {
		return "(included)"
	}
	return "(excluded)"
}

// describeMatchedRule builds the positive rationale for a fully confirmed
// rule hit.
func describeMatchedRule(rule Rule, installVersion string, qualifiers map[string]string) string {
	var b strings.Builder
	if installVersion != "" {
		b.WriteString(fmt.Sprintf("version %q", installVersion))
	} else {
		b.WriteString("record has no version")
	}
	if rule.Lower != nil || rule.Upper != nil {
		b.WriteString(" lies in the rule window ")
		b.WriteString(describeWindow(rule))
		b.WriteString(fmt.Sprintf(" under strategy %q", rule.Strategy))
	}
	if len(rule.Qualifiers) > 0 {
		b.WriteString("; qualifier conditions matched: ")
		parts := make([]string, 0, len(rule.Qualifiers))
		for _, condition := range rule.Qualifiers {
			actual := qualifiers[condition.Key]
			parts = append(parts, fmt.Sprintf("%s=%q (required %q)", condition.Key, actual, condition.Value))
		}
		b.WriteString(strings.Join(parts, ", "))
	}
	if rule.FixedFrom != "" {
		b.WriteString(fmt.Sprintf("; below the per-rule fix point %q", rule.FixedFrom))
	}
	if b.Len() == 0 {
		b.WriteString("rule has no constraining conditions and matches the package identity")
	}
	return b.String()
}

// describeWindow renders the version window with explicit inclusion markers,
// e.g. "[1.0.0, 2.0.0)" for an inclusive lower bound and exclusive upper.
func describeWindow(rule Rule) string {
	lowerBracket := "["
	lowerVersion := "-∞"
	if rule.Lower != nil {
		if !rule.Lower.Inclusive {
			lowerBracket = "("
		}
		lowerVersion = rule.Lower.Version
	}
	upperBracket := "]"
	upperVersion := "+∞"
	if rule.Upper != nil {
		if !rule.Upper.Inclusive {
			upperBracket = ")"
		}
		upperVersion = rule.Upper.Version
	}
	return lowerBracket + lowerVersion + ", " + upperVersion + upperBracket
}
