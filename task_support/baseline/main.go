package main

import (
	"fmt"
	"github.com/Masterminds/semver/v3"
)

func must(ok bool) {
	if !ok {
		panic("baseline invariant")
	}
}
func main() {
	c, e := semver.NewConstraint(">= 1.2.0, < 2.0.0")
	must(e == nil && c.Check(semver.MustParse("1.3.0")) && !c.Check(semver.MustParse("2.0.0")))
	a := semver.MustParse("1.3.0+linux")
	b := semver.MustParse("1.3.0+darwin")
	must(a.Compare(b) == 0 && a.Original() != b.Original())
	fmt.Println("SEMVER in-range=1.3.0 upper=excluded metadata=equal")
}
