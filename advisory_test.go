package packageurl

import (
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"reflect"
	"strings"
	"testing"

	"github.com/package-url/packageurl-go/task_support/taskcheck"
)

// TestAdvisory exercises the advisory evaluation entry point against a fixed
// offline manifest and against focused table cases for range endpoints, fix
// points, qualifier scoping, comparison strategies and rule numbering.
func TestAdvisory(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		testFixedManifest(t, c)
		testRuleTables(t, c)
		testDuplicateRuleOrdering(t, c)
		testConflictingAdvisoryData(t, c)
		testIdentityMatching(t, c)
	})
}

// manifest is the fixed local installation list plus the reviewed advisory
// announcements. Its purls deliberately write qualifiers in a different order
// than the installation records.
type manifest struct {
	Installations []string   `json:"installations"`
	Advisories    []Advisory `json:"advisories"`
}

func loadManifest(t *testing.T, c *taskcheck.C) manifest {
	t.Helper()
	raw, err := os.ReadFile("testdata/advisory-manifest.json")
	c.Check(err == nil, "reading the fixed manifest: %v", err)
	var m manifest
	err = json.Unmarshal(raw, &m)
	c.Check(err == nil, "parsing the fixed manifest: %v", err)
	return m
}

func testFixedManifest(t *testing.T, c *taskcheck.C) {
	t.Helper()
	m := loadManifest(t, c)
	comparators := VersionComparators{
		"debian": debianComparator,
		"semver": numericComparator,
		// "rpm" is intentionally not registered: rules naming it must keep an
		// unknown reason instead of falling back to string ordering.
	}
	got, err := EvaluateAdvisories(m.Installations, m.Advisories, comparators)
	c.Check(err == nil, "evaluating the fixed manifest: %v", err)
	if err != nil {
		return
	}
	c.Check(len(got) == len(m.Installations), "one result per installation record: got %d, want %d", len(got), len(m.Installations))

	// Results follow installation input order.
	for i := range got {
		c.Check(got[i].PURL == m.Installations[i], "installation %d result PURL = %q, want input order %q", i, got[i].PURL, m.Installations[i])
	}

	// Index 0: same package name published by two channels. The ubuntu record
	// hits ADV-0001 while the debian-only rules leave it unknown on ADV-0002.
	first := got[0]
	c.Check(first.Identity == "pkg:deb/openssl", "identity drops version/qualifiers: %q", first.Identity)
	c.Check(first.Status == StatusAffected, "installation 0 status = %q, want affected", first.Status)
	c.Check(len(first.Advisories) == 2, "installation 0 matching advisories = %d, want 2", len(first.Advisories))
	c.Check(advisoryIDs(first.Advisories) == "ADV-0001,ADV-0002", "advisories sorted by stable ID: %v", advisoryIDs(first.Advisories))

	adv1 := advisoryByID(first.Advisories, "ADV-0001")
	c.Check(adv1 != nil && adv1.Status == StatusAffected, "ADV-0001 for installation 0 = %v, want affected", statusOf(adv1))
	c.Check(adv1 != nil && joinIDs(adv1.RuleIDs) == "U-01,U-03,U-04", "ADV-0001 retains hit and gap rule IDs: %v", ruleIDsOf(adv1))
	// Hit and insufficient-information rules coexist within one advisory; the
	// confirmed hit wins the aggregate while every gap rule ID is retained.
	c.Check(ruleStatusOf(adv1, "U-01") == StatusAffected, "U-01 hit expected, got %q", ruleStatusOf(adv1, "U-01"))
	c.Check(ruleStatusOf(adv1, "U-03") == StatusUnknown, "U-03 missing channel must stay unknown, got %q", ruleStatusOf(adv1, "U-03"))
	c.Check(ruleStatusOf(adv1, "U-04") == StatusAffected, "U-04 before its fix point is a hit, got %q", ruleStatusOf(adv1, "U-04"))
	c.Check(ruleStatusOf(adv1, "U-02") == StatusNotAffected, "U-02 must be out of scope for arch=amd64, got %q", ruleStatusOf(adv1, "U-02"))
	c.Check(adv1 != nil && strings.Contains(adv1.Reason, "channel"), "ADV-0001 reason must explain the missing channel: %q", reasonOf(adv1))

	adv2 := advisoryByID(first.Advisories, "ADV-0002")
	c.Check(adv2 != nil && adv2.Status == StatusUnknown, "ADV-0002 for installation 0 = %v, want unknown", statusOf(adv2))
	c.Check(adv2 != nil && joinIDs(adv2.RuleIDs) == "D-04", "ADV-0002 retains only the gap rule for the ubuntu channel: %v", ruleIDsOf(adv2))
	c.Check(ruleStatusOf(adv2, "D-04") == StatusUnknown, "unregistered rpm strategy must stay unknown, got %q", ruleStatusOf(adv2, "D-04"))
	c.Check(ruleStatusOf(adv2, "D-01") == StatusNotAffected, "D-01 must be out of scope on the ubuntu channel, got %q", ruleStatusOf(adv2, "D-01"))
	c.Check(adv2 != nil && strings.Contains(adv2.Reason, "rpm"), "ADV-0002 reason must name the unregistered strategy: %q", reasonOf(adv2))

	// Index 1: debian channel. ADV-0001 is entirely out of scope (channel
	// qualifier), while ADV-0002 hits through two genuinely different
	// comparison strategies (numeric "semver" and the Debian algorithm).
	second := got[1]
	c.Check(second.Status == StatusAffected, "installation 1 status = %q, want affected", second.Status)
	adv1 = advisoryByID(second.Advisories, "ADV-0001")
	c.Check(adv1 != nil && adv1.Status == StatusNotAffected, "ADV-0001 for debian channel = %v, want not_affected", statusOf(adv1))
	c.Check(adv1 != nil && len(adv1.RuleIDs) == 0, "out-of-scope only advisory keeps no evidence rule IDs: %v", ruleIDsOf(adv1))
	adv2 = advisoryByID(second.Advisories, "ADV-0002")
	c.Check(adv2 != nil && adv2.Status == StatusAffected, "ADV-0002 for installation 1 = %v, want affected", statusOf(adv2))
	c.Check(adv2 != nil && joinIDs(adv2.RuleIDs) == "D-01,D-03", "ADV-0002 hit rule IDs = %v, want D-01,D-03", ruleIDsOf(adv2))
	c.Check(ruleStatusOf(adv2, "D-02") == StatusNotAffected, "D-02 excludes its lower endpoint, got %q", ruleStatusOf(adv2, "D-02"))

	// Index 2: version 1.1.10 is past the exclusive upper endpoint and past the
	// fix point.
	third := got[2]
	adv2 = advisoryByID(third.Advisories, "ADV-0002")
	c.Check(adv2 != nil && adv2.Status == StatusNotAffected, "installation 2 ADV-0002 = %v, want not_affected", statusOf(adv2))
	c.Check(ruleStatusOf(adv2, "D-01") == StatusNotAffected, "D-01 must exclude 1.1.10 above its exclusive upper bound, got %q", ruleStatusOf(adv2, "D-01"))
	c.Check(ruleStatusOf(adv2, "D-02") == StatusNotAffected, "D-02 fix point must retire the rule for 1.1.10, got %q", ruleStatusOf(adv2, "D-02"))

	// Index 3 has no version at all and must still appear in the results.
	fourth := got[3]
	c.Check(fourth.Identity == "pkg:deb/openssl", "versionless record identity = %q", fourth.Identity)
	c.Check(fourth.Status == StatusUnknown, "versionless installation status = %q, want unknown", fourth.Status)
	c.Check(len(fourth.Advisories) == 2, "versionless installation still evaluated against both advisories: %d", len(fourth.Advisories))
	adv1 = advisoryByID(fourth.Advisories, "ADV-0001")
	c.Check(adv1 != nil && adv1.Status == StatusUnknown, "versionless ADV-0001 = %v, want unknown", statusOf(adv1))
	c.Check(adv1 != nil && joinIDs(adv1.RuleIDs) == "U-01,U-02,U-03,U-04", "versionless ADV-0001 rule IDs = %v", ruleIDsOf(adv1))
	c.Check(ruleStatusOf(adv1, "U-01") == StatusUnknown, "missing version cannot be compared, got %q", ruleStatusOf(adv1, "U-01"))

	// Indices 4 and 6 share a name with the advisory package but differ by
	// type; they receive the distinct no-advisory-data status instead of an
	// assertion of safety.
	for _, idx := range []int{4, 6} {
		item := got[idx]
		c.Check(item.Status == StatusNoAdvisoryData, "installation %d status = %q, want no_advisory_data", idx, item.Status)
		c.Check(len(item.Advisories) == 0, "installation %d must have no fabricated advisories", idx)
		c.Check(strings.Contains(item.Reason, "not an assertion that the package is safe"), "installation %d reason must disclaim safety: %q", idx, item.Reason)
	}

	// Index 5: arm64 debian. Every channel-scoped ADV-0001 rule is out of
	// scope, while the Debian comparator still hits ADV-0002; the numeric
	// comparator cannot compare 1.1.1f and leaves a retained gap.
	fifth := got[5]
	c.Check(fifth.Status == StatusAffected, "installation 5 status = %q, want affected", fifth.Status)
	adv1 = advisoryByID(fifth.Advisories, "ADV-0001")
	c.Check(adv1 != nil && adv1.Status == StatusNotAffected, "installation 5 ADV-0001 = %v, want not_affected", statusOf(adv1))
	adv2 = advisoryByID(fifth.Advisories, "ADV-0002")
	c.Check(adv2 != nil && adv2.Status == StatusAffected, "installation 5 ADV-0002 = %v, want affected", statusOf(adv2))
	c.Check(adv2 != nil && joinIDs(adv2.RuleIDs) == "D-01,D-02,D-03", "installation 5 hit and gap IDs = %v, want D-01,D-02,D-03", ruleIDsOf(adv2))
	c.Check(ruleStatusOf(adv2, "D-01") == StatusUnknown, "numeric strategy cannot compare 1.1.1f, got %q", ruleStatusOf(adv2, "D-01"))
	c.Check(ruleStatusOf(adv2, "D-03") == StatusAffected, "Debian strategy compares 1.1.1f, got %q", ruleStatusOf(adv2, "D-03"))
}

// ruleCase is one focused table entry exercising a single aspect of rule
// evaluation.
type ruleCase struct {
	name             string
	installations    []string
	advisories       []Advisory
	comparators      VersionComparators
	wantInstallation DeterminationStatus
	wantAdvisory     DeterminationStatus // meaningful only when wantAdvisories > 0
	wantAdvisories   int
	wantRuleStatuses map[string]DeterminationStatus
}

func testRuleTables(t *testing.T, c *taskcheck.C) {
	t.Helper()
	comparators := VersionComparators{
		"numeric": numericComparator,
		"debian":  debianComparator,
		"lexi":    func(a, b string) (int, error) { return strings.Compare(a, b), nil },
		"broken":  func(a, b string) (int, error) { return 0, errors.New("cannot order versions") },
	}

	oneRule := func(id string, rule AdvisoryRule) []Advisory {
		rule.ID = id
		return []Advisory{{
			ID:    "ADV-T",
			PURL:  "pkg:deb/demo@0.0.1?distro=ubuntu",
			Rules: []AdvisoryRule{rule},
		}}
	}
	install := func(version, qualifiers string) string {
		purl := "pkg:deb/demo"
		if version != "" {
			purl += "@" + version
		}
		if qualifiers != "" {
			purl += "?" + qualifiers
		}
		return purl
	}

	cases := []ruleCase{
		{
			name:             "lower endpoint included",
			installations:    []string{install("1.0", "distro=ubuntu")},
			advisories:       oneRule("R-1", AdvisoryRule{Comparator: "numeric", Lower: VersionBound{Version: "1.0", Included: true}}),
			comparators:      comparators,
			wantInstallation: StatusAffected,
			wantAdvisory:     StatusAffected,
			wantAdvisories:   1,
			wantRuleStatuses: map[string]DeterminationStatus{"R-1": StatusAffected},
		},
		{
			name:             "lower endpoint excluded",
			installations:    []string{install("1.0", "distro=ubuntu")},
			advisories:       oneRule("R-1", AdvisoryRule{Comparator: "numeric", Lower: VersionBound{Version: "1.0", Included: false}}),
			comparators:      comparators,
			wantInstallation: StatusNotAffected,
			wantAdvisory:     StatusNotAffected,
			wantAdvisories:   1,
			wantRuleStatuses: map[string]DeterminationStatus{"R-1": StatusNotAffected},
		},
		{
			name:             "upper endpoint included",
			installations:    []string{install("2.0", "distro=ubuntu")},
			advisories:       oneRule("R-1", AdvisoryRule{Comparator: "numeric", Upper: VersionBound{Version: "2.0", Included: true}}),
			comparators:      comparators,
			wantInstallation: StatusAffected,
			wantAdvisory:     StatusAffected,
			wantAdvisories:   1,
			wantRuleStatuses: map[string]DeterminationStatus{"R-1": StatusAffected},
		},
		{
			name:             "upper endpoint excluded",
			installations:    []string{install("2.0", "distro=ubuntu")},
			advisories:       oneRule("R-1", AdvisoryRule{Comparator: "numeric", Upper: VersionBound{Version: "2.0", Included: false}}),
			comparators:      comparators,
			wantInstallation: StatusNotAffected,
			wantAdvisory:     StatusNotAffected,
			wantAdvisories:   1,
			wantRuleStatuses: map[string]DeterminationStatus{"R-1": StatusNotAffected},
		},
		{
			name:             "empty endpoint is open",
			installations:    []string{install("0.5", "distro=ubuntu")},
			advisories:       oneRule("R-1", AdvisoryRule{Comparator: "numeric", Lower: VersionBound{}, Upper: VersionBound{Version: "2.0", Included: false}}),
			comparators:      comparators,
			wantInstallation: StatusAffected,
			wantAdvisory:     StatusAffected,
			wantAdvisories:   1,
			wantRuleStatuses: map[string]DeterminationStatus{"R-1": StatusAffected},
		},
		{
			name:             "before fix point applies",
			installations:    []string{install("1.4", "distro=ubuntu")},
			advisories:       oneRule("R-1", AdvisoryRule{Comparator: "numeric", FixedIn: "1.5"}),
			comparators:      comparators,
			wantInstallation: StatusAffected,
			wantAdvisory:     StatusAffected,
			wantAdvisories:   1,
			wantRuleStatuses: map[string]DeterminationStatus{"R-1": StatusAffected},
		},
		{
			name:             "at fix point retires the rule",
			installations:    []string{install("1.5", "distro=ubuntu")},
			advisories:       oneRule("R-1", AdvisoryRule{Comparator: "numeric", FixedIn: "1.5"}),
			comparators:      comparators,
			wantInstallation: StatusNotAffected,
			wantAdvisory:     StatusNotAffected,
			wantAdvisories:   1,
			wantRuleStatuses: map[string]DeterminationStatus{"R-1": StatusNotAffected},
		},
		{
			name:             "after fix point retires the rule",
			installations:    []string{install("2.0", "distro=ubuntu")},
			advisories:       oneRule("R-1", AdvisoryRule{Comparator: "numeric", FixedIn: "1.5"}),
			comparators:      comparators,
			wantInstallation: StatusNotAffected,
			wantAdvisory:     StatusNotAffected,
			wantAdvisories:   1,
			wantRuleStatuses: map[string]DeterminationStatus{"R-1": StatusNotAffected},
		},
		{
			name:          "fix point retires only its own rule",
			installations: []string{install("1.5", "distro=ubuntu")},
			advisories: []Advisory{{
				ID:   "ADV-T",
				PURL: "pkg:deb/demo",
				Rules: []AdvisoryRule{
					{ID: "R-1", Comparator: "numeric"},
					{ID: "R-2", Comparator: "numeric", FixedIn: "1.5"},
				},
			}},
			comparators:      comparators,
			wantInstallation: StatusAffected,
			wantAdvisory:     StatusAffected,
			wantAdvisories:   1,
			wantRuleStatuses: map[string]DeterminationStatus{"R-1": StatusAffected, "R-2": StatusNotAffected},
		},
		{
			name:             "missing required qualifier is insufficient",
			installations:    []string{install("1.0", "")},
			advisories:       oneRule("R-1", AdvisoryRule{Comparator: "numeric", Qualifiers: map[string]string{"distro": "ubuntu"}}),
			comparators:      comparators,
			wantInstallation: StatusUnknown,
			wantAdvisory:     StatusUnknown,
			wantAdvisories:   1,
			wantRuleStatuses: map[string]DeterminationStatus{"R-1": StatusUnknown},
		},
		{
			name:          "known qualifier mismatch overrides a gap",
			installations: []string{install("9.0", "")},
			advisories: oneRule("R-1", AdvisoryRule{
				Comparator: "numeric",
				FixedIn:    "2.0",
				Qualifiers: map[string]string{"distro": "ubuntu"},
			}),
			comparators:      comparators,
			wantInstallation: StatusNotAffected,
			wantAdvisory:     StatusNotAffected,
			wantAdvisories:   1,
			wantRuleStatuses: map[string]DeterminationStatus{"R-1": StatusNotAffected},
		},
		{
			name:             "unregistered strategy stays unknown",
			installations:    []string{install("1.0", "distro=ubuntu")},
			advisories:       oneRule("R-1", AdvisoryRule{Comparator: "unregistered", Lower: VersionBound{Version: "1.0", Included: true}}),
			comparators:      comparators,
			wantInstallation: StatusUnknown,
			wantAdvisory:     StatusUnknown,
			wantAdvisories:   1,
			wantRuleStatuses: map[string]DeterminationStatus{"R-1": StatusUnknown},
		},
		{
			name:             "strategy refusing comparison stays unknown",
			installations:    []string{install("1.0", "distro=ubuntu")},
			advisories:       oneRule("R-1", AdvisoryRule{Comparator: "broken", Lower: VersionBound{Version: "1.0", Included: true}}),
			comparators:      comparators,
			wantInstallation: StatusUnknown,
			wantAdvisory:     StatusUnknown,
			wantAdvisories:   1,
			wantRuleStatuses: map[string]DeterminationStatus{"R-1": StatusUnknown},
		},
		{
			name:             "missing version with no bound but a qualifier is insufficient",
			installations:    []string{"pkg:deb/demo"},
			advisories:       oneRule("R-1", AdvisoryRule{Qualifiers: map[string]string{"distro": "ubuntu"}}),
			comparators:      comparators,
			wantInstallation: StatusUnknown,
			wantAdvisory:     StatusUnknown,
			wantAdvisories:   1,
			wantRuleStatuses: map[string]DeterminationStatus{"R-1": StatusUnknown},
		},
		{
			name:             "extra installation qualifiers are irrelevant",
			installations:    []string{install("1.0", "arch=amd64&distro=ubuntu&repository=main")},
			advisories:       oneRule("R-1", AdvisoryRule{Qualifiers: map[string]string{"distro": "ubuntu"}}),
			comparators:      comparators,
			wantInstallation: StatusAffected,
			wantAdvisory:     StatusAffected,
			wantAdvisories:   1,
			wantRuleStatuses: map[string]DeterminationStatus{"R-1": StatusAffected},
		},
		{
			name:          "two registered strategies disagree",
			installations: []string{install("10.0", "distro=ubuntu")},
			advisories: []Advisory{{
				ID:   "ADV-T",
				PURL: "pkg:deb/demo",
				Rules: []AdvisoryRule{
					{ID: "R-NUMERIC", Comparator: "numeric", Upper: VersionBound{Version: "9.0", Included: false}},
					{ID: "R-LEXI", Comparator: "lexi", Upper: VersionBound{Version: "9.0", Included: false}},
				},
			}},
			comparators:      comparators,
			wantInstallation: StatusAffected,
			wantAdvisory:     StatusAffected,
			wantAdvisories:   1,
			wantRuleStatuses: map[string]DeterminationStatus{"R-NUMERIC": StatusNotAffected, "R-LEXI": StatusAffected},
		},
		{
			name:          "same rule range under numeric and Debian strategies",
			installations: []string{install("1.1.1b", "distro=ubuntu")},
			advisories: []Advisory{{
				ID:   "ADV-T",
				PURL: "pkg:deb/demo",
				Rules: []AdvisoryRule{
					{ID: "R-DEB", Comparator: "debian", Lower: VersionBound{Version: "1.1.1a", Included: true}, FixedIn: "1.1.1k"},
					{ID: "R-NUM", Comparator: "numeric", Lower: VersionBound{Version: "1.1.1a", Included: true}, FixedIn: "1.1.1k"},
				},
			}},
			comparators:      comparators,
			wantInstallation: StatusAffected,
			wantAdvisory:     StatusAffected,
			wantAdvisories:   1,
			wantRuleStatuses: map[string]DeterminationStatus{"R-DEB": StatusAffected, "R-NUM": StatusUnknown},
		},
		{
			name:             "other package type is no advisory data",
			installations:    []string{"pkg:npm/demo@1.0.0"},
			advisories:       oneRule("R-1", AdvisoryRule{}),
			comparators:      comparators,
			wantInstallation: StatusNoAdvisoryData,
			wantAdvisories:   0,
		},
		{
			name:             "other namespace is no advisory data",
			installations:    []string{"pkg:maven/other/demo@1.0.0"},
			advisories:       []Advisory{{ID: "ADV-T", PURL: "pkg:maven/group/demo@1.0.0", Rules: []AdvisoryRule{{ID: "R-1"}}}},
			comparators:      comparators,
			wantInstallation: StatusNoAdvisoryData,
			wantAdvisories:   0,
		},
	}

	for _, tc := range cases {
		tc := tc
		t.Run(tc.name, func(t *testing.T) {
			got, err := EvaluateAdvisories(tc.installations, tc.advisories, tc.comparators)
			c.Check(err == nil, "%s: evaluating rules: %v", tc.name, err)
			if err != nil {
				return
			}
			c.Check(len(got) == len(tc.installations), "%s: results = %d, want %d", tc.name, len(got), len(tc.installations))
			if len(got) == 0 {
				return
			}
			result := got[0]
			c.Check(result.Status == tc.wantInstallation, "%s: installation status = %q, want %q", tc.name, result.Status, tc.wantInstallation)
			c.Check(len(result.Advisories) == tc.wantAdvisories, "%s: advisories = %d, want %d", tc.name, len(result.Advisories), tc.wantAdvisories)
			if tc.wantAdvisories == 0 {
				return
			}
			adv := result.Advisories[0]
			if tc.wantAdvisory != "" {
				c.Check(adv.Status == tc.wantAdvisory, "%s: advisory status = %q, want %q", tc.name, adv.Status, tc.wantAdvisory)
			}
			c.Check(len(adv.Reason) > 0, "%s: advisory reason must explain the determination", tc.name)
			for ruleID, want := range tc.wantRuleStatuses {
				c.Check(ruleStatusOf(&adv, ruleID) == want, "%s: rule %s status = %q, want %q", tc.name, ruleID, ruleStatusOf(&adv, ruleID), want)
			}
		})
	}
}

func testDuplicateRuleOrdering(t *testing.T, c *taskcheck.C) {
	t.Helper()
	comparators := VersionComparators{"numeric": numericComparator}
	installation := []string{"pkg:deb/demo@1.0?distro=ubuntu"}
	rulesA := []AdvisoryRule{
		{ID: "R-1", Comparator: "numeric", Lower: VersionBound{Version: "0.5", Included: true}, Qualifiers: map[string]string{"distro": "ubuntu"}},
		{ID: "R-2", Comparator: "numeric", FixedIn: "1.0"},
		{ID: "R-1", Comparator: "numeric", Lower: VersionBound{Version: "0.5", Included: true}, Qualifiers: map[string]string{"distro": "ubuntu"}},
	}
	rulesB := []AdvisoryRule{rulesA[2], rulesA[0], rulesA[1]}

	run := func(rules []AdvisoryRule, advisoryID string) ([]InstallationFinding, error) {
		return EvaluateAdvisories(installation, []Advisory{{ID: advisoryID, PURL: "pkg:deb/demo@9.9#side", Rules: rules}}, comparators)
	}

	first, err := run(rulesA, "ADV-DUP")
	c.Check(err == nil, "duplicate identical rule IDs are accepted: %v", err)
	second, err := run(rulesB, "ADV-DUP")
	c.Check(err == nil, "duplicate identical rules in another order are accepted: %v", err)
	first = nilToEmpty(first)
	second = nilToEmpty(second)
	c.Check(reflect.DeepEqual(first, second), "duplicate rule order must not change findings:\nA=%#v\nB=%#v", first, second)
	if err == nil && len(first) == 1 && len(first[0].Advisories) == 1 {
		adv := first[0].Advisories[0]
		c.Check(len(adv.Rules) == 2, "identical duplicate rule IDs kept once: got %d rules", len(adv.Rules))
		c.Check(joinIDs(adv.RuleIDs) == "R-1", "retained evidence rule IDs are stable and sorted: %v", ruleIDsOf(&adv))
		// R-1 hits and R-2 is retired by its fix point at 1.0.
		c.Check(ruleStatusOf(&adv, "R-1") == StatusAffected, "R-1 hit expected, got %q", ruleStatusOf(&adv, "R-1"))
		c.Check(ruleStatusOf(&adv, "R-2") == StatusNotAffected, "R-2 must be retired at its fix point, got %q", ruleStatusOf(&adv, "R-2"))
	}

	// The same advisory supplied twice is returned once.
	duplicatedAdvisory := []Advisory{
		{ID: "ADV-DUP", PURL: "pkg:deb/demo", Rules: rulesA},
		{ID: "ADV-DUP", PURL: "pkg:deb/demo@1.0", Rules: rulesB},
	}
	got, err := EvaluateAdvisories(installation, duplicatedAdvisory, comparators)
	c.Check(err == nil, "identical duplicate advisory IDs are accepted: %v", err)
	if err == nil {
		c.Check(len(got) == 1 && len(got[0].Advisories) == 1, "identical advisory announced twice returned once: %d installation results, %d advisories", len(got), len(gotAdvisories(got)))
	}
}

func testConflictingAdvisoryData(t *testing.T, c *taskcheck.C) {
	t.Helper()
	// The installations list includes an unparseable purl. The advisory data
	// error must be reported before any installation is processed, so the
	// returned error must be the advisory conflict, not the bad installation.
	installations := []string{"pkg:deb/demo@1.0", "definitely not a purl"}
	baseRule := AdvisoryRule{ID: "R-1", Comparator: "numeric", Upper: VersionBound{Version: "2.0", Included: false}}
	advisories := []Advisory{{
		ID:   "ADV-CONFLICT",
		PURL: "pkg:deb/demo",
		Rules: []AdvisoryRule{
			baseRule,
			{ID: "R-1", Comparator: "numeric", Upper: VersionBound{Version: "3.0", Included: true}},
		},
	}}
	got, err := EvaluateAdvisories(installations, advisories, VersionComparators{"numeric": numericComparator})
	c.Check(err != nil, "same rule ID with conflicting content must be a data error")
	var dataErr *AdvisoryDataError
	c.Check(errors.As(err, &dataErr), "conflicting rule IDs must return an AdvisoryDataError, got %T: %v", err, err)
	c.Check(dataErr != nil && dataErr.RuleID == "R-1", "data error names the conflicting rule ID, got %+v", dataErr)
	c.Check(dataErr != nil && dataErr.AdvisoryID == "ADV-CONFLICT", "data error names the advisory ID, got %+v", dataErr)
	c.Check(got == nil, "no installations may be processed after advisory data errors, got %d results", len(got))
	c.Check(err != nil && strings.Contains(err.Error(), "rule") && strings.Contains(err.Error(), "conflicting"), "data error explains the conflicting rule: %v", err)

	// Reversing the two conflicting rules must produce the same data error.
	reversedConflicts := []Advisory{{
		ID:   "ADV-CONFLICT",
		PURL: "pkg:deb/demo",
		Rules: []AdvisoryRule{
			{ID: "R-1", Comparator: "numeric", Upper: VersionBound{Version: "3.0", Included: true}},
			baseRule,
		},
	}}
	_, reversedErr := EvaluateAdvisories(installations, reversedConflicts, VersionComparators{"numeric": numericComparator})
	var reversedDataErr *AdvisoryDataError
	c.Check(errors.As(reversedErr, &reversedDataErr), "reversed conflicting rules must also be a data error, got %T: %v", reversedErr, reversedErr)
	c.Check(reversedDataErr != nil && reversedDataErr.RuleID == "R-1", "reversed data error names rule R-1, got %+v", reversedDataErr)

	// Conflicting duplicate advisory IDs are also a data error regardless of
	// input order.
	conflictA := []Advisory{
		{ID: "ADV-X", PURL: "pkg:deb/demo", Rules: []AdvisoryRule{baseRule}},
		{ID: "ADV-X", PURL: "pkg:npm/demo", Rules: []AdvisoryRule{baseRule}},
	}
	_, err = EvaluateAdvisories(installations, conflictA, VersionComparators{"numeric": numericComparator})
	var advisoryErr *AdvisoryDataError
	c.Check(errors.As(err, &advisoryErr), "same advisory ID with conflicting identity must be a data error, got %T: %v", err, err)

	// A missing stable advisory ID is a data error too.
	_, err = EvaluateAdvisories(installations, []Advisory{{PURL: "pkg:deb/demo", Rules: []AdvisoryRule{baseRule}}}, VersionComparators{"numeric": numericComparator})
	c.Check(errors.As(err, &advisoryErr), "advisory without a stable ID must be a data error, got %T: %v", err, err)
}

func testIdentityMatching(t *testing.T, c *taskcheck.C) {
	t.Helper()
	// Identity is normalized type, namespace and name. Version, subpath and
	// qualifiers do not participate; qualifier order is irrelevant.
	advisories := []Advisory{{
		ID:   "ADV-ID",
		PURL: "pkg:Deb/Group/Demo@99.0?arch=arm64&distro=ubuntu#extra",
		Rules: []AdvisoryRule{
			{ID: "R-1", Comparator: "numeric", Lower: VersionBound{Version: "1.0", Included: true}, Qualifiers: map[string]string{"distro": "ubuntu"}},
		},
	}}
	installations := []string{
		"pkg:deb/Group/Demo@1.0?distro=ubuntu&arch=amd64",
		"pkg:deb/group/demo@1.0?arch=amd64&distro=ubuntu",
	}
	got, err := EvaluateAdvisories(installations, advisories, VersionComparators{"numeric": numericComparator})
	c.Check(err == nil, "identity matching with reordered qualifiers: %v", err)
	if err != nil {
		return
	}
	for i, result := range got {
		c.Check(result.Identity == "pkg:deb/group/demo", "installation %d identity = %q", i, result.Identity)
		c.Check(result.Status == StatusAffected, "installation %d status = %q, want affected", i, result.Status)
		c.Check(len(result.Advisories) == 1 && result.Advisories[0].AdvisoryID == "ADV-ID", "installation %d matched advisory identity", i)
	}
}

// The helpers below are test-only comparison strategies and finding accessors.

func numericComparator(a, b string) (int, error) {
	as := strings.Split(a, ".")
	bs := strings.Split(b, ".")
	for i := 0; i < len(as) || i < len(bs); i++ {
		apart, bpart := "0", "0"
		if i < len(as) {
			apart = as[i]
		}
		if i < len(bs) {
			bpart = bs[i]
		}
		if !allDigits(apart) || !allDigits(bpart) {
			return 0, fmt.Errorf("not a numeric version: %q vs %q", a, b)
		}
		if cmp := compareDigits(apart, bpart); cmp != 0 {
			return cmp, nil
		}
	}
	return 0, nil
}

func allDigits(s string) bool {
	if s == "" {
		return false
	}
	for i := 0; i < len(s); i++ {
		if s[i] < '0' || s[i] > '9' {
			return false
		}
	}
	return true
}

func compareDigits(a, b string) int {
	a = strings.TrimLeft(a, "0")
	b = strings.TrimLeft(b, "0")
	if len(a) != len(b) {
		if len(a) < len(b) {
			return -1
		}
		return 1
	}
	return strings.Compare(a, b)
}

// debianComparator implements enough of the Debian version ordering algorithm
// to order epoch, upstream and revision parts. It is deliberately independent
// from the numeric comparator.
func debianComparator(a, b string) (int, error) {
	if a == "" || b == "" {
		return 0, errors.New("empty version")
	}
	aEpoch, aUpstream, aRevision := splitDebianVersion(a)
	bEpoch, bUpstream, bRevision := splitDebianVersion(b)
	if cmp := compareDigits(aEpoch, bEpoch); cmp != 0 {
		return cmp, nil
	}
	if cmp := debianPartCompare(aUpstream, bUpstream); cmp != 0 {
		return cmp, nil
	}
	return debianPartCompare(aRevision, bRevision), nil
}

func splitDebianVersion(v string) (epoch, upstream, revision string) {
	epoch = "0"
	if idx := strings.IndexByte(v, ':'); idx >= 0 {
		epoch = v[:idx]
		v = v[idx+1:]
	}
	if idx := strings.LastIndexByte(v, '-'); idx >= 0 {
		revision = v[idx+1:]
		v = v[:idx]
	}
	return epoch, v, revision
}

func debianPartCompare(a, b string) int {
	i, j := 0, 0
	for i < len(a) || j < len(b) {
		for (i < len(a) && !isASCIIDigit(a[i])) || (j < len(b) && !isASCIIDigit(b[j])) {
			ac, bc := 0, 0
			if i < len(a) {
				ac = debianOrder(a[i])
			}
			if j < len(b) {
				bc = debianOrder(b[j])
			}
			if ac != bc {
				if ac < bc {
					return -1
				}
				return 1
			}
			i++
			j++
		}
		startI, startJ := i, j
		for i < len(a) && isASCIIDigit(a[i]) {
			i++
		}
		for j < len(b) && isASCIIDigit(b[j]) {
			j++
		}
		if cmp := compareDigits(a[startI:i], b[startJ:j]); cmp != 0 {
			return cmp
		}
	}
	return 0
}

func isASCIIDigit(c byte) bool { return c >= '0' && c <= '9' }

func debianOrder(c byte) int {
	switch {
	case c == '~':
		return -1
	case c == 0:
		return 0
	case isASCIIDigit(c):
		return 0
	case c >= 'A' && c <= 'Z', c >= 'a' && c <= 'z':
		return int(c)
	default:
		return int(c) + 256
	}
}

func nilToEmpty(results []InstallationFinding) []InstallationFinding {
	if results == nil {
		return []InstallationFinding{}
	}
	return results
}

func advisoryIDs(findings []AdvisoryFinding) string {
	ids := make([]string, 0, len(findings))
	for i := range findings {
		ids = append(ids, findings[i].AdvisoryID)
	}
	return strings.Join(ids, ",")
}

func joinIDs(ids []string) string { return strings.Join(ids, ",") }

func advisoryByID(findings []AdvisoryFinding, id string) *AdvisoryFinding {
	for i := range findings {
		if findings[i].AdvisoryID == id {
			return &findings[i]
		}
	}
	return nil
}

func statusOf(finding *AdvisoryFinding) DeterminationStatus {
	if finding == nil {
		return ""
	}
	return finding.Status
}

func reasonOf(finding *AdvisoryFinding) string {
	if finding == nil {
		return ""
	}
	return finding.Reason
}

func ruleIDsOf(finding *AdvisoryFinding) []string {
	if finding == nil {
		return nil
	}
	return finding.RuleIDs
}

func ruleStatusOf(finding *AdvisoryFinding, ruleID string) DeterminationStatus {
	if finding == nil {
		return ""
	}
	for i := range finding.Rules {
		if finding.Rules[i].RuleID == ruleID {
			return finding.Rules[i].Status
		}
	}
	return ""
}

func gotAdvisories(results []InstallationFinding) []AdvisoryFinding {
	all := make([]AdvisoryFinding, 0)
	for i := range results {
		all = append(all, results[i].Advisories...)
	}
	return all
}
