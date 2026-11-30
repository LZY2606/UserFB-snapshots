package tasksupport

import (
	"fmt"
	"strings"
	"testing"

	"github.com/ossf/osv-schema/tools/osv-linter/internal"
	"github.com/ossf/osv-schema/tools/osv-linter/task_support/taskcheck"
)

// Fictional commit identifiers. The graph below is purely invented; it models
// two roots, a merge, a sibling branch that never receives the fix, shallow
// parents (referenced but not provided), and a separate history used for the
// explicit limit checks.
func commitID(n int) string { return fmt.Sprintf("%040x", n) }

const (
	repoMain = "https://example.invalid/main"
	repoSide = "https://example.invalid/side-history"
	repoMix  = "https://example.invalid/mixed"
	repoNone = "https://example.invalid/no-match"
)

func testGraph() map[string][]string {
	r1 := commitID(1) // known root
	r2 := commitID(2) // second known root, independent history
	intro := commitID(10)
	mainA := commitID(11)
	merge := commitID(12)
	sideA := commitID(13)
	fix := commitID(14)
	postfix := commitID(15)
	sibling := commitID(16)
	sideTip := commitID(17)
	shallowOnly := commitID(18) // sole parent is a shallow boundary
	limited := commitID(20)
	limitCap := commitID(21)
	beyond := commitID(22)
	shallowMerge := commitID(23) // one shallow parent, one fully known path
	return map[string][]string{
		r1:           nil,
		r2:           nil,
		intro:        {r1},
		mainA:        {intro},
		sideA:        {intro},
		merge:        {mainA, sideA},
		fix:          {merge},
		postfix:      {fix},
		sibling:      {sideA},
		sideTip:      {sibling},
		shallowOnly:  {commitID(99)}, // 99 is referenced but never provided
		limited:      {r2},
		limitCap:     {limited},
		beyond:       {limitCap},
		shallowMerge: {commitID(99), mainA},
	}
}

func advisoryMain() []byte {
	return []byte(fmt.Sprintf(`{
		"id": "ADV-MAIN",
		"modified": "2025-01-02T00:00:00Z",
		"affected": [{
			"ranges": [{
				"type": "GIT",
				"repo": %q,
				"events": [{"introduced": %q}, {"fixed": %q}]
			}]
		}]
	}`, repoMain, commitID(10), commitID(14)))
}

func advisoryLimitCap() []byte {
	return []byte(fmt.Sprintf(`{
		"id": "ADV-LIMIT-CAP",
		"modified": "2025-01-02T00:00:00Z",
		"affected": [{
			"ranges": [{"type": "GIT", "repo": %q, "events": [
				{"introduced": "0"}, {"limit": %q}
			]}]
		}]
	}`, repoSide, commitID(21)))
}

func advisoryStarLimit() []byte {
	return []byte(fmt.Sprintf(`{
		"id": "ADV-LIMIT-STAR",
		"modified": "2025-01-02T00:00:00Z",
		"affected": [{
			"ranges": [{"type": "GIT", "repo": %q, "events": [
				{"introduced": "0"}, {"limit": "*"}
			]}]
		}]
	}`, repoSide))
}

func advisoryShallow() []byte {
	return []byte(fmt.Sprintf(`{
		"id": "ADV-SHALLOW",
		"modified": "2025-01-02T00:00:00Z",
		"affected": [{
			"ranges": [{"type": "GIT", "repo": %q, "events": [{"introduced": %q}]}]
		}]
	}`, repoMix, commitID(10)))
}

func advisoryUnsupported() []byte {
	return []byte(fmt.Sprintf(`{
		"id": "ADV-UNSUPPORTED",
		"modified": "2025-01-02T00:00:00Z",
		"affected": [{
			"ranges": [
				{"type": "GIT", "repo": %q, "events": [
					{"introduced": "0"}, {"last_affected": %q}
				]},
				{"type": "GIT", "repo": %q, "events": [{"introduced": "0"}]}
			]
		}]
	}`, repoMix, commitID(14), repoMix))
}

func TestPolicyNormal(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		ev, err := internal.NewGitRangeEvaluator(testGraph())
		c.Check(err == nil && ev != nil, "evaluator builds with roots, merges and shallow parents")

		r1 := commitID(1)
		r2 := commitID(2)
		intro := commitID(10)
		mainA := commitID(11)
		merge := commitID(12)
		sideA := commitID(13)
		fix := commitID(14)
		postfix := commitID(15)
		sibling := commitID(16)
		sideTip := commitID(17)
		shallowOnly := commitID(18)
		limited := commitID(20)
		limitCap := commitID(21)
		beyond := commitID(22)
		shallowMerge := commitID(23)

		// --- Main advisory: introduced=10, fixed=14 on the main line ---
		mainCommits := []string{r1, intro, mainA, merge, sideA, fix, postfix, sibling, sideTip, shallowOnly, shallowMerge}
		results, err := ev.Assess(advisoryMain(), repoMain, mainCommits)
		c.Check(err == nil, "main advisory assesses without error: %v", err)
		c.Check(len(results) == len(mainCommits), "one result per requested commit")

		wantStatus := map[string]string{
			r1:           internal.StatusUnaffected, // root before the introduced commit
			intro:        internal.StatusAffected,   // introduced == query counts as affected
			mainA:        internal.StatusAffected,
			merge:        internal.StatusAffected,
			sideA:        internal.StatusAffected,
			fix:          internal.StatusUnaffected, // fixed == query means repaired
			postfix:      internal.StatusUnaffected, // fix is an ancestor
			sibling:      internal.StatusAffected,   // sibling branch did not inherit the fix
			sideTip:      internal.StatusAffected,
			shallowOnly:  internal.StatusUnknown, // shallow boundary hides ancestry
			shallowMerge: internal.StatusUnknown, // shallow branch blocks proving the fix is absent
		}
		for i, commit := range mainCommits {
			c.Check(results[i].Commit == commit, "result %d echoes the requested commit", i)
			c.Check(results[i].Status == wantStatus[commit],
				"commit %s status = %q, want %q", commit, results[i].Status, wantStatus[commit])
			c.Check(len(results[i].Ranges) == 1, "commit %s keeps one range evidence", commit)
			c.Check(results[i].Ranges[0].AffectedIndex == 0 && results[i].Ranges[0].RangeIndex == 0,
				"commit %s evidence records affected/range indexes", commit)
		}

		// The fix only landed on the main branch: the sibling tip must not be
		// treated as repaired merely because another branch has the fix.
		siblingResults, err := ev.Assess(advisoryMain(), repoMain, []string{sideTip, fix})
		c.Check(err == nil, "sibling comparison assesses")
		c.Check(siblingResults[0].Status == internal.StatusAffected &&
			siblingResults[1].Status == internal.StatusUnaffected,
			"unmerged sibling stays affected while the fixed branch is unaffected")
		c.Check(siblingResults[0].Ranges[0].DecidingEvent == "introduced:"+intro,
			"affected sibling evidence names the introduced event")
		c.Check(siblingResults[1].Ranges[0].DecidingEvent == "fixed:"+fix,
			"fixed evidence names the fixed event")

		// A definite out-of-range conclusion survives on a fully known root.
		c.Check(results[0].Ranges[0].Outcome == internal.OutcomeUnaffected &&
			results[0].Ranges[0].DecidingEvent == "introduced:"+intro,
			"root before introduction is confirmed outside with deciding event")
		c.Check(results[5].Ranges[0].Outcome == internal.OutcomeUnaffected &&
			results[5].Ranges[0].DecidingEvent == "fixed:"+fix,
			"fixed commit evidence is unaffected via the fixed event")
		c.Check(results[9].Ranges[0].Outcome == internal.OutcomeUnknown &&
			results[9].Ranges[0].DecidingEvent == "",
			"shallow-only history yields unknown evidence without a deciding event")

		// --- Explicit limit on the independent second history ---
		// History: r2(2) <- limited(20) <- limitCap(21) <- beyond(22).
		// The window is the strict ancestors of limitCap(21), i.e. 20 and r2.
		limitResults, err := ev.Assess(advisoryLimitCap(), repoSide, []string{limited, limitCap, beyond})
		c.Check(err == nil, "limit advisory assesses")
		c.Check(limitResults[0].Status == internal.StatusAffected,
			"a strict ancestor of the limit cap is inside the window")
		c.Check(limitResults[0].Ranges[0].DecidingEvent == "limit:"+limitCap,
			"covered commit evidence names the deciding limit event")
		c.Check(limitResults[1].Status == internal.StatusUnaffected,
			"the limit commit itself is not a strict ancestor of itself")
		c.Check(limitResults[2].Status == internal.StatusUnaffected,
			"a descendant of the limit cap is outside the window")

		// A star limit imposes no upper bound, so every reachable commit stays
		// covered, including the former cap and its descendant.
		starResults, err := ev.Assess(advisoryStarLimit(), repoSide, []string{limited, limitCap, beyond})
		c.Check(err == nil, "star limit advisory assesses")
		for i, r := range starResults {
			c.Check(r.Status == internal.StatusAffected && r.Ranges[0].DecidingEvent == "limit:*",
				"star limit leaves commit %d affected with unbounded evidence", i)
		}

		// --- Shallow history: a real path still gives a positive answer ---
		shallowResults, err := ev.Assess(advisoryShallow(), repoMix, []string{shallowMerge, shallowOnly, r1})
		c.Check(err == nil, "shallow advisory assesses")
		c.Check(shallowResults[0].Status == internal.StatusAffected,
			"an existing ancestor path decides affected even with a shallow sibling parent")
		c.Check(shallowResults[0].Ranges[0].DecidingEvent == "introduced:"+intro,
			"positive shallow-merge evidence names the introduced event")
		c.Check(shallowResults[1].Status == internal.StatusUnknown,
			"a history consisting only of a shallow parent stays unknown")
		c.Check(shallowResults[2].Status == internal.StatusUnaffected,
			"a fully traversed root confirms the introduced commit is not an ancestor")

		// --- Unsupported events are reported but do not erase hard facts ---
		mixedResults, err := ev.Assess(advisoryUnsupported(), repoMix, []string{r1})
		c.Check(err == nil, "unsupported-event advisory assesses")
		c.Check(mixedResults[0].Status == internal.StatusAffected, "supported range still yields affected")
		c.Check(len(mixedResults[0].Ranges) == 2, "unsupported range keeps its own evidence entry")
		c.Check(mixedResults[0].Ranges[0].Outcome == internal.OutcomeUnsupported &&
			mixedResults[0].Ranges[0].DecidingEvent == "", "last_affected is explicitly unsupported")
		c.Check(mixedResults[0].Ranges[1].Outcome == internal.OutcomeAffected,
			"second supported range is evaluated normally")

		// --- No matching GIT range means unknown, never a hard status ---
		noMatch, err := ev.Assess(advisoryMain(), repoNone, []string{r1})
		c.Check(err == nil && noMatch[0].Status == internal.StatusUnknown && len(noMatch[0].Ranges) == 0,
			"unmatched repository gives unknown with no evidence")
		semverOnly := []byte(`{"id":"ADV-SEMVER","modified":"2025-01-02T00:00:00Z",
			"affected":[{"ranges":[{"type":"SEMVER","events":[{"introduced":"0"},{"fixed":"1.0"}]}]}]}`)
		semverResults, err := ev.Assess(semverOnly, repoMain, []string{r1})
		c.Check(err == nil && semverResults[0].Status == internal.StatusUnknown,
			"advisory without GIT ranges gives unknown")

		// --- Request ordering and repeated, independent results ---
		shuffled := []string{fix, r1, sibling, intro, postfix, sideA}
		orderResults, err := ev.Assess(advisoryMain(), repoMain, shuffled)
		c.Check(err == nil, "shuffled request assesses")
		for i, commit := range shuffled {
			c.Check(orderResults[i].Commit == commit && orderResults[i].Status == wantStatus[commit],
				"results follow request order at position %d", i)
		}
		dupResults, err := ev.Assess(advisoryMain(), repoMain, []string{intro, intro})
		c.Check(err == nil && len(dupResults) == 2, "duplicate requests return separate results")
		c.Check(dupResults[0].Status == internal.StatusAffected &&
			dupResults[1].Status == internal.StatusAffected, "duplicate requests agree")
		dupResults[0].Status = "tampered"
		c.Check(dupResults[1].Status == internal.StatusAffected, "duplicate results have independent storage")

		// The evaluator is reusable across advisories and repos, and r2 is a
		// root of the second history that never appears in the main advisory.
		reuse, err := ev.Assess(advisoryMain(), repoMain, []string{r2})
		c.Check(err == nil && reuse[0].Status == internal.StatusUnaffected,
			"graph is reusable and the unrelated root is outside the range")
	})
}

func TestPolicyBoundary(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		a := commitID(1)
		b := commitID(2)
		d := commitID(3)

		// --- Construction rejections: bad identifiers ---
		badKey, err := internal.NewGitRangeEvaluator(map[string][]string{"not-a-commit": {a}})
		c.Check(err != nil && badKey == nil, "non-hex graph key is rejected")
		upperKey := strings.Repeat("A", 40)
		badUpper, err := internal.NewGitRangeEvaluator(map[string][]string{upperKey: nil})
		c.Check(err != nil && badUpper == nil, "uppercase identifier is rejected")
		badParent, err := internal.NewGitRangeEvaluator(map[string][]string{a: {"ZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZ"}})
		c.Check(err != nil && badParent == nil, "bad parent identifier is rejected")

		// --- Construction rejections: duplicate edges ---
		dupEdge, err := internal.NewGitRangeEvaluator(map[string][]string{a: {b, b}})
		c.Check(err != nil && dupEdge == nil, "duplicate parent edge is rejected")

		// --- Construction rejections: cycles among known nodes ---
		selfLoop, err := internal.NewGitRangeEvaluator(map[string][]string{a: {a}})
		c.Check(err != nil && selfLoop == nil, "self loop is rejected")
		twoCycle, err := internal.NewGitRangeEvaluator(map[string][]string{a: {b}, b: {a}})
		c.Check(err != nil && twoCycle == nil, "two-node cycle is rejected")
		threeCycle, err := internal.NewGitRangeEvaluator(map[string][]string{
			a: {b}, b: {d}, d: {a},
		})
		c.Check(err != nil && threeCycle == nil, "three-node cycle is rejected")

		// A reference into missing history is a shallow boundary, not a cycle.
		shallowOK, err := internal.NewGitRangeEvaluator(map[string][]string{a: {commitID(99)}})
		c.Check(err == nil && shallowOK != nil, "shallow parent is accepted at construction")

		// --- Advisory-level rejections never return partial evidence ---
		ev, err := internal.NewGitRangeEvaluator(testGraph())
		c.Check(err == nil, "full graph builds for advisory checks")

		invalidJSON, err := ev.Assess([]byte(`{"affected": [`), repoMain, []string{a})
		c.Check(err != nil && len(invalidJSON) == 0, "invalid JSON is rejected without findings")

		malformedFixed := []byte(strings.Replace(string(advisoryMain()), commitID(14), "not-a-commit", 1))
		badAdvisory, err := ev.Assess(malformedFixed, repoMain, []string{commitID(11)})
		c.Check(err != nil && len(badAdvisory) == 0, "malformed fixed event rejects the whole advisory")

		noIntroduced := []byte(fmt.Sprintf(`{"id":"X","modified":"2025-01-02T00:00:00Z",
			"affected":[{"ranges":[{"type":"GIT","repo":%q,"events":[{"fixed":%q}]}]}]}`,
			repoMain, commitID(14)))
		noIntroResults, err := ev.Assess(noIntroduced, repoMain, []string{commitID(11)})
		c.Check(err != nil && len(noIntroResults) == 0, "range without introduced is rejected")

		twoIntroduced := []byte(fmt.Sprintf(`{"id":"X","modified":"2025-01-02T00:00:00Z",
			"affected":[{"ranges":[{"type":"GIT","repo":%q,"events":[{"introduced":"0"},{"introduced":%q}]}]}]}`,
			repoMain, commitID(10)))
		doubleIntro, err := ev.Assess(twoIntroduced, repoMain, []string{commitID(11)})
		c.Check(err != nil && len(doubleIntro) == 0, "two introduced events are rejected")

		badLimit := []byte(fmt.Sprintf(`{"id":"X","modified":"2025-01-02T00:00:00Z",
			"affected":[{"ranges":[{"type":"GIT","repo":%q,"events":[{"introduced":"0"},{"limit":"soon"}]}]}]}`,
			repoSide))
		badLimitResults, err := ev.Assess(badLimit, repoSide, []string{commitID(20)})
		c.Check(err != nil && len(badLimitResults) == 0, "malformed limit value is rejected")

		missingRepo := []byte(`{"id":"X","modified":"2025-01-02T00:00:00Z",
			"affected":[{"ranges":[{"type":"GIT","events":[{"introduced":"0"}]}]}]}`)
		missingRepoResults, err := ev.Assess(missingRepo, repoMain, []string{commitID(11)})
		c.Check(err != nil && len(missingRepoResults) == 0, "GIT range without repo is rejected")

		combinedEvent := []byte(fmt.Sprintf(`{"id":"X","modified":"2025-01-02T00:00:00Z",
			"affected":[{"ranges":[{"type":"GIT","repo":%q,"events":[{"introduced":"0","fixed":%q}]}]}]}`,
			repoMain, commitID(14)))
		combinedResults, err := ev.Assess(combinedEvent, repoMain, []string{commitID(11)})
		c.Check(err != nil && len(combinedResults) == 0, "event combining two fields is rejected")

		// --- Query-side rejections ---
		badQuery, err := ev.Assess(advisoryMain(), repoMain, []string{"abc"})
		c.Check(err != nil && len(badQuery) == 0, "bad queried commit identifier is rejected")
		unknownQuery, err := ev.Assess(advisoryMain(), repoMain, []string{commitID(77)})
		c.Check(err != nil && len(unknownQuery) == 0, "commit absent from the graph is rejected")

		// --- Exact boundary semantics ---
		intro := commitID(10)
		fix := commitID(14)
		limitCap := commitID(21)
		boundaryResults, err := ev.Assess(advisoryMain(), repoMain, []string{intro, fix})
		c.Check(err == nil, "boundary commits assess")
		c.Check(boundaryResults[0].Status == internal.StatusAffected, "introduced equal to the query is affected")
		c.Check(boundaryResults[1].Status == internal.StatusUnaffected, "fixed equal to the query is repaired")

		strict, err := ev.Assess(advisoryLimitCap(), repoSide, []string{limitCap, commitID(22), commitID(20)})
		c.Check(err == nil, "limit boundary advisory assesses")
		c.Check(strict[0].Status == internal.StatusUnaffected, "the limit commit itself is not a strict ancestor")
		c.Check(strict[1].Status == internal.StatusUnaffected, "a descendant of the limit is outside the window")
		c.Check(strict[2].Status == internal.StatusAffected, "a strict ancestor of the limit is inside the window")

		// --- Shallow boundaries: positive paths win, missing negatives stay unknown ---
		shallowOnly := commitID(18)
		shallowMerge := commitID(23)
		shallowResults, err := ev.Assess(advisoryShallow(), repoMix, []string{shallowMerge, shallowOnly})
		c.Check(err == nil, "shallow boundary advisory assesses")
		c.Check(shallowResults[0].Status == internal.StatusAffected,
			"a concrete ancestor path gives a positive answer beside a shallow parent")
		c.Check(shallowResults[1].Status == internal.StatusUnknown,
			"missing ancestry behind a shallow boundary cannot be ruled out")

		// A fix commit that is never provided nor even referenced might exist
		// beyond the query's shallow parent; the evaluator cannot prove it
		// absent, so an affected-looking query stays unknown rather than being
		// declared fixed. (Note: a fix equal to the referenced shallow parent
		// itself would be a real edge and correctly count as fixed.)
		ghostFix := []byte(fmt.Sprintf(`{"id":"X","modified":"2025-01-02T00:00:00Z",
			"affected":[{"ranges":[{"type":"GIT","repo":%q,"events":[{"introduced":"0"},{"fixed":%q}]}]}]}`,
			repoMix, commitID(100)))
		ghostResults, err := ev.Assess(ghostFix, repoMix, []string{shallowOnly})
		c.Check(err == nil, "advisory referencing an unprovided fixed commit assesses")
		c.Check(ghostResults[0].Status == internal.StatusUnknown,
			"an unprovable fix beyond a shallow boundary yields unknown")
	})
}
