package main

import (
	"fmt"
	"github.com/google/go-safeweb/safesql"
)

func must(ok bool) {
	if !ok {
		panic("baseline invariant")
	}
}
func main() {
	a := safesql.New("SELECT 1")
	b := safesql.New("SELECT 2")
	c := safesql.TrustedSQLStringJoin([]safesql.TrustedSQLString{a, b}, safesql.New("; "))
	must(c.String() == "SELECT 1; SELECT 2")
	fmt.Println("TRUSTED SQL literal-only join=2")
}
