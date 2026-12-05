// Command demo-snapshot prints the JSON the browser would render for one demo
// input. It exists so the UI payload can be inspected without a running port.
package main

import (
	"encoding/json"
	"flag"
	"fmt"
	"os"

	"regressloc/internal/regressloc"
)

func main() {
	which := flag.String("demo", "normal", "normal|counterexample|recovery")
	flag.Parse()

	demos := map[string]struct {
		Parents map[string][]string
		Good    []string
		Bad     []string
		Oracle  map[string]string
	}{
		"normal": {
			Parents: map[string][]string{"r": {}, "a": {"r"}, "b": {"a"}, "z": {"b"}},
			Good:    []string{"r"}, Bad: []string{"z"},
			Oracle: map[string]string{"a": "pass", "b": "fail"},
		},
		"counterexample": {
			Parents: map[string][]string{"r": {}, "a": {"r"}, "b": {"r"}, "z": {"a", "b"}},
			Good:    []string{"r"}, Bad: []string{"a", "b", "z"},
		},
		"recovery": {
			Parents: map[string][]string{"r": {}, "a": {"r"}, "z": {"a"}},
			Good:    []string{"z"}, Bad: []string{"a"},
		},
	}
	d, ok := demos[*which]
	if !ok {
		fmt.Fprintln(os.Stderr, "unknown demo")
		os.Exit(2)
	}
	oracle := map[string]regressloc.Verdict{}
	for id, raw := range d.Oracle {
		v, _ := regressloc.ParseVerdict(raw)
		oracle[id] = v
	}
	sess, err := regressloc.NewSessionWithOracle(d.Parents, d.Good, d.Bad, nil, oracle)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	enc := json.NewEncoder(os.Stdout)
	enc.SetIndent("", "  ")
	_ = enc.Encode(sess.Snapshot())
}
