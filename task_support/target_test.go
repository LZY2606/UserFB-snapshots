package tasksupport

import (
	"testing"
	"time"

	"github.com/Masterminds/semver/v3"
	"github.com/Masterminds/semver/v3/task_support/taskcheck"
)

var policyNow = time.Date(2025, 4, 3, 0, 0, 0, 0, time.UTC)

func rel(version, digest string) semver.FixRelease {
	return semver.FixRelease{
		Version:    version,
		Digest:     digest,
		ReleasedAt: policyNow.Add(-time.Hour),
	}
}

func relRequires(version, digest string, requires map[string]string) semver.FixRelease {
	r := rel(version, digest)
	r.Requires = requires
	return r
}

func TestPolicyNormal(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// A mutual cycle: every module is affected and each fixed release
		// requires the next at the same level, so the smallest joint plan
		// moves the whole ring to 1.1.0.
		alpha := semver.FixModule{
			ID: "alpha", Current: "1.0.0", Compatibility: "<2.0.0", Affected: []string{"<1.1.0"},
			Releases: []semver.FixRelease{
				rel("1.0.0", "alpha-100"),
				relRequires("1.1.0", "alpha-110", map[string]string{"beta": ">=1.1.0"}),
				relRequires("1.2.0", "alpha-120", map[string]string{"beta": ">=1.2.0"}),
				relRequires("1.3.0", "alpha-130", map[string]string{"beta": ">=1.3.0"}),
			},
		}
		beta := semver.FixModule{
			ID: "beta", Current: "1.0.0", Compatibility: "<2.0.0", Affected: []string{"<1.1.0"},
			Releases: []semver.FixRelease{
				rel("1.0.0", "beta-100"),
				relRequires("1.1.0", "beta-110", map[string]string{"gamma": ">=1.1.0"}),
				relRequires("1.2.0", "beta-120", map[string]string{"gamma": ">=1.2.0"}),
				relRequires("1.3.0", "beta-130", map[string]string{"gamma": ">=1.3.0"}),
			},
		}
		gamma := semver.FixModule{
			ID: "gamma", Current: "1.0.0", Compatibility: "<2.0.0", Affected: []string{"<1.1.0"},
			Releases: []semver.FixRelease{
				rel("1.0.0", "gamma-100"),
				relRequires("1.1.0", "gamma-110", map[string]string{"alpha": ">=1.1.0"}),
				relRequires("1.2.0", "gamma-120", map[string]string{"alpha": ">=1.2.0"}),
				relRequires("1.3.0", "gamma-130", map[string]string{"alpha": ">=1.3.0"}),
			},
		}
		cycle, err := semver.PlanAdvisoryFixes([]semver.FixModule{gamma, alpha, beta}, policyNow)
		c.Check(err == nil, "cycle plan returned error: %v", err)
		c.Check(cycle.Status == semver.AdvisoryFixPlanned, "cycle status = %q", cycle.Status)
		c.Check(len(cycle.Selected) == 3, "cycle selected size = %d", len(cycle.Selected))
		c.Check(cycle.Selected["alpha"] == "1.1.0" && cycle.Selected["beta"] == "1.1.0" && cycle.Selected["gamma"] == "1.1.0",
			"cycle selected = %v", cycle.Selected)

		// Per-module minimal repair fails: app's nearest fix needs a peer that
		// is still vulnerable, so the plan must take app 1.2.0 with core 2.0.0.
		app := semver.FixModule{
			ID: "app", Current: "1.0.0", Compatibility: "<2.0.0", Affected: []string{"<1.1.0"},
			Releases: []semver.FixRelease{
				rel("1.0.0", "app-100"),
				relRequires("1.1.0", "app-110", map[string]string{"core": "<2.0.0"}),
				relRequires("1.2.0", "app-120", map[string]string{"core": ">=2.0.0"}),
			},
		}
		core := semver.FixModule{
			ID: "core", Current: "1.0.0", Compatibility: "<3.0.0", Affected: []string{"<2.0.0"},
			Releases: []semver.FixRelease{
				rel("1.0.0", "core-100"),
				rel("2.0.0", "core-200"),
			},
		}
		joint, err := semver.PlanAdvisoryFixes([]semver.FixModule{core, app}, policyNow)
		c.Check(err == nil, "joint plan returned error: %v", err)
		c.Check(joint.Status == semver.AdvisoryFixPlanned, "joint status = %q", joint.Status)
		c.Check(joint.Selected["app"] == "1.2.0", "locally minimal app should not be selected, got %q", joint.Selected["app"])
		c.Check(joint.Selected["core"] == "2.0.0", "core selected = %q", joint.Selected["core"])

		// With the same installed versions, a loose peer requirement lets core
		// alone change while a tight one forces both modules to move.
		wideApp := semver.FixModule{
			ID: "app", Current: "1.0.0", Compatibility: "<3.0.0",
			Releases: []semver.FixRelease{
				rel("1.0.0", "app-100"),
				rel("2.0.0", "app-200"),
			},
		}
		tightCore := semver.FixModule{
			ID: "core", Current: "1.0.0", Compatibility: "<3.0.0", Affected: []string{"<2.0.0"},
			Releases: []semver.FixRelease{
				rel("1.0.0", "core-100"),
				relRequires("2.0.0", "core-200", map[string]string{"app": ">=2.0.0"}),
			},
		}
		looseCore := tightCore
		looseCore.Releases = []semver.FixRelease{
			rel("1.0.0", "core-100"),
			relRequires("2.0.0", "core-200", map[string]string{"app": ">=1.0.0"}),
		}
		tight, err := semver.PlanAdvisoryFixes([]semver.FixModule{wideApp, tightCore}, policyNow)
		c.Check(err == nil, "tight plan returned error: %v", err)
		loose, err := semver.PlanAdvisoryFixes([]semver.FixModule{wideApp, looseCore}, policyNow)
		c.Check(err == nil, "loose plan returned error: %v", err)
		installed := map[string]string{"app": "1.0.0", "core": "1.0.0"}
		c.Check(tight.Status == semver.AdvisoryFixPlanned && loose.Status == semver.AdvisoryFixPlanned,
			"tight/loose statuses = %q/%q", tight.Status, loose.Status)
		c.Check(countPolicyChanges(tight, installed) == 2, "tight selected = %v", tight.Selected)
		c.Check(countPolicyChanges(loose, installed) == 1, "loose selected = %v", loose.Selected)
		c.Check(loose.Selected["core"] == "2.0.0" && loose.Selected["app"] == "1.0.0",
			"loose selection = %v", loose.Selected)

		// An installed combination already free of advisories and mutually
		// compatible needs no upgrade.
		safeA := semver.FixModule{
			ID: "safe-a", Current: "1.0.0", Compatibility: "<2.0.0",
			Releases: []semver.FixRelease{relRequires("1.0.0", "safe-a-100", map[string]string{"safe-b": ">=1.0.0"})},
		}
		safeB := semver.FixModule{
			ID: "safe-b", Current: "1.2.0", Compatibility: "<2.0.0",
			Releases: []semver.FixRelease{rel("1.2.0", "safe-b-120")},
		}
		safe, err := semver.PlanAdvisoryFixes([]semver.FixModule{safeB, safeA}, policyNow)
		c.Check(err == nil, "safe plan returned error: %v", err)
		c.Check(safe.Status == semver.AdvisoryFixAlreadySafe, "safe status = %q", safe.Status)
		c.Check(safe.Selected["safe-a"] == "1.0.0" && safe.Selected["safe-b"] == "1.2.0", "safe selection = %v", safe.Selected)

		// Two actual digests implement the only optimal version, so the plan
		// is ambiguous yet still names the complete version vector.
		twin := semver.FixModule{
			ID: "twin", Current: "1.0.0", Compatibility: "<2.0.0", Affected: []string{"<1.1.0"},
			Releases: []semver.FixRelease{
				rel("1.0.0", "twin-100"),
				rel("1.1.0", "twin-110-a"),
				rel("1.1.0", "twin-110-b"),
			},
		}
		amb, err := semver.PlanAdvisoryFixes([]semver.FixModule{twin}, policyNow)
		c.Check(err == nil, "ambiguous plan returned error: %v", err)
		c.Check(amb.Status == semver.AdvisoryFixAmbiguous, "ambiguous status = %q", amb.Status)
		c.Check(amb.Selected["twin"] == "1.1.0", "ambiguous selected = %v", amb.Selected)
		c.Check(len(amb.Ambiguous["twin"]) == 2 && amb.Ambiguous["twin"][0] == "twin-110-a" && amb.Ambiguous["twin"][1] == "twin-110-b",
			"ambiguous digests = %v", amb.Ambiguous["twin"])

		// Original aliases of the installed record are not upgrades: the
		// installed spelling is reported untouched.
		alias := semver.FixModule{
			ID: "alias", Current: "v1.0.0", Compatibility: ">=1.0.0",
			Releases: []semver.FixRelease{
				rel("v1.0.0", "alias-100"),
				rel("1.0.0", "alias-100"),
				rel("1.0.0+hotfix", "alias-100"),
			},
		}
		aliasPlan, err := semver.PlanAdvisoryFixes([]semver.FixModule{alias}, policyNow)
		c.Check(err == nil, "alias plan returned error: %v", err)
		c.Check(aliasPlan.Status == semver.AdvisoryFixAlreadySafe, "alias status = %q", aliasPlan.Status)
		c.Check(aliasPlan.Selected["alias"] == "v1.0.0", "alias selected = %q", aliasPlan.Selected["alias"])

		// Equivalent build metadata does not make an upgrade: among aliases
		// sharing a digest the plain original string is preferred.
		meta := semver.FixModule{
			ID: "meta", Current: "1.0.0", Compatibility: "<2.0.0", Affected: []string{"<1.1.0"},
			Releases: []semver.FixRelease{
				rel("1.0.0", "meta-100"),
				rel("1.1.0", "meta-110"),
				rel("1.1.0+ci.7", "meta-110"),
			},
		}
		metaPlan, err := semver.PlanAdvisoryFixes([]semver.FixModule{meta}, policyNow)
		c.Check(err == nil, "metadata plan returned error: %v", err)
		c.Check(metaPlan.Status == semver.AdvisoryFixPlanned, "metadata status = %q", metaPlan.Status)
		c.Check(metaPlan.Selected["meta"] == "1.1.0", "metadata selected = %q", metaPlan.Selected["meta"])

		// Input order does not change the plan.
		reordered, err := semver.PlanAdvisoryFixes([]semver.FixModule{alpha, beta, gamma}, policyNow)
		c.Check(err == nil, "reordered plan returned error: %v", err)
		c.Check(reordered.Status == cycle.Status && reordered.Selected["alpha"] == cycle.Selected["alpha"] &&
			reordered.Selected["beta"] == cycle.Selected["beta"] && reordered.Selected["gamma"] == cycle.Selected["gamma"],
			"reordered selection = %v", reordered.Selected)
	})
}

func TestPolicyBoundary(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// The only repaired release is withdrawn at the observation time, so
		// there is genuinely no solution and no partial plan is produced.
		withdrawn := semver.FixRelease{
			Version:     "2.0.0",
			Digest:      "single-200",
			ReleasedAt:  policyNow.Add(-24 * time.Hour),
			WithdrawnAt: policyNow.Add(-2 * time.Hour),
		}
		lonely := semver.FixModule{
			ID: "lonely", Current: "1.0.0", Compatibility: "<3.0.0", Affected: []string{"<2.0.0"},
			Releases: []semver.FixRelease{
				rel("1.0.0", "single-100"),
				withdrawn,
			},
		}
		plan, err := semver.PlanAdvisoryFixes([]semver.FixModule{lonely}, policyNow)
		c.Check(err == nil, "withdrawn plan returned error: %v", err)
		c.Check(plan.Status == semver.AdvisoryFixImpossible, "withdrawn status = %q", plan.Status)
		c.Check(len(plan.Selected) == 0, "impossible plan leaked selections: %v", plan.Selected)
		c.Check(len(plan.Exclusions) > 0, "impossible plan has no exclusions")
		c.Check(policyMentionsWithdrawn(plan.Exclusions), "exclusions do not explain the withdrawn release: %v", plan.Exclusions)

		// A mutual cyclic dependency makes each module's only fixed release
		// reject the other, which is an impossible joint plan.
		ringA := semver.FixModule{
			ID: "ring-a", Current: "1.0.0", Compatibility: "<3.0.0", Affected: []string{"<2.0.0"},
			Releases: []semver.FixRelease{
				rel("1.0.0", "ring-a-100"),
				relRequires("2.0.0", "ring-a-200", map[string]string{"ring-b": "<2.0.0"}),
			},
		}
		ringB := semver.FixModule{
			ID: "ring-b", Current: "1.0.0", Compatibility: "<3.0.0", Affected: []string{"<2.0.0"},
			Releases: []semver.FixRelease{
				rel("1.0.0", "ring-b-100"),
				relRequires("2.0.0", "ring-b-200", map[string]string{"ring-a": "<2.0.0"}),
			},
		}
		ring, err := semver.PlanAdvisoryFixes([]semver.FixModule{ringB, ringA}, policyNow)
		c.Check(err == nil, "ring plan returned error: %v", err)
		c.Check(ring.Status == semver.AdvisoryFixImpossible, "ring status = %q", ring.Status)
		c.Check(len(ring.Selected) == 0, "ring plan leaked selections: %v", ring.Selected)
		c.Check(policyLocatesPeerConflict(ring.Exclusions, "ring-b", "ring-a"), "ring exclusions do not locate the conflicting peer: %v", ring.Exclusions)

		// Older safe releases cannot satisfy an advisory: modules never
		// downgrade.
		downgrade := semver.FixModule{
			ID: "downgrade", Current: "2.0.0", Compatibility: "<3.0.0", Affected: []string{"2.0.0"},
			Releases: []semver.FixRelease{
				rel("1.9.0", "downgrade-190"),
				rel("2.0.0", "downgrade-200"),
			},
		}
		down, err := semver.PlanAdvisoryFixes([]semver.FixModule{downgrade}, policyNow)
		c.Check(err == nil, "downgrade plan returned error: %v", err)
		c.Check(down.Status == semver.AdvisoryFixImpossible, "downgrade status = %q", down.Status)
		c.Check(len(down.Selected) == 0, "downgrade plan leaked selections: %v", down.Selected)

		// Prereleases are only admitted when the module allows them.
		pre := semver.FixModule{
			ID: "pre", Current: "1.0.0", Compatibility: "<2.0.0", Affected: []string{"1.0.0"},
			Releases: []semver.FixRelease{
				rel("1.0.0", "pre-100"),
				rel("1.1.0-rc.1", "pre-110rc"),
			},
		}
		preDefault, err := semver.PlanAdvisoryFixes([]semver.FixModule{pre}, policyNow)
		c.Check(err == nil, "default prerelease plan returned error: %v", err)
		c.Check(preDefault.Status == semver.AdvisoryFixImpossible, "prerelease should not be admitted by default: %q", preDefault.Status)
		pre.IncludePrerelease = true
		preAdmit, err := semver.PlanAdvisoryFixes([]semver.FixModule{pre}, policyNow)
		c.Check(err == nil, "admitted prerelease plan returned error: %v", err)
		c.Check(preAdmit.Status == semver.AdvisoryFixPlanned, "admitted prerelease status = %q", preAdmit.Status)
		c.Check(preAdmit.Selected["pre"] == "1.1.0-rc.1", "admitted prerelease selected = %v", preAdmit.Selected)

		// The Affected range is not widened by IncludePrerelease: ">=1.0.0"
		// still does not match 1.1.0-rc.1, which stays selectable.
		preGap := semver.FixModule{
			ID: "pre-gap", Current: "1.0.0", Compatibility: ">=1.0.0", IncludePrerelease: true,
			Affected: []string{">=1.0.0"},
			Releases: []semver.FixRelease{
				rel("1.0.0", "gap-100"),
				rel("1.1.0-rc.1", "gap-110rc"),
			},
		}
		gap, err := semver.PlanAdvisoryFixes([]semver.FixModule{preGap}, policyNow)
		c.Check(err == nil, "prerelease gap plan returned error: %v", err)
		c.Check(gap.Status == semver.AdvisoryFixPlanned, "prerelease gap status = %q", gap.Status)
		c.Check(gap.Selected["pre-gap"] == "1.1.0-rc.1", "prerelease gap selected = %v", gap.Selected)

		// Invalid inputs are reported rather than guessed around.
		_, err = semver.PlanAdvisoryFixes([]semver.FixModule{{
			ID: "bad-version", Current: "1.0.0", Compatibility: "<2.0.0",
			Releases: []semver.FixRelease{rel("not.a.version", "bad-1")},
		}}, policyNow)
		c.Check(err != nil, "invalid release version accepted")

		_, err = semver.PlanAdvisoryFixes([]semver.FixModule{{
			ID: "bad-range", Current: "1.0.0", Compatibility: "=>= 1",
			Releases: []semver.FixRelease{rel("1.0.0", "bad-2")},
		}}, policyNow)
		c.Check(err != nil, "invalid compatibility range accepted")

		_, err = semver.PlanAdvisoryFixes([]semver.FixModule{{
			ID: "bad-dep", Current: "1.0.0", Compatibility: "<2.0.0",
			Releases: []semver.FixRelease{relRequires("1.0.0", "bad-3", map[string]string{"ghost": ">=1.0.0"})},
		}}, policyNow)
		c.Check(err != nil, "unknown dependency module accepted")

		_, err = semver.PlanAdvisoryFixes([]semver.FixModule{{
			ID: "missing-current", Current: "9.9.9", Compatibility: "<10.0.0",
			Releases: []semver.FixRelease{rel("1.0.0", "missing-1")},
		}}, policyNow)
		c.Check(err != nil, "missing installed record accepted")

		_, err = semver.PlanAdvisoryFixes([]semver.FixModule{
			{
				ID: "clash-a", Current: "1.0.0", Compatibility: "<2.0.0",
				Releases: []semver.FixRelease{
					relRequires("1.0.0", "clash-100", map[string]string{"clash-b": ">=1.0.0"}),
					relRequires("1.0.0+alt", "clash-100", map[string]string{"clash-b": "<1.0.0"}),
				},
			},
			{
				ID: "clash-b", Current: "1.0.0", Compatibility: "<2.0.0",
				Releases: []semver.FixRelease{rel("1.0.0", "clash-b-100")},
			},
		}, policyNow)
		c.Check(err != nil, "conflicting requirements for one digest accepted")
	})
}

func countPolicyChanges(plan semver.AdvisoryFixPlan, installed map[string]string) int {
	changes := 0
	for id, current := range installed {
		if plan.Selected[id] != current {
			changes++
		}
	}
	return changes
}

func policyMentionsWithdrawn(exclusions []semver.FixExclusion) bool {
	for _, exclusion := range exclusions {
		for _, reason := range exclusion.Reasons {
			if reason.Version == "2.0.0" && reason.Digest == "single-200" {
				return true
			}
		}
	}
	return false
}

func policyLocatesPeerConflict(exclusions []semver.FixExclusion, target, source string) bool {
	for _, exclusion := range exclusions {
		if exclusion.Module != target || exclusion.Version != "2.0.0" {
			continue
		}
		for _, reason := range exclusion.Reasons {
			if reason.Module == source && reason.Constraint != "" {
				return true
			}
		}
	}
	return false
}
