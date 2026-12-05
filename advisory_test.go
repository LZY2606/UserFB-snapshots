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
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"testing"

	"github.com/package-url/packageurl-go/task_support/taskcheck"
)

// This file registers the release-check advisory evaluation regression. The
// fixed local fixtures under testdata/advisory/ are the offline installation
// manifest (manifest.json) and the team-reviewed advisories
// (advisories.json). The table below pins the production behavior required by
// the task: same-name dual channels, version endpoints with include/exclude
// bounds, per-rule fix points, hit/unknown co-occurrence, two distinct caller
// comparator strategies, and order-independent same-number duplicate
// handling.

// advisoryNumericCompare is one caller-supplied version strategy: dot
// separated numeric segments compared by integer value, with missing trailing
// segments treated as zero. Under this strategy 1.10 > 1.9.
func advisoryNumericCompare(a, b string) (int, error) {
	as := strings.Split(a, ".")
	bs := strings.Split(b, ".")
	for i := 0; i < len(as) || i < len(bs); i++ {
		var ai, bi int
		if i < len(as) {
			v, err := strconv.Atoi(as[i])
			if err != nil {
				return 0, fmt.Errorf("numeric strategy: segment %q of version %q is not an integer", as[i], a)
			}
			ai = v
		}
		if i < len(bs) {
			v, err := strconv.Atoi(bs[i])
			if err != nil {
				return 0, fmt.Errorf("numeric strategy: segment %q of version %q is not an integer", bs[i], b)
			}
			bi = v
		}
		switch {
		case ai < bi:
			return -1, nil
		case ai > bi:
			return 1, nil
		}
	}
	return 0, nil
}

// advisorySegmentLexCompare is a second, deliberately different caller
// strategy: each dot-separated segment is compared as text. Under this
// strategy "10" sorts before "9", so 1.10 < 1.9. The library itself never
// orders versions as strings; this comparator is an explicitly registered
// caller implementation used to prove per-rule strategy dispatch.
func advisorySegmentLexCompare(a, b string) (int, error) {
	as := strings.Split(a, ".")
	bs := strings.Split(b, ".")
	for i := 0; i < len(as) && i < len(bs); i++ {
		if c := strings.Compare(as[i], bs[i]); c != 0 {
			return c, nil
		}
	}
	switch {
	case len(as) < len(bs):
		return -1, nil
	case len(as) > len(bs):
		return 1, nil
	default:
		return 0, nil
	}
}

// advisoryBrokenCompare is a comparator that always fails, used to exercise
// the version_uncomparable unknown reason.
func advisoryBrokenCompare(a, b string) (int, error) {
	return 0, fmt.Errorf("forced comparison failure for versions %q and %q", a, b)
}

type advisoryManifestFile struct {
	Records []InstallRecord `json:"records"`
}

type advisoryNoticeFile struct {
	Advisories []Advisory `json:"advisories"`
}

func loadAdvisoryFixtures(t *testing.T) ([]InstallRecord, []Advisory) {
	t.Helper()

	manifestBytes, err := os.ReadFile(filepath.Join("testdata", "advisory", "manifest.json"))
	if err != nil {
		t.Fatalf("read fixed local manifest: %v", err)
	}
	var manifest advisoryManifestFile
	if err := json.Unmarshal(manifestBytes, &manifest); err != nil {
		t.Fatalf("parse fixed local manifest: %v", err)
	}

	noticeBytes, err := os.ReadFile(filepath.Join("testdata", "advisory", "advisories.json"))
	if err != nil {
		t.Fatalf("read fixed advisory fixture: %v", err)
	}
	var notices advisoryNoticeFile
	if err := json.Unmarshal(noticeBytes, &notices); err != nil {
		t.Fatalf("parse fixed advisory fixture: %v", err)
	}
	return manifest.Records, notices.Advisories
}

// cloneAdvisoriesJSON round-trips advisories through JSON so order mutations
// never alias the loaded fixture slices.
func cloneAdvisoriesJSON(t *testing.T, in []Advisory) []Advisory {
	t.Helper()
	raw, err := json.Marshal(in)
	if err != nil {
		t.Fatalf("clone advisories: %v", err)
	}
	var out []Advisory
	if err := json.Unmarshal(raw, &out); err != nil {
		t.Fatalf("unmarshal cloned advisories: %v", err)
	}
	return out
}

// reverseSlice reverses a slice in place and returns it, used to shuffle input
// order in the order-independence checks.
func reverseSlice[T any](in []T) []T {
	for i, j := 0, len(in)-1; i < j; i, j = i+1, j-1 {
		in[i], in[j] = in[j], in[i]
	}
	return in
}

func ruleNumbers(judgments []RuleJudgment) []string {
	numbers := make([]string, 0, len(judgments))
	for _, judgment := range judgments {
		numbers = append(numbers, judgment.Number)
	}
	return numbers
}

func ruleNumbersSorted(judgments []RuleJudgment) bool {
	for i := 1; i < len(judgments); i++ {
		if strings.Compare(judgments[i-1].Number, judgments[i].Number) > 0 {
			return false
		}
	}
	return true
}

func findAdvisory(assessment RecordAssessment, id string) (AdvisoryAssessment, bool) {
	for _, advisory := range assessment.Advisories {
		if advisory.AdvisoryID == id {
			return advisory, true
		}
	}
	return AdvisoryAssessment{}, false
}

func TestAdvisory(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		records, advisories := loadAdvisoryFixtures(t)
		comparators := NewComparators().
			Register("numeric", advisoryNumericCompare).
			Register("seg-lex", advisorySegmentLexCompare)

		// ------------------------------------------------------------------
		// Fixed local manifest end-to-end evaluation.
		// ------------------------------------------------------------------
		results, err := Assess(records, advisories, comparators)
		c.Check(err == nil, "fixed manifest and reviewed advisories must evaluate without data error, got: %v", err)
		c.Check(len(results) == len(records), "every install record must receive a result: records=%d results=%d", len(records), len(results))

		byRef := make(map[string]RecordAssessment, len(results))
		for _, result := range results {
			byRef[result.Ref] = result
		}

		// Output must follow installation input order and carry positions.
		for i, record := range records {
			c.Check(i < len(results) && results[i].Ref == record.Ref,
				"result order must match installation input order at index %d: want ref %q", i, record.Ref)
			c.Check(i < len(results) && results[i].Index == i,
				"result Index must equal input position for %q", record.Ref)
		}

		// Table of pinned per-record expectations. Each advisory entry lists
		// every rule judgment in the required sorted rule-number order with
		// its exact verdict and stable reason code.
		type wantRule struct {
			number  string
			verdict RuleVerdict
			code    ReasonCode
		}
		type wantAdvisory struct {
			id      string
			verdict AdvisoryVerdict
			rules   []wantRule
		}
		type wantRecord struct {
			ref    string
			status RecordStatus
			advs   []wantAdvisory
		}

		cases := []wantRecord{
			{
				// Same package name on the apt/amd64 channel; advisory PURL
				// uses mixed-case, differently ordered qualifier keys.
				ref:    "REC-01",
				status: RecordHit,
				advs: []wantAdvisory{
					{
						id:      "ADV-2026-001",
						verdict: AdvisoryHit,
						rules: []wantRule{
							{"R-APT", RuleHit, ReasonMatched},
							{"R-YUM", RuleOutOfScope, ReasonQualifierMismatch},
						},
					},
					{
						id:      "ADV-2026-002",
						verdict: AdvisoryOutOfScope,
						rules: []wantRule{
							{"R-EXTRA", RuleOutOfScope, ReasonEndpointMismatch},
						},
					},
				},
			},
			{
				// Same identity, yum/x86_64 channel and reversed qualifier
				// order in the manifest PURL.
				ref:    "REC-02",
				status: RecordHit,
				advs: []wantAdvisory{
					{
						id:      "ADV-2026-001",
						verdict: AdvisoryHit,
						rules: []wantRule{
							{"R-APT", RuleOutOfScope, ReasonQualifierMismatch},
							{"R-YUM", RuleHit, ReasonMatched},
						},
					},
					{
						id:      "ADV-2026-002",
						verdict: AdvisoryOutOfScope,
						rules: []wantRule{
							{"R-EXTRA", RuleOutOfScope, ReasonQualifierMismatch},
						},
					},
				},
			},
			{
				// Below the inclusive lower bound of [1.0.0, 2.0.0).
				ref:    "REC-03",
				status: RecordOutOfScope,
				advs: []wantAdvisory{
					{
						id:      "ADV-2026-003",
						verdict: AdvisoryOutOfScope,
						rules: []wantRule{
							{"R-WIN-INCL", RuleOutOfScope, ReasonEndpointMismatch},
							{"R-WIN-STRICT", RuleOutOfScope, ReasonEndpointMismatch},
						},
					},
				},
			},
			{
				// Exactly at the lower bound: included by R-WIN-INCL,
				// excluded by R-WIN-STRICT.
				ref:    "REC-04",
				status: RecordHit,
				advs: []wantAdvisory{
					{
						id:      "ADV-2026-003",
						verdict: AdvisoryHit,
						rules: []wantRule{
							{"R-WIN-INCL", RuleHit, ReasonMatched},
							{"R-WIN-STRICT", RuleOutOfScope, ReasonEndpointMismatch},
						},
					},
				},
			},
			{
				// Interior version satisfies both windows.
				ref:    "REC-05",
				status: RecordHit,
				advs: []wantAdvisory{
					{
						id:      "ADV-2026-003",
						verdict: AdvisoryHit,
						rules: []wantRule{
							{"R-WIN-INCL", RuleHit, ReasonMatched},
							{"R-WIN-STRICT", RuleHit, ReasonMatched},
						},
					},
				},
			},
			{
				// Exactly at 2.0.0: excluded by the exclusive upper of
				// R-WIN-INCL, included by the inclusive upper of
				// R-WIN-STRICT.
				ref:    "REC-06",
				status: RecordHit,
				advs: []wantAdvisory{
					{
						id:      "ADV-2026-003",
						verdict: AdvisoryHit,
						rules: []wantRule{
							{"R-WIN-INCL", RuleOutOfScope, ReasonEndpointMismatch},
							{"R-WIN-STRICT", RuleHit, ReasonMatched},
						},
					},
				},
			},
			{
				// Above both upper bounds.
				ref:    "REC-07",
				status: RecordOutOfScope,
				advs: []wantAdvisory{
					{
						id:      "ADV-2026-003",
						verdict: AdvisoryOutOfScope,
						rules: []wantRule{
							{"R-WIN-INCL", RuleOutOfScope, ReasonEndpointMismatch},
							{"R-WIN-STRICT", RuleOutOfScope, ReasonEndpointMismatch},
						},
					},
				},
			},
			{
				// 1.4.9 is below both per-rule fix points: both rules hit.
				ref:    "REC-08",
				status: RecordHit,
				advs: []wantAdvisory{
					{
						id:      "ADV-2026-004",
						verdict: AdvisoryHit,
						rules: []wantRule{
							{"R-FIX-AT-15", RuleHit, ReasonMatched},
							{"R-FIX-AT-16", RuleHit, ReasonMatched},
						},
					},
				},
			},
			{
				// At the 1.5.0 fix point: R-FIX-AT-15 no longer applies
				// (fix point included), while the independent R-FIX-AT-16
				// still hits. The fix is scoped to the same rule only.
				ref:    "REC-09",
				status: RecordHit,
				advs: []wantAdvisory{
					{
						id:      "ADV-2026-004",
						verdict: AdvisoryHit,
						rules: []wantRule{
							{"R-FIX-AT-15", RuleOutOfScope, ReasonFixed},
							{"R-FIX-AT-16", RuleHit, ReasonMatched},
						},
					},
				},
			},
			{
				// At/above both fix points: every rule is fixed.
				ref:    "REC-10",
				status: RecordOutOfScope,
				advs: []wantAdvisory{
					{
						id:      "ADV-2026-004",
						verdict: AdvisoryOutOfScope,
						rules: []wantRule{
							{"R-FIX-AT-15", RuleOutOfScope, ReasonFixed},
							{"R-FIX-AT-16", RuleOutOfScope, ReasonFixed},
						},
					},
				},
			},
			{
				// Hit and unknown co-occur in one advisory: the
				// qualifier-only rule hits while an unregistered strategy
				// and a missing qualifier leave information gaps.
				ref:    "REC-11",
				status: RecordHit,
				advs: []wantAdvisory{
					{
						id:      "ADV-2026-005",
						verdict: AdvisoryHit,
						rules: []wantRule{
							{"R-AND-FOLD", RuleUnknown, ReasonQualifierMissing},
							{"R-HIT-Q", RuleHit, ReasonMatched},
							{"R-UNK-QUAL", RuleUnknown, ReasonQualifierMissing},
							{"R-UNK-STRAT", RuleUnknown, ReasonComparatorUnregistered},
						},
					},
				},
			},
			{
				// Known qualifier mismatch on the channel rules plus gaps on
				// the missing-arch and unregistered-strategy rules: the
				// advisory aggregates to insufficient information.
				ref:    "REC-12",
				status: RecordUnknown,
				advs: []wantAdvisory{
					{
						id:      "ADV-2026-005",
						verdict: AdvisoryUnknown,
						rules: []wantRule{
							{"R-AND-FOLD", RuleOutOfScope, ReasonQualifierMismatch},
							{"R-HIT-Q", RuleOutOfScope, ReasonQualifierMismatch},
							{"R-UNK-QUAL", RuleUnknown, ReasonQualifierMissing},
							{"R-UNK-STRAT", RuleUnknown, ReasonComparatorUnregistered},
						},
					},
				},
			},
			{
				// Versionless record: the qualifier-only rule still hits and
				// the version-gated rule is unknown (version missing); the
				// record still enters the result set.
				ref:    "REC-13",
				status: RecordHit,
				advs: []wantAdvisory{
					{
						id:      "ADV-2026-006",
						verdict: AdvisoryHit,
						rules: []wantRule{
							{"R-Q-ONLY", RuleHit, ReasonMatched},
							{"R-VER-WIN", RuleUnknown, ReasonVersionMissing},
						},
					},
				},
			},
			{
				// Versionless record whose only rule needs a version.
				ref:    "REC-14",
				status: RecordUnknown,
				advs: []wantAdvisory{
					{
						id:      "ADV-2026-007",
						verdict: AdvisoryUnknown,
						rules: []wantRule{
							{"R-V1", RuleUnknown, ReasonVersionMissing},
						},
					},
				},
			},
			{
				// No advisory covers this normalized identity.
				ref:    "REC-15",
				status: RecordNoAdvisoryData,
				advs:   nil,
			},
			{
				// Same endpoints, two caller comparators disagree on 1.10
				// vs 1.9: numeric segments place it inside the window;
				// text segment ordering excludes it at the lower bound.
				ref:    "REC-16",
				status: RecordHit,
				advs: []wantAdvisory{
					{
						id:      "ADV-2026-008",
						verdict: AdvisoryHit,
						rules: []wantRule{
							{"R-LEX", RuleOutOfScope, ReasonEndpointMismatch},
							{"R-NUM", RuleHit, ReasonMatched},
						},
					},
				},
			},
			{
				// Same-number/same-content duplicate rule (qualifier order
				// variant) collapsed to one judgment.
				ref:    "REC-17",
				status: RecordHit,
				advs: []wantAdvisory{
					{
						id:      "ADV-2026-009",
						verdict: AdvisoryHit,
						rules: []wantRule{
							{"R-DUP", RuleHit, ReasonMatched},
							{"R-SOLO", RuleHit, ReasonMatched},
						},
					},
				},
			},
		}

		for _, tc := range cases {
			got, ok := byRef[tc.ref]
			c.Check(ok, "table case %s: result missing from output", tc.ref)
			if !ok {
				continue
			}

			c.Check(got.Status == tc.status,
				"table case %s: record status want %q got %q (reason: %s)",
				tc.ref, tc.status, got.Status, got.Reason)

			c.Check(len(got.Advisories) == len(tc.advs),
				"table case %s: advisory count want %d got %d", tc.ref, len(tc.advs), len(got.Advisories))

			for ai, wantAdv := range tc.advs {
				if ai >= len(got.Advisories) {
					break
				}
				ga := got.Advisories[ai]
				c.Check(ga.AdvisoryID == wantAdv.id,
					"table case %s: advisory[%d] id want %q got %q (output must sort by stable advisory number)",
					tc.ref, ai, wantAdv.id, ga.AdvisoryID)
				c.Check(ga.Verdict == wantAdv.verdict,
					"table case %s advisory %s: aggregated verdict want %q got %q | rationale: %s",
					tc.ref, wantAdv.id, wantAdv.verdict, ga.Verdict, ga.Reason)
				c.Check(ruleNumbersSorted(ga.Rules),
					"table case %s advisory %s: rule judgments must be sorted by stable rule number, got %v",
					tc.ref, wantAdv.id, ruleNumbers(ga.Rules))
				c.Check(len(ga.Rules) == len(wantAdv.rules),
					"table case %s advisory %s: rule count want %d got %d numbers=%v rationale=%s",
					tc.ref, wantAdv.id, len(wantAdv.rules), len(ga.Rules), ruleNumbers(ga.Rules), ga.Reason)

				for ri, wr := range wantAdv.rules {
					if ri >= len(ga.Rules) {
						break
					}
					gr := ga.Rules[ri]
					c.Check(gr.Number == wr.number,
						"table case %s advisory %s rule[%d]: number want %q got %q",
						tc.ref, wantAdv.id, ri, wr.number, gr.Number)
					c.Check(gr.Verdict == wr.verdict,
						"table case %s advisory %s rule %s: verdict want %q got %q (reason: %s)",
						tc.ref, wantAdv.id, wr.number, wr.verdict, gr.Verdict, gr.Reason)
					c.Check(gr.Code == wr.code,
						"table case %s advisory %s rule %s: reason code want %q got %q (reason: %s)",
						tc.ref, wantAdv.id, wr.number, wr.code, gr.Code, gr.Reason)
					c.Check(gr.Reason != "",
						"table case %s advisory %s rule %s must return an effective rationale",
						tc.ref, wantAdv.id, wr.number)
				}
			}
		}

		// ------------------------------------------------------------------
		// Identity key and qualifier-order normalization checks.
		// ------------------------------------------------------------------
		rec01 := byRef["REC-01"]
		c.Check(rec01.Identity == (Identity{Type: "generic", Namespace: "acme", Name: "libnet"}),
			"package identity must be normalized type/namespace/name only, got %+v", rec01.Identity)
		c.Check(rec01.CanonicalPURL == "pkg:generic/acme/libnet@1.4.2?arch=amd64&channel=apt",
			"FromString+Normalize must canonicalize qualifier order for REC-01, got %q", rec01.CanonicalPURL)
		rec02 := byRef["REC-02"]
		c.Check(rec02.Identity == rec01.Identity,
			"same-name dual-channel records must share one identity key: %+v vs %+v", rec02.Identity, rec01.Identity)

		adv001, ok := findAdvisory(rec01, "ADV-2026-001")
		c.Check(ok, "REC-01 must carry ADV-2026-001 despite the advisory PURL qualifier order/case differences")
		if ok && len(adv001.Rules) == 2 {
			c.Check(strings.Contains(adv001.Rules[0].Reason, `channel="apt"`),
				"R-APT hit rationale must cite the matched channel qualifier: %s", adv001.Rules[0].Reason)
		}

		// The dedicated no-advisory-data status must be independent and must
		// not claim safety.
		rec15 := byRef["REC-15"]
		c.Check(rec15.Status == RecordNoAdvisoryData, "REC-15 must use the dedicated no_advisory_data status, got %q", rec15.Status)
		c.Check(rec15.Code == ReasonNoAdvisoryData, "REC-15 must carry the stable no_advisory_data reason code, got %q", rec15.Code)
		c.Check(len(rec15.Advisories) == 0, "no-advisory record must return no advisory assessments")
		c.Check(strings.Contains(rec15.Reason, "no advisory data for package identity") &&
			strings.Contains(rec15.Reason, "not a safety assessment") &&
			strings.Contains(rec15.Reason, "must not be used to assert the package is safe"),
			"no-advisory rationale must state the coverage gap and the non-safety disclaimer, got: %s", rec15.Reason)

		// Boundary/fix rationales must carry the stable rule number and code
		// traceability through the advisory-level reason as well.
		rec09 := byRef["REC-09"]
		adv004, ok := findAdvisory(rec09, "ADV-2026-004")
		c.Check(ok, "REC-09 must carry ADV-2026-004")
		if ok {
			c.Check(strings.Contains(adv004.Reason, "R-FIX-AT-15 out_of_scope/fixed:"),
				"advisory rationale must record the R-FIX-AT-15 fix exclusion, got: %s", adv004.Reason)
			c.Check(strings.Contains(adv004.Reason, "R-FIX-AT-16 hit/matched:"),
				"advisory rationale must record the still-hitting independent fix rule, got: %s", adv004.Reason)
		}
		rec16 := byRef["REC-16"]
		adv008, ok := findAdvisory(rec16, "ADV-2026-008")
		c.Check(ok, "REC-16 must carry ADV-2026-008")
		if ok && len(adv008.Rules) == 2 {
			c.Check(adv008.Rules[0].Code == ReasonEndpointMismatch &&
				strings.Contains(adv008.Rules[0].Reason, "lower endpoint"),
				"R-LEX must report the excluded lower endpoint with rationale, got code=%s reason=%s",
				adv008.Rules[0].Code, adv008.Rules[0].Reason)
		}

		// ------------------------------------------------------------------
		// The two caller comparators are genuinely distinct strategies and
		// the engine dispatches per rule instead of string-sorting.
		// ------------------------------------------------------------------
		nv, err := advisoryNumericCompare("1.10", "1.9")
		c.Check(err == nil && nv == 1, "numeric strategy must order 1.10 > 1.9, got cmp=%d err=%v", nv, err)
		nv, err = advisoryNumericCompare("1.9", "1.10")
		c.Check(err == nil && nv == -1, "numeric strategy must order 1.9 < 1.10, got cmp=%d err=%v", nv, err)
		nv, err = advisoryNumericCompare("1.0", "1.0.0")
		c.Check(err == nil && nv == 0, "numeric strategy must treat missing trailing segments as zero, got cmp=%d err=%v", nv, err)
		lv, err := advisorySegmentLexCompare("1.10", "1.9")
		c.Check(err == nil && lv == -1, "segment-lex strategy must order text segments 10 < 9, got cmp=%d err=%v", lv, err)
		lv, err = advisorySegmentLexCompare("1.9", "1.10")
		c.Check(err == nil && lv == 1, "segment-lex strategy must order text segments 9 > 10, got cmp=%d err=%v", lv, err)
		_, numericRegistered := comparators.Lookup("numeric")
		_, lexRegistered := comparators.Lookup("seg-lex")
		c.Check(numericRegistered && lexRegistered, "both comparator strategies must be registered by the caller")

		// A comparator that errors produces version_uncomparable unknown.
		brokenComps := NewComparators().Register("broken", advisoryBrokenCompare)
		brokenAdvisories := []Advisory{{
			ID:   "ADV-BROKEN",
			PURL: "pkg:generic/acme/broken",
			Rules: []Rule{{
				Number:   "R-B",
				Strategy: "broken",
				Lower:    &EndpointBound{Version: "1.0.0", Inclusive: true},
			}},
		}}
		brokenRecords := []InstallRecord{{Ref: "REC-BROKEN", PURL: "pkg:generic/acme/broken@1.2.3"}}
		brokenResults, brokenErr := Assess(brokenRecords, brokenAdvisories, brokenComps)
		c.Check(brokenErr == nil, "comparator failure must be captured as a rule unknown, not a batch error: %v", brokenErr)
		if brokenErr == nil && len(brokenResults) == 1 && len(brokenResults[0].Advisories) == 1 {
			ba := brokenResults[0].Advisories[0]
			c.Check(ba.Verdict == AdvisoryUnknown, "failed comparator must aggregate to unknown, got %s", ba.Verdict)
			c.Check(len(ba.Rules) == 1 && ba.Rules[0].Code == ReasonVersionUncomparable,
				"failed comparator must keep version_uncomparable reason, got %+v", ba.Rules)
			c.Check(len(ba.Rules) == 1 && strings.Contains(ba.Rules[0].Reason, "forced comparison failure"),
				"unknown rationale must preserve the comparator error text, got %s", ba.Rules[0].Reason)
		}

		// A nil registry (strategy not registered) must yield
		// comparator_not_registered without any string fallback.
		nilRegistryResults, nilErr := Assess(brokenRecords, brokenAdvisories, nil)
		c.Check(nilErr == nil, "nil comparator registry must not error at the entry point: %v", nilErr)
		if nilErr == nil && len(nilRegistryResults) == 1 && len(nilRegistryResults[0].Advisories) == 1 &&
			len(nilRegistryResults[0].Advisories[0].Rules) == 1 {
			c.Check(nilRegistryResults[0].Advisories[0].Rules[0].Code == ReasonComparatorUnregistered,
				"unregistered strategy must keep comparator_not_registered unknown, got %s",
				nilRegistryResults[0].Advisories[0].Rules[0].Code)
		}

		// ------------------------------------------------------------------
		// Same-number same-content duplicates are deduped and the result is
		// independent of advisory/rule input order.
		// ------------------------------------------------------------------
		dupAdv := adv009OrNil(byRef)
		c.Check(dupAdv != nil, "REC-17 must carry ADV-2026-009")
		if dupAdv != nil {
			dupCount := 0
			for _, rule := range dupAdv.Rules {
				if rule.Number == "R-DUP" {
					dupCount++
					c.Check(rule.Verdict == RuleHit && rule.Code == ReasonMatched,
						"deduped R-DUP must be a confirmed hit, got %s/%s", rule.Verdict, rule.Code)
				}
			}
			c.Check(dupCount == 1, "same-number same-content R-DUP must be retained exactly once, found %d", dupCount)
		}

		baselineJSON, err := json.Marshal(results)
		c.Check(err == nil, "marshal baseline results for order-independence comparison: %v", err)

		// Reverse the top-level advisory order and reverse the rule order
		// inside ADV-2026-009 (moving the duplicate pair around).
		shuffledAdvisories := cloneAdvisoriesJSON(t, advisories)
		reverseSlice(shuffledAdvisories)
		for i := range shuffledAdvisories {
			if shuffledAdvisories[i].ID == "ADV-2026-009" {
				reverseSlice(shuffledAdvisories[i].Rules)
			}
		}
		shuffledResults, shuffledErr := Assess(records, shuffledAdvisories, comparators)
		c.Check(shuffledErr == nil, "shuffled duplicate ordering must still evaluate cleanly: %v", shuffledErr)
		shuffledJSON, err := json.Marshal(shuffledResults)
		c.Check(err == nil, "marshal shuffled results: %v", err)
		c.Check(string(baselineJSON) == string(shuffledJSON),
			"output must be identical regardless of advisory and duplicate-rule input order")

		// Swapping only the two duplicate rule entries (same number/content,
		// qualifier order variant) must also produce identical results.
		swappedDupAdvisories := cloneAdvisoriesJSON(t, advisories)
		for i := range swappedDupAdvisories {
			if swappedDupAdvisories[i].ID == "ADV-2026-009" && len(swappedDupAdvisories[i].Rules) == 3 {
				swappedDupAdvisories[i].Rules[0], swappedDupAdvisories[i].Rules[2] =
					swappedDupAdvisories[i].Rules[2], swappedDupAdvisories[i].Rules[0]
			}
		}
		swappedResults, swappedErr := Assess(records, swappedDupAdvisories, comparators)
		c.Check(swappedErr == nil, "swapped duplicate entries must evaluate cleanly: %v", swappedErr)
		swappedJSON, err := json.Marshal(swappedResults)
		c.Check(err == nil, "marshal swapped-duplicate results: %v", err)
		c.Check(string(baselineJSON) == string(swappedJSON),
			"same-number duplicate order must not change the evaluated output")

		// ------------------------------------------------------------------
		// Same-number CONFLICT is advisory data error reported before any
		// installation item is processed, and the report is order
		// independent.
		// ------------------------------------------------------------------
		conflictRecords := []InstallRecord{{Ref: "REC-CONFLICT", PURL: "pkg:generic/acme/conflict@1.0.0"}}
		conflictAB := []Advisory{{
			ID:   "ADV-CONFLICT",
			PURL: "pkg:generic/acme/conflict",
			Rules: []Rule{
				{Number: "R-C", Strategy: "numeric", Upper: &EndpointBound{Version: "2.0.0", Inclusive: false}},
				{Number: "R-C", Strategy: "numeric", Upper: &EndpointBound{Version: "3.0.0", Inclusive: false}},
			},
		}}
		conflictBA := []Advisory{{
			ID:   "ADV-CONFLICT",
			PURL: "pkg:generic/acme/conflict",
			Rules: []Rule{
				{Number: "R-C", Strategy: "numeric", Upper: &EndpointBound{Version: "3.0.0", Inclusive: false}},
				{Number: "R-C", Strategy: "numeric", Upper: &EndpointBound{Version: "2.0.0", Inclusive: false}},
			},
		}}

		resAB, errAB := Assess(conflictRecords, conflictAB, comparators)
		c.Check(errAB != nil, "same-number rules with different content must be reported as advisory data error")
		var dataErr *AdvisoryDataError
		c.Check(errors.As(errAB, &dataErr), "conflict error must be *AdvisoryDataError, got %T: %v", errAB, errAB)
		c.Check(resAB == nil, "advisory data error must abort before processing any installation record (results=%v)", resAB)
		c.Check(errAB != nil && strings.Contains(errAB.Error(), "ADV-CONFLICT") && strings.Contains(errAB.Error(), "R-C"),
			"conflict report must name the advisory and stable rule number, got: %v", errAB)

		resBA, errBA := Assess(conflictRecords, conflictBA, comparators)
		c.Check(errBA != nil, "reversed conflict order must also be reported as advisory data error")
		c.Check(errAB != nil && errBA != nil && errAB.Error() == errBA.Error(),
			"conflict report must be independent of duplicate rule order\nAB: %v\nBA: %v", errAB, errBA)
		c.Check(resBA == nil, "reversed conflict must also return no results before processing records")

		// A malformed advisory PURL is part of the same upfront data validation.
		badPURLAdvisories := []Advisory{{ID: "ADV-BADPURL", PURL: "not-a-purl", Rules: nil}}
		badAdvResults, badAdvErr := Assess(conflictRecords, badPURLAdvisories, comparators)
		c.Check(badAdvErr != nil && badAdvResults == nil,
			"malformed advisory purl must be an upfront advisory data error, got results=%v err=%v", badAdvResults, badAdvErr)

		// ------------------------------------------------------------------
		// A malformed INSTALLATION purl still yields one result per record
		// instead of dropping the row.
		// ------------------------------------------------------------------
		badInstallRecords := []InstallRecord{
			{Ref: "REC-BAD-PURL", PURL: "not-a-purl"},
			{Ref: "REC-OK", PURL: "pkg:generic/acme/ghostpackage@1.0.0"},
		}
		badInstallResults, badInstallErr := Assess(badInstallRecords, nil, comparators)
		c.Check(badInstallErr == nil, "per-record parse failures must not fail the whole batch: %v", badInstallErr)
		c.Check(len(badInstallResults) == 2, "both installation rows must still appear in results, got %d", len(badInstallResults))
		if len(badInstallResults) == 2 {
			c.Check(badInstallResults[0].Status == RecordInvalidPURL,
				"unparseable installation purl must get invalid_purl status, got %q", badInstallResults[0].Status)
			c.Check(badInstallResults[0].Code == ReasonInvalidPURL,
				"unparseable installation purl must carry the invalid_purl reason code, got %q", badInstallResults[0].Code)
			c.Check(badInstallResults[1].Status == RecordNoAdvisoryData,
				"valid unrelated record with no advisories must get no_advisory_data, got %q", badInstallResults[1].Status)
		}
	})
}

// adv009OrNil extracts the ADV-2026-009 assessment from a record map built by
// the table body's caller; it is a small test helper kept local to this file.
func adv009OrNil(byRef map[string]RecordAssessment) *AdvisoryAssessment {
	rec, ok := byRef["REC-17"]
	if !ok {
		return nil
	}
	for i := range rec.Advisories {
		if rec.Advisories[i].AdvisoryID == "ADV-2026-009" {
			return &rec.Advisories[i]
		}
	}
	return nil
}
