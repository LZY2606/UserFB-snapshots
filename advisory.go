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
	"sort"
	"strings"
)

// DeterminationStatus is the outcome of evaluating an installation record
// against a vulnerability advisory or one of its rules.
//
// The values are ordered from strongest to weakest evidence:
//
//   - StatusAffected is a confirmed hit: every condition applicable to the
//     installation was evaluated and matched.
//   - StatusUnknown means that no condition was known to fail, but at least one
//     condition could not be evaluated (a missing qualifier, a missing version,
//     an unavailable comparison strategy, or an incomparable version).
//   - StatusNotAffected means every applicable rule was out of scope: in every
//     rule at least one known condition did not match.
//   - StatusNoAdvisoryData is only used for a whole installation record that
//     has no matching advisory identity. It must not be read as an assertion
//     that the package is safe.
type DeterminationStatus string

const (
	// StatusAffected is a confirmed advisory hit.
	StatusAffected DeterminationStatus = "affected"
	// StatusUnknown records insufficient information: nothing was known to
	// fail, but at least one condition could not be evaluated.
	StatusUnknown DeterminationStatus = "unknown"
	// StatusNotAffected means every applicable rule was out of scope.
	StatusNotAffected DeterminationStatus = "not_affected"
	// StatusNoAdvisoryData means no advisory shares the installation's package
	// identity. It does not mean the package is safe.
	StatusNoAdvisoryData DeterminationStatus = "no_advisory_data"
)

// evidenceRank returns the aggregation rank of a status. Confirmed hits rank
// above insufficient information, which ranks above everything being out of
// scope. StatusNoAdvisoryData is intentionally not part of this ordering;
// it belongs to installations with no matching advisory at all.
func (s DeterminationStatus) evidenceRank() int {
	switch s {
	case StatusAffected:
		return 2
	case StatusUnknown:
		return 1
	case StatusNotAffected:
		return 0
	default:
		return -1
	}
}

// VersionBound is one endpoint of a rule's version range. An endpoint whose
// Version is empty is open (unbounded) and ignores Included. For a non-empty
// endpoint, Included reports whether the endpoint version itself is in range.
type VersionBound struct {
	Version  string `json:"version,omitempty"`
	Included bool   `json:"included,omitempty"`
}

func (b VersionBound) open() bool { return b.Version == "" }

// AdvisoryRule is one independently numbered applicability rule of an advisory.
//
// A rule applies when all of the following hold:
//
//   - the installation version is inside the optional [Lower, Upper] range,
//     honoring each endpoint's Included flag;
//   - every qualifier explicitly listed in Qualifiers has the exact required
//     value on the installation (qualifiers not listed in the rule are
//     irrelevant);
//   - the installation version precedes FixedIn, or FixedIn is empty. At or
//     after FixedIn the rule no longer applies, and only that rule is retired.
//
// Comparator names a registered version comparison strategy. The library never
// falls back to string ordering when that strategy is unavailable.
type AdvisoryRule struct {
	ID         string            `json:"id"`
	Comparator string            `json:"comparator,omitempty"`
	Lower      VersionBound      `json:"lower,omitempty"`
	Upper      VersionBound      `json:"upper,omitempty"`
	FixedIn    string            `json:"fixed_in,omitempty"`
	Qualifiers map[string]string `json:"qualifiers,omitempty"`
}

// Advisory is one team-reviewed vulnerability advisory for a package identity.
// PURL supplies the package identity; its version, qualifiers and subpath do
// not take part in identity matching. Rules are numbered stable IDs.
type Advisory struct {
	ID    string         `json:"id"`
	PURL  string         `json:"purl"`
	Rules []AdvisoryRule `json:"rules"`
}

// VersionComparator compares two version strings. It returns a negative value
// when a is before b, zero when they are equal, and a positive value when a is
// after b. An error means the versions cannot be compared by this strategy.
type VersionComparator func(a, b string) (int, error)

// VersionComparators is the caller-provided registry of comparison strategies.
// Rules refer to entries by name.
type VersionComparators map[string]VersionComparator

// RuleFinding is the evaluation of one rule for one installation record.
type RuleFinding struct {
	RuleID string              `json:"rule_id"`
	Status DeterminationStatus `json:"status"`
	Reason string              `json:"reason"`
}

// AdvisoryFinding is the single aggregated result for one advisory. RuleIDs
// retains every rule that actually hit or left an information gap; rules that
// were entirely out of scope are omitted from RuleIDs but remain visible in
// Rules for auditability.
type AdvisoryFinding struct {
	AdvisoryID string              `json:"advisory_id"`
	Status     DeterminationStatus `json:"status"`
	Reason     string              `json:"reason"`
	RuleIDs    []string            `json:"rule_ids"`
	Rules      []RuleFinding       `json:"rules"`
}

// InstallationFinding is the result for one installation record in input
// order. Advisories is sorted by stable advisory ID; RuleIDs and Rules inside
// each advisory are sorted by rule ID. Status is the strongest status across
// matching advisories, or StatusNoAdvisoryData when none match.
type InstallationFinding struct {
	PURL       string              `json:"purl"`
	Identity   string              `json:"identity"`
	Status     DeterminationStatus `json:"status"`
	Reason     string              `json:"reason"`
	Advisories []AdvisoryFinding   `json:"advisories"`
}

// AdvisoryDataError reports malformed or contradictory advisory data. It is
// returned before any installation record is processed.
type AdvisoryDataError struct {
	AdvisoryID string
	RuleID     string
	Detail     string
}

func (e *AdvisoryDataError) Error() string {
	switch {
	case e.RuleID != "":
		return fmt.Sprintf("advisory data error: advisory %q rule %q: %s", e.AdvisoryID, e.RuleID, e.Detail)
	case e.AdvisoryID != "":
		return fmt.Sprintf("advisory data error: advisory %q: %s", e.AdvisoryID, e.Detail)
	default:
		return "advisory data error: " + e.Detail
	}
}

// EvaluateAdvisories matches each installation purl with the advisories that
// share its normalized package identity (type, namespace and name) and
// evaluates every advisory rule for that installation.
//
// Inputs are offline data: installation purls and team-reviewed advisories.
// Both sides are parsed with FromString/Normalize, so qualifier order in the
// input purls does not matter. The caller supplies all version comparison
// strategies; rules only use the strategy they name.
//
// Installation results are returned in input order. Malformed or conflicting
// advisory data is reported before any installation is processed. A malformed
// installation purl also returns an error, with no partial result.
func EvaluateAdvisories(installations []string, advisories []Advisory, comparators VersionComparators) ([]InstallationFinding, error) {
	normalizedAdvisories, err := normalizeAdvisories(advisories)
	if err != nil {
		return nil, err
	}

	results := make([]InstallationFinding, 0, len(installations))
	for i, raw := range installations {
		pkg, err := FromString(raw)
		if err != nil {
			return nil, fmt.Errorf("installation %d (%q): %w", i, raw, err)
		}
		identity := identityOf(pkg)

		findings := make([]AdvisoryFinding, 0, len(normalizedAdvisories))
		for _, advisory := range normalizedAdvisories {
			if advisory.identity.key() != identity.key() {
				continue
			}
			findings = append(findings, evaluateAdvisory(advisory, pkg, comparators))
		}

		result := InstallationFinding{
			PURL:       raw,
			Identity:   canonicalIdentity(pkg),
			Advisories: findings,
		}
		if len(findings) == 0 {
			result.Status = StatusNoAdvisoryData
			result.Reason = fmt.Sprintf("no advisory data for %q; this is not an assertion that the package is safe", result.Identity)
		} else {
			result.Status = aggregateAdvisoryStatus(findings)
			result.Reason = installationReason(result.Status, findings)
		}
		results = append(results, result)
	}
	return results, nil
}

// purlIdentity is the package key used for advisory matching. Version and
// subpath are deliberately absent.
type purlIdentity struct {
	typ       string
	namespace string
	name      string
}

func identityOf(p PackageURL) purlIdentity {
	return purlIdentity{typ: p.Type, namespace: p.Namespace, name: p.Name}
}

func (id purlIdentity) key() string {
	return id.typ + "\x00" + id.namespace + "\x00" + id.name
}

func canonicalIdentity(p PackageURL) string {
	p.Version = ""
	p.Subpath = ""
	p.Qualifiers = nil
	return p.ToString()
}

// normalizedAdvisory is the deterministic, validated form of a caller-provided
// advisory.
type normalizedAdvisory struct {
	id       string
	identity purlIdentity
	rules    []AdvisoryRule
}

func normalizeAdvisories(advisories []Advisory) ([]normalizedAdvisory, error) {
	byID := make(map[string]normalizedAdvisory, len(advisories))
	for _, advisory := range advisories {
		if advisory.ID == "" {
			return nil, &AdvisoryDataError{Detail: "advisory is missing a stable ID"}
		}
		pkg, err := FromString(advisory.PURL)
		if err != nil {
			return nil, &AdvisoryDataError{AdvisoryID: advisory.ID, Detail: fmt.Sprintf("invalid advisory purl %q: %v", advisory.PURL, err)}
		}

		rules, err := normalizeRules(advisory.ID, advisory.Rules)
		if err != nil {
			return nil, err
		}
		candidate := normalizedAdvisory{
			id:       advisory.ID,
			identity: identityOf(pkg),
			rules:    rules,
		}

		if existing, ok := byID[advisory.ID]; ok {
			if existing.fingerprint() != candidate.fingerprint() {
				return nil, &AdvisoryDataError{AdvisoryID: advisory.ID, Detail: "the same stable advisory ID has conflicting package identity or rules"}
			}
			// An identical advisory supplied more than once is still returned once.
			continue
		}
		byID[advisory.ID] = candidate
	}

	normalized := make([]normalizedAdvisory, 0, len(byID))
	for _, advisory := range byID {
		normalized = append(normalized, advisory)
	}
	sort.Slice(normalized, func(i, j int) bool { return normalized[i].id < normalized[j].id })
	return normalized, nil
}

func (a normalizedAdvisory) fingerprint() string {
	var b strings.Builder
	b.WriteString(a.identity.key())
	for _, rule := range a.rules {
		b.WriteByte('\n')
		b.WriteString(ruleFingerprint(rule))
	}
	return b.String()
}

// normalizeRules validates and de-duplicates rules by stable ID. Rules with the
// same ID and identical normalized content are kept once; a rule ID reused with
// different content is an advisory data error, independent of input order.
func normalizeRules(advisoryID string, rules []AdvisoryRule) ([]AdvisoryRule, error) {
	seen := make(map[string]string, len(rules))
	normalized := make([]AdvisoryRule, 0, len(rules))
	for _, rule := range rules {
		rule, err := normalizeRule(advisoryID, rule)
		if err != nil {
			return nil, err
		}
		fingerprint := ruleFingerprint(rule)
		if previous, ok := seen[rule.ID]; ok {
			if previous != fingerprint {
				return nil, &AdvisoryDataError{AdvisoryID: advisoryID, RuleID: rule.ID, Detail: "the same stable rule ID has conflicting content"}
			}
			continue
		}
		seen[rule.ID] = fingerprint
		normalized = append(normalized, rule)
	}
	sort.Slice(normalized, func(i, j int) bool { return normalized[i].ID < normalized[j].ID })
	return normalized, nil
}

func normalizeRule(advisoryID string, rule AdvisoryRule) (AdvisoryRule, error) {
	if rule.ID == "" {
		return AdvisoryRule{}, &AdvisoryDataError{AdvisoryID: advisoryID, Detail: "a rule is missing a stable ID"}
	}
	if rule.Qualifiers != nil {
		quals := make(map[string]string, len(rule.Qualifiers))
		for key, value := range rule.Qualifiers {
			normalizedKey := toLowerASCII(key)
			if !validQualifierKey(normalizedKey) {
				return AdvisoryRule{}, &AdvisoryDataError{AdvisoryID: advisoryID, RuleID: rule.ID, Detail: fmt.Sprintf("invalid qualifier key %q", key)}
			}
			if value == "" {
				return AdvisoryRule{}, &AdvisoryDataError{AdvisoryID: advisoryID, RuleID: rule.ID, Detail: fmt.Sprintf("qualifier %q has an empty required value", normalizedKey)}
			}
			if previous, ok := quals[normalizedKey]; ok && previous != value {
				return AdvisoryRule{}, &AdvisoryDataError{AdvisoryID: advisoryID, RuleID: rule.ID, Detail: fmt.Sprintf("qualifier %q has conflicting required values", normalizedKey)}
			}
			quals[normalizedKey] = value
		}
		rule.Qualifiers = quals
	}
	return rule, nil
}

func ruleFingerprint(rule AdvisoryRule) string {
	var b strings.Builder
	b.WriteString("id=")
	b.WriteString(rule.ID)
	b.WriteString("\x00cmp=")
	b.WriteString(rule.Comparator)
	b.WriteString("\x00lower=")
	b.WriteString(boundFingerprint(rule.Lower))
	b.WriteString("\x00upper=")
	b.WriteString(boundFingerprint(rule.Upper))
	b.WriteString("\x00fixed=")
	b.WriteString(rule.FixedIn)
	b.WriteString("\x00quals=")
	keys := make([]string, 0, len(rule.Qualifiers))
	for key := range rule.Qualifiers {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	for _, key := range keys {
		b.WriteString(key)
		b.WriteByte('=')
		b.WriteString(rule.Qualifiers[key])
		b.WriteByte('\x00')
	}
	return b.String()
}

func boundFingerprint(bound VersionBound) string {
	if bound.open() {
		return "open"
	}
	return fmt.Sprintf("%s:%t", bound.Version, bound.Included)
}

func evaluateAdvisory(advisory normalizedAdvisory, pkg PackageURL, comparators VersionComparators) AdvisoryFinding {
	pkgQualifiers := pkg.Qualifiers.Map()
	findings := make([]RuleFinding, 0, len(advisory.rules))
	for _, rule := range advisory.rules {
		findings = append(findings, evaluateRule(rule, pkg.Version, pkgQualifiers, comparators))
	}

	finding := AdvisoryFinding{
		AdvisoryID: advisory.id,
		Rules:      findings,
	}
	if len(findings) == 0 {
		finding.Status = StatusUnknown
		finding.Reason = fmt.Sprintf("advisory %s has no rules; insufficient information", advisory.id)
		finding.RuleIDs = []string{}
		return finding
	}

	finding.Status = aggregateRuleStatus(findings)
	// Every rule that actually hit or left an information gap is retained,
	// regardless of which status won the aggregation.
	finding.RuleIDs = ruleIDsWithEvidence(findings)
	finding.Reason = advisoryReason(finding.Status, findings)
	return finding
}

// ruleIDsWithEvidence returns the sorted IDs of rules that hit or could not be
// fully evaluated. Rules known to be out of scope are omitted.
func ruleIDsWithEvidence(findings []RuleFinding) []string {
	ids := make([]string, 0, len(findings))
	for _, finding := range findings {
		switch finding.Status {
		case StatusAffected, StatusUnknown:
			ids = append(ids, finding.RuleID)
		}
	}
	sort.Strings(ids)
	return ids
}

func advisoryReason(status DeterminationStatus, findings []RuleFinding) string {
	if status == StatusNotAffected {
		return "every rule is out of scope: " + joinRuleReasons(findings, StatusNotAffected)
	}
	reason := joinRuleReasons(findings, status)
	if unknown := joinRuleReasons(findings, StatusUnknown); status == StatusAffected && unknown != "" {
		reason += "; additional insufficient information: " + unknown
	}
	return reason
}

func joinRuleReasons(findings []RuleFinding, status DeterminationStatus) string {
	parts := make([]string, 0, len(findings))
	for _, finding := range findings {
		if finding.Status == status {
			parts = append(parts, finding.Reason)
		}
	}
	return strings.Join(parts, "; ")
}

func aggregateRuleStatus(findings []RuleFinding) DeterminationStatus {
	status := StatusNotAffected
	for _, finding := range findings {
		if finding.Status.evidenceRank() > status.evidenceRank() {
			status = finding.Status
		}
	}
	return status
}

func aggregateAdvisoryStatus(findings []AdvisoryFinding) DeterminationStatus {
	status := StatusNotAffected
	for _, finding := range findings {
		if finding.Status.evidenceRank() > status.evidenceRank() {
			status = finding.Status
		}
	}
	return status
}

// installationReason explains the aggregate status using only the advisories
// that contributed the winning evidence.
func installationReason(status DeterminationStatus, findings []AdvisoryFinding) string {
	parts := make([]string, 0, len(findings))
	for _, finding := range findings {
		if finding.Status == status {
			parts = append(parts, fmt.Sprintf("advisory %s: %s", finding.AdvisoryID, finding.Reason))
		}
	}
	return strings.Join(parts, "; ")
}

func evaluateRule(rule AdvisoryRule, version string, qualifiers map[string]string, comparators VersionComparators) RuleFinding {
	var mismatches []string
	var gaps []string
	var matched []string

	// Version range lower endpoint.
	if !rule.Lower.open() {
		if version == "" {
			gaps = append(gaps, fmt.Sprintf("version is missing; cannot compare with lower bound %q", rule.Lower.Version))
		} else {
			cmp, err := compareVersions(comparators, rule.Comparator, version, rule.Lower.Version)
			if err != nil {
				gaps = append(gaps, consequenceReason(rule, "lower bound", rule.Lower.Version, err))
			} else if !boundContains(rule.Lower, cmp, true) {
				mismatches = append(mismatches, fmt.Sprintf("version %q is outside the lower bound %q", version, rule.Lower.Version))
			} else {
				matched = append(matched, fmt.Sprintf("version %q is at or above the %s lower bound %q", version, boundInclusion(rule.Lower), rule.Lower.Version))
			}
		}
	}

	// Version range upper endpoint.
	if !rule.Upper.open() {
		if version == "" {
			gaps = append(gaps, fmt.Sprintf("version is missing; cannot compare with upper bound %q", rule.Upper.Version))
		} else {
			cmp, err := compareVersions(comparators, rule.Comparator, version, rule.Upper.Version)
			if err != nil {
				gaps = append(gaps, consequenceReason(rule, "upper bound", rule.Upper.Version, err))
			} else if !boundContains(rule.Upper, cmp, false) {
				mismatches = append(mismatches, fmt.Sprintf("version %q is outside the upper bound %q", version, rule.Upper.Version))
			} else {
				matched = append(matched, fmt.Sprintf("version %q is at or below the %s upper bound %q", version, boundInclusion(rule.Upper), rule.Upper.Version))
			}
		}
	}

	// Fix point: at or after FixedIn the rule stops applying, and only this
	// rule is retired.
	if rule.FixedIn != "" {
		if version == "" {
			gaps = append(gaps, fmt.Sprintf("version is missing; cannot compare with fixed version %q", rule.FixedIn))
		} else {
			cmp, err := compareVersions(comparators, rule.Comparator, version, rule.FixedIn)
			if err != nil {
				gaps = append(gaps, consequenceReason(rule, "fixed version", rule.FixedIn, err))
			} else if cmp >= 0 {
				mismatches = append(mismatches, fmt.Sprintf("version %q is at or after fixed version %q", version, rule.FixedIn))
			} else {
				matched = append(matched, fmt.Sprintf("version %q is before fixed version %q", version, rule.FixedIn))
			}
		}
	}

	// Only qualifiers explicitly listed in the rule constrain the match.
	if len(rule.Qualifiers) > 0 {
		keys := make([]string, 0, len(rule.Qualifiers))
		for key := range rule.Qualifiers {
			keys = append(keys, key)
		}
		sort.Strings(keys)
		for _, key := range keys {
			required := rule.Qualifiers[key]
			actual, ok := qualifiers[key]
			if !ok {
				gaps = append(gaps, fmt.Sprintf("qualifier %q is missing; rule requires %q", key, required))
				continue
			}
			if actual != required {
				mismatches = append(mismatches, fmt.Sprintf("qualifier %q is %q; rule requires %q", key, actual, required))
			} else {
				matched = append(matched, fmt.Sprintf("qualifier %q matches required %q", key, required))
			}
		}
	}

	finding := RuleFinding{RuleID: rule.ID}
	switch {
	case len(mismatches) > 0:
		// Any known mismatch puts the rule out of scope, regardless of gaps.
		finding.Status = StatusNotAffected
		finding.Reason = fmt.Sprintf("rule %s is out of scope: %s", rule.ID, strings.Join(mismatches, "; "))
	case len(gaps) > 0:
		finding.Status = StatusUnknown
		finding.Reason = fmt.Sprintf("rule %s has insufficient information: %s", rule.ID, strings.Join(gaps, "; "))
	default:
		finding.Status = StatusAffected
		finding.Reason = fmt.Sprintf("rule %s applies: %s", rule.ID, strings.Join(matched, "; "))
	}
	return finding
}

func boundInclusion(bound VersionBound) string {
	if bound.Included {
		return "inclusive"
	}
	return "exclusive"
}

// boundContains reports whether the comparison result keeps the version inside
// the endpoint. lower selects the lower-endpoint convention (the version must
// be greater than or equal to an included bound) versus the upper-endpoint
// convention (the version must be less than or equal to an included bound).
func boundContains(bound VersionBound, cmp int, lower bool) bool {
	if lower {
		if bound.Included {
			return cmp >= 0
		}
		return cmp > 0
	}
	if bound.Included {
		return cmp <= 0
	}
	return cmp < 0
}

func consequenceReason(rule AdvisoryRule, condition, reference string, err error) string {
	detail := "no registered version comparison strategy"
	if rule.Comparator != "" {
		detail = fmt.Sprintf("version comparison strategy %q is unavailable or cannot compare", rule.Comparator)
	}
	return fmt.Sprintf("cannot evaluate %s %q: %s (%v)", condition, reference, detail, err)
}

// compareVersions runs the strategy named by comparator. It never falls back to
// string ordering: an unknown strategy, a missing version, or a refused
// comparison is reported as an error.
func compareVersions(comparators VersionComparators, comparator, a, b string) (int, error) {
	if a == "" || b == "" {
		return 0, fmt.Errorf("version is missing")
	}
	cmp, ok := comparators[comparator]
	if !ok || cmp == nil {
		return 0, fmt.Errorf("version comparison strategy is not registered")
	}
	result, err := cmp(a, b)
	if err != nil {
		return 0, fmt.Errorf("version comparison failed: %w", err)
	}
	return result, nil
}
