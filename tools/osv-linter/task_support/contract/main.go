package main

import (
	"fmt"
	"github.com/ossf/osv-schema/tools/osv-linter/internal"
	"strings"
)

func must(ok bool, label string) {
	if !ok {
		panic("OSV DAG applicability: " + label)
	}
}
func id(n int) string { return fmt.Sprintf("%040x", n) }
func main() {
	root, introduced, fixed, still, shallow := id(1), id(2), id(3), id(4), id(5)
	const repo = "https://example.invalid/project"
	graph := map[string][]string{
		root: nil, introduced: {root}, fixed: {introduced}, still: {introduced}, shallow: {id(9)},
	}
	evaluator, err := internal.NewGitRangeEvaluator(graph)
	must(err == nil && evaluator != nil, "build branch with an explicit shallow edge")
	advisory := []byte(fmt.Sprintf(`{"id":"x_qa-local-commit-range","modified":"2025-01-02T00:00:00Z","affected":[{"versions":["0.0.0-demo"],"ranges":[{"type":"GIT","repo":%q,"events":[{"introduced":%q},{"fixed":%q}]}]}]}`, repo, introduced, fixed))
	commits := []string{root, introduced, fixed, still, shallow}
	results, err := evaluator.Assess(advisory, repo, commits)
	must(err == nil && len(results) == 5, "assess all named commits")
	expected := []string{"unaffected", "affected", "unaffected", "affected", "unknown"}
	for i, want := range expected {
		must(results[i].Commit == commits[i] && results[i].Status == want, "branch, fix, or shallow decision: "+want)
		must(len(results[i].Ranges) == 1, "must retain range evidence")
	}
	_, err = internal.NewGitRangeEvaluator(map[string][]string{root: {introduced}, introduced: {root}})
	must(err != nil, "reject cycles")
	malformed := []byte(strings.Replace(string(advisory), fixed, "not-a-commit", 1))
	bad, err := evaluator.Assess(malformed, repo, []string{still})
	must(err != nil && len(bad) == 0, "invalid advisory cannot produce findings")
	fmt.Println("OSV_GIT branch, shallow and malformed inputs bound")
}
