package main

import (
	"fmt"
	"github.com/Masterminds/semver/v3"
	"time"
)

func must(ok bool, label string) {
	if !ok {
		panic("joint repair: " + label)
	}
}
func main() {
	at := time.Date(2025, 4, 3, 0, 0, 0, 0, time.UTC)
	rel := func(version string, requires map[string]string) semver.FixRelease {
		return semver.FixRelease{Version: version, Digest: version, ReleasedAt: at.Add(-time.Hour), Requires: requires}
	}
	a := semver.FixModule{ID: "app", Current: "1.0.0", Compatibility: "<2.0.0", Affected: []string{"<1.1.0"},
		Releases: []semver.FixRelease{rel("1.0.0", nil), rel("1.1.0", map[string]string{"core": "<2.0.0"}), rel("1.2.0", map[string]string{"core": ">=2.0.0"})}}
	b := semver.FixModule{ID: "core", Current: "1.0.0", Compatibility: "<3.0.0", Affected: []string{"<2.0.0"},
		Releases: []semver.FixRelease{rel("1.0.0", nil), rel("2.0.0", nil)}}
	good, e := semver.PlanAdvisoryFixes([]semver.FixModule{b, a}, at)
	must(e == nil && good.Status == "planned" && len(good.Selected) == 2 && good.Selected["app"] == "1.2.0" && good.Selected["core"] == "2.0.0", "locally smallest upgrade cannot satisfy a safe peer")
	a.Releases = a.Releases[:2]
	bad, e := semver.PlanAdvisoryFixes([]semver.FixModule{a, b}, at)
	must(e == nil && bad.Status == "impossible" && len(bad.Selected) == 0, "no partial plan when compatibility forces vulnerable peer")
	fmt.Println("SEMVER_JOINT compatibility and no-solution bound")
}
