// Command regressloc-analyze is a small headless entry point to the same Go
// implementation the browser UI calls. It reads one JSON request on stdin and
// writes the analysis JSON to stdout. Used by test/checks.mjs.
package main

import (
	"encoding/json"
	"os"

	"regressloc/internal/regressloc"
)

type request struct {
	Parents map[string][]string `json:"parents"`
	Good    []string            `json:"good"`
	Bad     []string            `json:"bad"`
	Skipped []string            `json:"skipped"`
	Step    *stepRequest        `json:"step,omitempty"`
}

type stepRequest struct {
	Node    string `json:"node"`
	Verdict string `json:"verdict"`
}

type response struct {
	OK       bool                 `json:"ok"`
	Error    string               `json:"error,omitempty"`
	Analysis *regressloc.Analysis `json:"analysis,omitempty"`
	Step     *regressloc.Analysis `json:"stepAnalysis,omitempty"`
}

func main() {
	var req request
	if err := json.NewDecoder(os.Stdin).Decode(&req); err != nil {
		emit(response{Error: "请求无效：" + err.Error()})
		os.Exit(1)
	}
	g, err := regressloc.NewGraph(req.Parents)
	if err != nil {
		emit(response{Error: err.Error()})
		os.Exit(1)
	}
	facts, err := regressloc.NewFacts(g, req.Good, req.Bad, req.Skipped)
	if err != nil {
		emit(response{Error: err.Error()})
		os.Exit(1)
	}
	a := regressloc.Analyze(g, facts)
	out := response{OK: true, Analysis: &a}
	if req.Step != nil {
		v, verr := regressloc.ParseVerdict(req.Step.Verdict)
		if verr != nil || v == regressloc.Unknown {
			emit(response{Error: "未知测试结果"})
			os.Exit(1)
		}
		next := facts.Clone()
		next.Verdicts[req.Step.Node] = v
		a2 := regressloc.Analyze(g, next)
		out.Step = &a2
	}
	emit(out)
}

func emit(v response) {
	enc := json.NewEncoder(os.Stdout)
	enc.SetIndent("", "  ")
	_ = enc.Encode(v)
}
