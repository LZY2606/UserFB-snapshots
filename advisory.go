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

// RuleVerdict is the three-valued judgment of a single rule against a single
// installation record.
type RuleVerdict string

const (
	// RuleHit means every applicability condition of the rule was confirmed
	// to hold.
	RuleHit RuleVerdict = "hit"
	// RuleUnknown means no condition was confirmed to fail, but at least one
	// condition could not be determined (a missing version or qualifier, an
	// unregistered comparator strategy, or versions the comparator cannot
	// compare).
	RuleUnknown RuleVerdict = "unknown"
	// RuleOutOfScope means at least one applicability condition was
	// confirmed not to hold, so the rule does not affect the record.
	RuleOutOfScope RuleVerdict = "out_of_scope"
)

// AdvisoryStatus is the aggregated judgment of one advisory for one record.
// Aggregation priority is: confirmed hit > insufficient information >
// all rules out of scope.
type AdvisoryStatus string

const (
	// AdvisoryStatusHit means at least one rule hit.
	AdvisoryStatusHit AdvisoryStatus = "hit"
	// AdvisoryStatusIncomplete means no rule hit and at least one rule left
	// an information gap.
	AdvisoryStatusIncomplete AdvisoryStatus = "incomplete"
	// AdvisoryStatusOutOfScope means every rule was confirmed out of scope.
	AdvisoryStatusOutOfScope AdvisoryStatus = "out_of_scope"
)

// RecordState describes whether an installation record was covered by any
// advisory for its package identity.
type RecordState string

const (
	// RecordStateAssessed means at least one advisory shares the record's
	// normalized package identity.
	RecordStateAssessed RecordState = "assessed"
	// RecordStateNoAdvisoryData means no advisory shares the identity. This
	// is a coverage status only and must never be read as a safety guarantee.
	RecordStateNoAdvisoryData RecordState = "no_advisory_data"
)

// ConditionStatus is the three-valued result of one applicability condition.
type ConditionStatus string

const (
	ConditionSatisfied ConditionStatus = "satisfied"
	ConditionFailed    ConditionStatus = "failed"
	ConditionUnknown   ConditionStatus = "unknown"
)

// InstallRecord is one row of an offline installation manifest.
type InstallRecord struct {
	// PURL is the package-url string of the installed package. It is parsed
	// with FromString (which applies Normalize). Package identity uses only
	// the normalized type, namespace and name; version and subpath are not
	// part of the identity key.
	PURL string
	// Ref is an optional opaque manifest row identifier that is echoed in
	// the result. It does not influence evaluation.
	Ref string
}

// VersionEndpoint is one bounded end of a rule's version range.
type VersionEndpoint struct {
	// Version is the boundary version handed to the rule's comparator.
	Version string
	// Inclusive records whether the boundary value is part of the range:
	// true means ">=" for a lower endpoint or "<=" for an upper endpoint;
	// false means ">" or "<" respectively (the endpoint is excluded).
	Inclusive bool
}

// QualifierCondition is a single explicit qualifier requirement of a rule,
// such as channel=stable or arch=amd64. Every qualifier condition of a rule
// is combined with logical AND. Only qualifiers explicitly listed by a rule
// are used to narrow judgment; no other qualifier is assumed.
type QualifierCondition struct {
	Key   string
	Value string
}

// Rule is one stable-numbered applicability rule of an advisory.
type Rule struct {
	// ID is the stable rule number, unique within its advisory.
	ID string
	// Comparator names the caller-registered version comparison strategy used
	// for the endpoints and the fix point. A strategy that is not registered
	// (or a comparison that returns an error) preserves an unknown reason;
	// the library never falls back to string ordering.
	Comparator string
	// Lower is the optional lower endpoint. A nil endpoint (or an empty
	// version) means the lower side is open.
	Lower *VersionEndpoint
	// Upper is the optional upper endpoint. A nil endpoint (or an empty
	// version) means the upper side is open.
	Upper *VersionEndpoint
	// Fixed is the optional "this rule is fixed starting from this version"
	// point. At the fix version and at any later version the rule no longer
	// applies. The fix point is scoped to this rule only. An empty value
	// means there is no fix point.
	Fixed string
	// Qualifiers are the explicit channel/architecture/... conditions,
	// combined with AND.
	Qualifiers []QualifierCondition
}

// Advisory is a team-reviewed dependency vulnerability advisory for one
// package identity.
type Advisory struct {
	// ID is the stable advisory number.
	ID string
	// PURL identifies the affected package. It is parsed through FromString
	// and Normalize; only the normalized type, namespace and name form the
	// identity key, so qualifier order, qualifier casing and extra qualifiers
	// in the advisory PURL do not affect matching.
	PURL string
	// Rules are the stable-numbered rules carried by this advisory.
	Rules []Rule
}

// VersionComparator compares two versions with a caller-supplied strategy.
// It returns -1 when a < b, 0 when a == b and 1 when a > b. It returns an
// error when the strategy cannot compare the two versions. The arguments
// are always (installedVersion, boundaryVersion).
type VersionComparator func(a, b string) (int, error)

// ComparatorRegistry is a named set of caller-supplied version comparison
// strategies. A nil registry or a missing name behaves as an unregistered
// strategy.
type ComparatorRegistry map[string]VersionComparator

// NewComparatorRegistry returns an empty comparator registry.
func NewComparatorRegistry() ComparatorRegistry {
	return ComparatorRegistry{}
}

// Register adds (or replaces) the named comparator and returns the registry
// for chaining.
func (r ComparatorRegistry) Register(name string, cmp VersionComparator) ComparatorRegistry {
	r[name] = cmp
	return r
}

// Lookup returns the comparator registered under name.
func (r ComparatorRegistry) Lookup(name string) (VersionComparator, bool) {
	cmp, ok := r[name]
	return cmp, ok
}

// PackageIdentity is the normalized package identity key: type, namespace and
// name only. Version and subpath are deliberately excluded.
type PackageIdentity struct {
	Type      string
	Namespace string
	Name      string
}

// Identity returns the normalized identity of p. The PackageURL has already
// been normalized by FromString or Normalize.
func (p PackageURL) Identity() PackageIdentity {
	return PackageIdentity{Type: p.Type, Namespace: p.Namespace, Name: p.Name}
}

// Key renders the identity as a stable map key.
func (id PackageIdentity) Key() string {
	return id.Type + "\x00" + id.Namespace + "\x00" + id.Name
}

func (id PackageIdentity) display() string {
	if id.Namespace != "" {
		return id.Type + "/" + id.Namespace + "/" + id.Name
	}
	return id.Type + "/" + id.Name
}

// ConditionCheck is the evaluated result of one applicability condition.
type ConditionCheck struct {
	// Label is a short stable descriptor, e.g. "qualifier:arch=amd64" or
	// "lower:>=1.0.0".
	Label string
	// Status is the three-valued condition result.
	Status ConditionStatus
	// Detail is the human-readable, effective reason for the condition.
	Detail string
}

// RuleResult is the per-rule judgment for one installation record.
type RuleResult struct {
	// ID is the stable rule number.
	ID string
	// Verdict is the aggregated three-valued rule judgment.
	Verdict RuleVerdict
	// Reason is the effective reason for the verdict, built from the
	// condition details.
	Reason string
	// Checks is the ordered list of evaluated applicability conditions.
	Checks []ConditionCheck
}

// AdvisoryResult is one advisory's judgment for one installation record. The
// advisory appears at most once per record; Rules is sorted by rule ID and
// retains every rule, including those that hit or left information gaps.
type AdvisoryResult struct {
	ID       string
	Status   AdvisoryStatus
	Identity PackageIdentity
	Rules    []RuleResult
}

// RecordResult is the full result for one installation record, in manifest
// input order.
type RecordResult struct {
	// InputIndex is the zero-based position of the record in the input
	// manifest.
	InputIndex int
	// Ref is the optional manifest row reference echoed from the input.
	Ref string
	// InputPURL is the original PURL string from the manifest.
	InputPURL string
	// PURL is the parsed and normalized installation PURL.
	PURL PackageURL
	// Identity is the normalized type/namespace/name key.
	Identity PackageIdentity
	// Version is the normalized installed version, or "" when the record
	// carries no version.
	Version string
	// State distinguishes assessed records from records without advisory
	// data.
	State RecordState
	// Notice carries the independent explanation for RecordStateNoAdvisoryData,
	// including the warning that missing advisory data is not a safety
	// assertion.
	Notice string
	// Advisories is sorted by stable advisory ID. It is empty for
	// RecordStateNoAdvisoryData records.
	Advisories []AdvisoryResult
}

// Evaluation is the top-level result of EvaluateAdvisories. Records follow
// the installation input order.
type Evaluation struct {
	Records []RecordResult
}

// AdvisoryDataProblem describes one advisory data validation problem.
type AdvisoryDataProblem struct {
	AdvisoryID string
	RuleID     string
	Kind       string
	Message    string
}

// AdvisoryDataError aggregates all advisory data problems found before any
// installation record is processed.
type AdvisoryDataError struct {
	Problems []AdvisoryDataProblem
}

// Error implements the error interface.
func (e *AdvisoryDataError) Error() string {
	var b strings.Builder
	b.WriteString("advisory data validation failed:")
	for _, p := range e.Problems {
		b.WriteString("\n  - ")
		if p.AdvisoryID != "" {
			b.WriteString("advisory ")
			b.WriteString(p.AdvisoryID)
			b.WriteByte(' ')
		}
		if p.RuleID != "" {
			b.WriteString("rule ")
			b.WriteString(p.RuleID)
			b.WriteByte(' ')
		}
		b.WriteString(p.Kind)
		b.WriteString(": ")
		b.WriteString(p.Message)
	}
	return b.String()
}

// normalizeRule returns a canonical copy of r: qualifier keys are lower-cased
// with the same normalization as purl qualifiers and qualifier conditions are
// sorted so condition order cannot affect deduplication or output.
func normalizeRule(r Rule) Rule {
	out := r
	if len(r.Qualifiers) > 0 {
		out.Qualifiers = make([]QualifierCondition, len(r.Qualifiers))
		for i, q := range r.Qualifiers {
			out.Qualifiers[i] = QualifierCondition{Key: toLowerASCII(q.Key), Value: q.Value}
		}
		sort.Slice(out.Qualifiers, func(i, j int) bool {
			if out.Qualifiers[i].Key != out.Qualifiers[j].Key {
				return out.Qualifiers[i].Key < out.Qualifiers[j].Key
			}
			return out.Qualifiers[i].Value < out.Qualifiers[j].Value
		})
	}
	return out
}

// endpointActive reports whether ep carries a usable boundary version.
func endpointActive(ep *VersionEndpoint) bool {
	return ep != nil && strings.TrimSpace(ep.Version) != ""
}

// NormalizeAdvisories validates the advisory set and returns its canonical
// form: advisory identity PURLs are parsed through FromString/Normalize,
// advisories and rules are sorted by their stable numbers, and duplicate
// entries are collapsed.
//
// Within one advisory, the same rule number with identical content is kept
// once (order-independent deduplication). The same rule number with
// conflicting content, duplicate conflicting advisories, empty stable IDs
// or unparsable advisory PURLs are reported as an *AdvisoryDataError. All
// problems are collected so the caller can report them before processing any
// installation item.
func NormalizeAdvisories(in []Advisory) ([]Advisory, error) {
	var problems []AdvisoryDataProblem
	out := make([]Advisory, 0, len(in))
	advisoryIndex := make(map[string]int, len(in))

	for _, adv := range in {
		if strings.TrimSpace(adv.ID) == "" {
			problems = append(problems, AdvisoryDataProblem{
				Kind:    "missing_advisory_id",
				Message: "advisory has an empty stable ID",
			})
			continue
		}

		pu, err := FromString(adv.PURL)
		if err != nil {
			problems = append(problems, AdvisoryDataProblem{
				AdvisoryID: adv.ID,
				Kind:       "invalid_advisory_purl",
				Message:    err.Error(),
			})
			continue
		}

		rules := make([]Rule, 0, len(adv.Rules))
		ruleIndex := make(map[string]int, len(adv.Rules))
		for _, rule := range adv.Rules {
			if strings.TrimSpace(rule.ID) == "" {
				problems = append(problems, AdvisoryDataProblem{
					AdvisoryID: adv.ID,
					Kind:       "missing_rule_id",
					Message:    "rule has an empty stable number",
				})
				continue
			}
			canon := normalizeRule(rule)
			if idx, exists := ruleIndex[canon.ID]; exists {
				if reflect.DeepEqual(rules[idx], canon) {
					// Same rule number and same content: keep one copy.
					continue
				}
				problems = append(problems, AdvisoryDataProblem{
					AdvisoryID: adv.ID,
					RuleID:     canon.ID,
					Kind:       "duplicate_rule_conflict",
					Message: fmt.Sprintf(
						"rule number %q appears more than once in advisory %q with different content",
						canon.ID, adv.ID),
				})
				continue
			}
			ruleIndex[canon.ID] = len(rules)
			rules = append(rules, canon)
		}
		sort.Slice(rules, func(i, j int) bool { return rules[i].ID < rules[j].ID })

		canonAdv := Advisory{ID: adv.ID, PURL: pu.ToString(), Rules: rules}

		if idx, exists := advisoryIndex[adv.ID]; exists {
			if sameAdvisoryIdentity(out[idx], canonAdv) && reflect.DeepEqual(out[idx].Rules, canonAdv.Rules) {
				// Identical advisory repeated: return it only once.
				continue
			}
			problems = append(problems, AdvisoryDataProblem{
				AdvisoryID: adv.ID,
				Kind:       "duplicate_advisory_conflict",
				Message: fmt.Sprintf(
					"advisory number %q appears more than once with conflicting content",
					adv.ID),
			})
			continue
		}
		advisoryIndex[adv.ID] = len(out)
		out = append(out, canonAdv)
	}

	if len(problems) > 0 {
		return nil, &AdvisoryDataError{Problems: problems}
	}

	sort.Slice(out, func(i, j int) bool { return out[i].ID < out[j].ID })
	return out, nil
}

// sameAdvisoryIdentity compares the normalized type/namespace/name keys of
// two advisory PURLs. Qualifiers (including their order) and versions do not
// participate.
func sameAdvisoryIdentity(a, b Advisory) bool {
	pa, errA := FromString(a.PURL)
	pb, errB := FromString(b.PURL)
	if errA != nil || errB != nil {
		return false
	}
	return pa.Identity().Key() == pb.Identity().Key()
}

// EvaluateAdvisories is the library entry point for an offline release check.
//
// It matches every installation record in manifest order against the
// normalized package identity (type/namespace/name) of the team-reviewed
// advisories and evaluates each stable rule with the caller-supplied
// comparators. The advisory set is validated and canonicalized first; if the
// advisory data is invalid, an *AdvisoryDataError is returned and no
// installation record is processed (and no comparator is invoked).
//
// Each rule's applicable conditions are combined with AND and evaluated
// three-valued: any confirmed mismatch makes the rule out of scope; all
// conditions confirmed satisfied makes it hit; no confirmed mismatch but at
// least one unresolvable condition makes it unknown with the retained reason.
// There is no fallback to string version ordering. Records without a matching
// advisory receive RecordStateNoAdvisoryData, which is a coverage status and
// not a safety assertion.
func EvaluateAdvisories(records []InstallRecord, advisories []Advisory, comparators ComparatorRegistry) (*Evaluation, error) {
	canonAdvisories, err := NormalizeAdvisories(advisories)
	if err != nil {
		return nil, err
	}

	byIdentity := make(map[string][]Advisory, len(canonAdvisories))
	for _, adv := range canonAdvisories {
		pu, perr := FromString(adv.PURL)
		if perr != nil {
			// NormalizeAdvisories already parsed every advisory PURL, so this
			// is unreachable for canonical output.
			return nil, &AdvisoryDataError{Problems: []AdvisoryDataProblem{{
				AdvisoryID: adv.ID,
				Kind:       "invalid_advisory_purl",
				Message:    perr.Error(),
			}}}
		}
		key := pu.Identity().Key()
		// canonAdvisories is sorted by ID, so each identity group is sorted
		// by stable advisory number as well.
		byIdentity[key] = append(byIdentity[key], adv)
	}

	evaluation := &Evaluation{Records: make([]RecordResult, 0, len(records))}

	for i, record := range records {
		result := RecordResult{
			InputIndex: i,
			Ref:        record.Ref,
			InputPURL:  record.PURL,
		}

		pu, perr := FromString(record.PURL)
		if perr != nil {
			return nil, fmt.Errorf("installation record %d (ref %q) has an invalid purl %q: %w",
				i, record.Ref, record.PURL, perr)
		}
		result.PURL = pu
		result.Identity = pu.Identity()
		result.Version = pu.Version

		matches := byIdentity[result.Identity.Key()]
		if len(matches) == 0 {
			result.State = RecordStateNoAdvisoryData
			result.Notice = fmt.Sprintf(
				"安装记录 %d（%s）的包身份没有对应的团队通告数据；「未有通告数据」只表示当前通告集未覆盖该身份，不能据此断言该软件安全。",
				i, result.Identity.display())
			evaluation.Records = append(evaluation.Records, result)
			continue
		}

		result.State = RecordStateAssessed
		for _, adv := range matches {
			ar := AdvisoryResult{ID: adv.ID, Identity: result.Identity}
			hasHit := false
			hasUnknown := false
			for _, rule := range adv.Rules {
				rr := evaluateRule(rule, pu, comparators)
				ar.Rules = append(ar.Rules, rr)
				switch rr.Verdict {
				case RuleHit:
					hasHit = true
				case RuleUnknown:
					hasUnknown = true
				}
			}
			switch {
			case hasHit:
				ar.Status = AdvisoryStatusHit
			case hasUnknown:
				ar.Status = AdvisoryStatusIncomplete
			default:
				ar.Status = AdvisoryStatusOutOfScope
			}
			result.Advisories = append(result.Advisories, ar)
		}

		evaluation.Records = append(evaluation.Records, result)
	}

	return evaluation, nil
}

// evaluateRule evaluates one rule against one parsed installation PURL and
// returns the per-rule verdict with the effective reason and condition
// checks.
func evaluateRule(rule Rule, installed PackageURL, comparators ComparatorRegistry) RuleResult {
	result := RuleResult{ID: rule.ID}
	qualifiers := installed.Qualifiers.Map()

	// Qualifier conditions are explicit AND constraints.
	for _, condition := range rule.Qualifiers {
		key := toLowerASCII(condition.Key)
		check := ConditionCheck{Label: fmt.Sprintf("qualifier:%s=%s", key, condition.Value)}
		actual, present := qualifiers[key]
		switch {
		case !present:
			check.Status = ConditionUnknown
			check.Detail = fmt.Sprintf(
				"缺少限定条件 %s=%s：安装 PURL 的 qualifier 中不存在键 %s",
				key, condition.Value, key)
		case actual != condition.Value:
			check.Status = ConditionFailed
			check.Detail = fmt.Sprintf(
				"限定条件 %s=%s 不符合：安装记录中 %s=%q",
				key, condition.Value, key, actual)
		default:
			check.Status = ConditionSatisfied
			check.Detail = fmt.Sprintf("限定条件 %s=%s 匹配", key, condition.Value)
		}
		result.Checks = append(result.Checks, check)
	}

	// Resolve the rule's named comparison strategy once.
	comparator, registered := comparators.Lookup(rule.Comparator)
	if !registered {
		result.Checks = append(result.Checks, ConditionCheck{
			Label:  "comparator:" + rule.Comparator,
			Status: ConditionUnknown,
			Detail: fmt.Sprintf(
				"规则引用的版本比较策略 %q 未注册：调用者提供的比较器注册表中没有该策略，版本无法比较（不回退字符串排序）",
				rule.Comparator),
		})
	}

	hasVersionConstraint := endpointActive(rule.Lower) || endpointActive(rule.Upper) || strings.TrimSpace(rule.Fixed) != ""

	switch {
	case installed.Version == "" && hasVersionConstraint:
		result.Checks = append(result.Checks, ConditionCheck{
			Label:  "version:missing",
			Status: ConditionUnknown,
			Detail: "安装记录没有版本号，无法与规则的版本端点或修复点比较",
		})
	case installed.Version != "" && registered:
		if endpointActive(rule.Lower) {
			result.Checks = append(result.Checks, evalEndpointCheck("lower", installed.Version, rule.Lower, comparator))
		}
		if endpointActive(rule.Upper) {
			result.Checks = append(result.Checks, evalEndpointCheck("upper", installed.Version, rule.Upper, comparator))
		}
		if strings.TrimSpace(rule.Fixed) != "" {
			result.Checks = append(result.Checks, evalFixCheck(installed.Version, strings.TrimSpace(rule.Fixed), comparator))
		}
	}

	var failed, unknown []ConditionCheck
	for _, check := range result.Checks {
		switch check.Status {
		case ConditionFailed:
			failed = append(failed, check)
		case ConditionUnknown:
			unknown = append(unknown, check)
		}
	}

	switch {
	case len(failed) > 0:
		result.Verdict = RuleOutOfScope
		details := make([]string, 0, len(failed))
		for _, check := range failed {
			details = append(details, check.Detail)
		}
		result.Reason = "范围外：存在已确认不符合的适用条件（" + strings.Join(details, "；") + "）"
	case len(unknown) > 0:
		result.Verdict = RuleUnknown
		details := make([]string, 0, len(unknown))
		for _, check := range unknown {
			details = append(details, check.Detail)
		}
		result.Reason = "信息不足：未发现已确认不符合的条件，但存在无法确认的缺项（" + strings.Join(details, "；") + "）"
	default:
		result.Verdict = RuleHit
		if len(result.Checks) == 0 {
			result.Reason = "确认命中：规则没有列出任何适用条件，对该包身份的安装记录直接生效"
			break
		}
		details := make([]string, 0, len(result.Checks))
		for _, check := range result.Checks {
			details = append(details, check.Detail)
		}
		result.Reason = "确认命中：全部适用条件均已确认符合（" + strings.Join(details, "；") + "）"
	}

	return result
}

// evalEndpointCheck evaluates one lower/upper version endpoint. The comparator
// is called as (installedVersion, boundaryVersion).
func evalEndpointCheck(side, installedVersion string, endpoint *VersionEndpoint, comparator VersionComparator) ConditionCheck {
	boundary := strings.TrimSpace(endpoint.Version)
	var op string
	switch {
	case side == "lower" && endpoint.Inclusive:
		op = ">="
	case side == "lower":
		op = ">"
	case endpoint.Inclusive:
		op = "<="
	default:
		op = "<"
	}
	check := ConditionCheck{Label: fmt.Sprintf("%s:%s%s", side, op, boundary)}

	cmp, err := comparator(installedVersion, boundary)
	if err != nil {
		check.Status = ConditionUnknown
		check.Detail = fmt.Sprintf(
			"版本无法比较：比较安装版本 %q 与%s端点 %q 时比较器返回错误：%v",
			installedVersion, endpointSideName(side), boundary, err)
		return check
	}

	var satisfied bool
	switch side {
	case "lower":
		// Lower condition is installed op boundary.
		if endpoint.Inclusive {
			satisfied = cmp >= 0
		} else {
			satisfied = cmp > 0
		}
	default:
		// Upper condition is installed op boundary.
		if endpoint.Inclusive {
			satisfied = cmp <= 0
		} else {
			satisfied = cmp < 0
		}
	}

	if satisfied {
		check.Status = ConditionSatisfied
		check.Detail = fmt.Sprintf(
			"安装版本 %s 满足%s端点条件 %s%s（比较结果 %d）",
			installedVersion, endpointSideName(side), op, boundary, cmp)
	} else {
		check.Status = ConditionFailed
		check.Detail = fmt.Sprintf(
			"安装版本 %s 不满足%s端点条件 %s%s：按规则策略比较 %q 对 %q 的结果为 %d",
			installedVersion, endpointSideName(side), op, boundary, installedVersion, boundary, cmp)
	}
	return check
}

// evalFixCheck evaluates the optional fix point. The rule remains applicable
// only while the installed version is strictly before the fix version; at the
// fix version and later the rule no longer affects the record.
func evalFixCheck(installedVersion, fixedVersion string, comparator VersionComparator) ConditionCheck {
	check := ConditionCheck{Label: "fix:<" + fixedVersion}
	cmp, err := comparator(installedVersion, fixedVersion)
	if err != nil {
		check.Status = ConditionUnknown
		check.Detail = fmt.Sprintf(
			"版本无法比较：比较安装版本 %q 与修复点 %q 时比较器返回错误：%v",
			installedVersion, fixedVersion, err)
		return check
	}
	if cmp < 0 {
		check.Status = ConditionSatisfied
		check.Detail = fmt.Sprintf(
			"安装版本 %s 早于修复点 %s（比较结果 %d），尚未到达修复版本，规则仍然适用",
			installedVersion, fixedVersion, cmp)
	} else {
		check.Status = ConditionFailed
		check.Detail = fmt.Sprintf(
			"安装版本 %s 已到达或超过修复点 %s（比较结果 %d）：自修复点 %s 起该规则不再影响此包",
			installedVersion, fixedVersion, cmp, fixedVersion)
	}
	return check
}

func endpointSideName(side string) string {
	if side == "lower" {
		return "下"
	}
	return "上"
}
