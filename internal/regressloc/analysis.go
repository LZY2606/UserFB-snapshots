package regressloc

import (
	"encoding/json"
	"fmt"
	"sort"
	"strings"
)

// Verdict is what the user knows about a commit.
type Verdict int

const (
	Unknown Verdict = iota
	Pass
	Fail
)

func (v Verdict) String() string {
	switch v {
	case Pass:
		return "pass"
	case Fail:
		return "fail"
	default:
		return "unknown"
	}
}

// MarshalJSON renders a verdict as its readable string.
func (v Verdict) MarshalJSON() ([]byte, error) { return json.Marshal(v.String()) }

// UnmarshalJSON accepts the readable string (or a legacy integer).
func (v *Verdict) UnmarshalJSON(data []byte) error {
	var s string
	if err := json.Unmarshal(data, &s); err == nil {
		parsed, perr := ParseVerdict(s)
		if perr != nil || parsed == Unknown {
			return fmt.Errorf("无效测试结果 %q", s)
		}
		*v = parsed
		return nil
	}
	var n int
	if err := json.Unmarshal(data, &n); err != nil {
		return err
	}
	if Verdict(n) != Pass && Verdict(n) != Fail {
		return fmt.Errorf("无效测试结果 %d", n)
	}
	*v = Verdict(n)
	return nil
}

// ParseVerdict accepts "pass"/"good"/"PASS"/"fail"/"bad"/"FAIL".
func ParseVerdict(s string) (Verdict, error) {
	switch strings.ToLower(strings.TrimSpace(s)) {
	case "pass", "good", "ok":
		return Pass, nil
	case "fail", "bad", "error":
		return Fail, nil
	case "", "unknown", "untested":
		return Unknown, nil
	default:
		return Unknown, fmt.Errorf("未知测试结果 %q（应为 pass 或 fail）", s)
	}
}

// Facts is the set of observed results plus explicitly skipped nodes.
type Facts struct {
	Verdicts map[string]Verdict `json:"verdicts"`
	Skipped  map[string]bool    `json:"skipped"`
}

// factsWire is the stable JSON shape: verdicts as "pass"/"fail" strings.
type factsWire struct {
	Verdicts map[string]string `json:"verdicts"`
	Skipped  []string          `json:"skipped"`
}

// MarshalJSON emits verdicts as readable strings and skipped as a sorted list.
func (f Facts) MarshalJSON() ([]byte, error) {
	w := factsWire{Verdicts: map[string]string{}, Skipped: []string{}}
	for k, v := range f.Verdicts {
		if v == Unknown {
			continue
		}
		w.Verdicts[k] = v.String()
	}
	for k := range f.Skipped {
		w.Skipped = append(w.Skipped, k)
	}
	sort.Strings(w.Skipped)
	return json.Marshal(w)
}

// UnmarshalJSON restores the string form written by MarshalJSON.
func (f *Facts) UnmarshalJSON(data []byte) error {
	var w factsWire
	if err := json.Unmarshal(data, &w); err != nil {
		return err
	}
	f.Verdicts = map[string]Verdict{}
	f.Skipped = map[string]bool{}
	for k, raw := range w.Verdicts {
		v, err := ParseVerdict(raw)
		if err != nil || v == Unknown {
			return fmt.Errorf("保存数据含无效结果 %q", raw)
		}
		f.Verdicts[k] = v
	}
	for _, k := range w.Skipped {
		f.Skipped[k] = true
	}
	return nil
}

// NewFacts builds a facts value, validating references against the graph.
func NewFacts(g *Graph, good, bad, skipped []string) (*Facts, error) {
	f := &Facts{Verdicts: map[string]Verdict{}, Skipped: map[string]bool{}}
	for _, id := range good {
		if !g.Has(id) {
			return nil, fmt.Errorf("已知通过节点 %q 不在图中", id)
		}
		if f.Verdicts[id] == Fail {
			return nil, fmt.Errorf("节点 %q 同时被标记为通过和失败", id)
		}
		f.Verdicts[id] = Pass
	}
	for _, id := range bad {
		if !g.Has(id) {
			return nil, fmt.Errorf("已知失败节点 %q 不在图中", id)
		}
		if f.Verdicts[id] == Pass {
			return nil, fmt.Errorf("节点 %q 同时被标记为通过和失败", id)
		}
		f.Verdicts[id] = Fail
	}
	for _, id := range skipped {
		if !g.Has(id) {
			return nil, fmt.Errorf("跳过的节点 %q 不在图中", id)
		}
		f.Skipped[id] = true
	}
	return f, nil
}

// Clone returns a deep copy.
func (f *Facts) Clone() *Facts {
	out := &Facts{Verdicts: make(map[string]Verdict, len(f.Verdicts)), Skipped: make(map[string]bool, len(f.Skipped))}
	for k, v := range f.Verdicts {
		out.Verdicts[k] = v
	}
	for k, v := range f.Skipped {
		out.Skipped[k] = v
	}
	return out
}

// Conflict describes why the monotone hypothesis (one introduction, every
// descendant fails) contradicts the observed facts.
type Conflict struct {
	Nodes []string `json:"nodes"`
	Path  []string `json:"path"`
	Note  string   `json:"note"`
}

// Branch is one simulated outcome of testing a node.
type Branch struct {
	Result     string    `json:"result"`
	Feasible   bool      `json:"feasible"`
	Count      int       `json:"count"`
	Candidates []string  `json:"candidates"`
	Added      []string  `json:"added"`
	Removed    []string  `json:"removed"`
	Note       string    `json:"note"`
	Conflict   *Conflict `json:"conflict,omitempty"`
}

// Option is the full two-branch deliberation for one testable node.
type Option struct {
	Node        string `json:"node"`
	Pass        Branch `json:"pass"`
	Fail        Branch `json:"fail"`
	WorstSize   int    `json:"worstSize"`
	SumSize     int    `json:"sumSize"`
	Distinguish bool   `json:"distinguish"`
	Explanation string `json:"explanation"`
}

// Recommendation is the chosen next test plus the reasons for the choice.
type Recommendation struct {
	Node        string `json:"node"`
	WorstSize   int    `json:"worstSize"`
	SumSize     int    `json:"sumSize"`
	Pass        Branch `json:"pass"`
	Fail        Branch `json:"fail"`
	Explanation string `json:"explanation"`
}

// Analysis is the complete, deterministic result for one investigation state.
type Analysis struct {
	Consistent      bool            `json:"consistent"`
	Conflict        *Conflict       `json:"conflict,omitempty"`
	Scope           []string        `json:"scope"`
	Candidates      []string        `json:"candidates"`
	Confirmed       []string        `json:"confirmed"`
	Eligible        []string        `json:"eligible"`
	Options         []Option        `json:"options"`
	Recommendation  *Recommendation `json:"recommendation,omitempty"`
	Distinguishable bool            `json:"distinguishable"`
	Unique          bool            `json:"unique"`
	Message         string          `json:"message"`
}

// Analyze computes the candidate set and the recommended next test.
func Analyze(g *Graph, facts *Facts) Analysis {
	if facts == nil {
		facts = &Facts{Verdicts: map[string]Verdict{}, Skipped: map[string]bool{}}
	}
	goodC, badC := closures(g, facts)
	a := Analysis{}

	// Step 1: does the observed data support the monotone hypothesis at all?
	if nodes := sortedIntersection(goodC, badC); len(nodes) > 0 {
		a.Consistent = false
		a.Conflict = buildConflict(g, facts, nodes)
		a.Message = "已知事实与“一次引入后所有后代失败”的单调假设冲突；矛盾路径已标出，不能强行选一个罪魁。"
		a.Scope = []string{}
		a.Candidates = []string{}
		a.Confirmed = []string{}
		a.Eligible = []string{}
		a.Options = []Option{}
		return a
	}
	a.Consistent = true

	// Investigation scope: ancestor closures of every known failed node.
	scopeSet := map[string]bool{}
	for id, v := range facts.Verdicts {
		if v != Fail {
			continue
		}
		for _, anc := range g.AncestorClosure(id) {
			scopeSet[anc] = true
		}
	}
	a.Scope = sortedKeys(scopeSet)

	// Candidate: inside scope, not implied good, and no direct parent implied bad.
	// The latter also covers every proper ancestor because the bad closure is
	// closed downwards. A consistent completion exists by construction:
	// ancestors good, the candidate failed, descendants failed.
	for _, c := range a.Scope {
		if goodC[c] {
			continue
		}
		ok := true
		for _, p := range g.Parents[c] {
			if badC[p] {
				ok = false
				break
			}
		}
		if ok {
			a.Candidates = append(a.Candidates, c)
		}
	}
	if a.Candidates == nil {
		a.Candidates = []string{}
	}

	// Directly confirmed first-bad points: observed failed and every parent
	// already known to pass (observed or implied by a passing descendant).
	for _, c := range g.Nodes {
		if facts.Verdicts[c] != Fail {
			continue
		}
		confirmed := true
		for _, p := range g.Parents[c] {
			if !goodC[p] {
				confirmed = false
				break
			}
		}
		if confirmed {
			a.Confirmed = append(a.Confirmed, c)
		}
	}
	if a.Confirmed == nil {
		a.Confirmed = []string{}
	}

	// Untested, unskipped nodes within scope.
	for _, c := range a.Scope {
		if facts.Verdicts[c] == Unknown && !facts.Skipped[c] {
			a.Eligible = append(a.Eligible, c)
		}
	}
	if a.Eligible == nil {
		a.Eligible = []string{}
	}

	// Deliberate both outcomes for every eligible node.
	for _, c := range a.Eligible {
		a.Options = append(a.Options, oracle(g, facts, c, a.Candidates))
	}
	if a.Options == nil {
		a.Options = []Option{}
	}

	// Only tests whose two outcomes are both possible and lead to different
	// candidate sets are actually distinguishable.
	var bestOpt *Option
	for i := range a.Options {
		opt := a.Options[i]
		if !opt.Distinguish {
			continue
		}
		if bestOpt == nil || better(opt, *bestOpt) {
			o := opt
			bestOpt = &o
		}
	}
	if bestOpt != nil {
		r := Recommendation{
			Node: bestOpt.Node, WorstSize: bestOpt.WorstSize, SumSize: bestOpt.SumSize,
			Pass: bestOpt.Pass, Fail: bestOpt.Fail,
			Explanation: fmt.Sprintf("测试 %s：通过后尚存候选 %d 个，失败后尚存候选 %d 个；最坏情况 %d，两边之和 %d。",
				bestOpt.Node, bestOpt.Pass.Count, bestOpt.Fail.Count, bestOpt.WorstSize, bestOpt.SumSize),
		}
		pick := &r
		a.Distinguishable = true
		a.Recommendation = pick
		a.Unique = len(a.Candidates) == 1
		if a.Unique {
			a.Message = fmt.Sprintf("尚存候选集合仅含 %s；仍可测试 %s 以确认边界。", a.Candidates[0], pick.Node)
		} else {
			a.Message = fmt.Sprintf("推荐测试 %s：最坏候选集合大小 %d，两边大小之和 %d（平局按节点 ID）。",
				pick.Node, pick.WorstSize, pick.SumSize)
		}
		return a
	}

	// No distinguishable untested node.
	a.Distinguishable = false
	a.Unique = len(a.Candidates) == 1
	switch {
	case len(a.Candidates) == 0 && len(a.Scope) == 0:
		a.Message = "尚无已知失败节点；请先标记至少一个已知失败的提交。"
	case len(a.Candidates) == 0:
		a.Message = "调查范围内没有候选首坏点；请检查输入或矛盾信息。"
	case a.Unique:
		a.Message = fmt.Sprintf("没有可区分的未测试节点；尚存候选集合仅含 %s，该节点即为唯一可能的首坏点。", a.Candidates[0])
	default:
		a.Message = fmt.Sprintf("没有可区分的未测试节点；尚存候选集合为 %s，无法在此集合内做出唯一定位。",
			strings.Join(a.Candidates, "、"))
	}
	return a
}

func better(candidate, current Option) bool {
	if candidate.WorstSize != current.WorstSize {
		return candidate.WorstSize < current.WorstSize
	}
	if candidate.SumSize != current.SumSize {
		return candidate.SumSize < current.SumSize
	}
	return candidate.Node < current.Node
}

func oracle(g *Graph, facts *Facts, node string, current []string) Option {
	opt := Option{Node: node}
	opt.Pass = simulate(g, facts, node, Pass, current)
	opt.Fail = simulate(g, facts, node, Fail, current)
	opt.WorstSize = opt.Pass.Count
	if opt.Fail.Count > opt.WorstSize {
		opt.WorstSize = opt.Fail.Count
	}
	opt.SumSize = opt.Pass.Count + opt.Fail.Count
	opt.Distinguish = opt.Pass.Feasible && opt.Fail.Feasible && !sameSet(opt.Pass.Candidates, opt.Fail.Candidates)
	if !opt.Pass.Feasible && !opt.Fail.Feasible {
		opt.Explanation = fmt.Sprintf("测试 %s 的两种结果都与已知事实冲突，不可行。", node)
	} else if opt.Pass.Feasible && !opt.Fail.Feasible {
		opt.Explanation = fmt.Sprintf("测试 %s：通过则候选集合变为 %s；失败与已知事实矛盾（不可行，分支候选数记 0）。",
			node, setText(opt.Pass.Candidates))
	} else if !opt.Pass.Feasible && opt.Fail.Feasible {
		opt.Explanation = fmt.Sprintf("测试 %s：失败则候选集合变为 %s；通过则与已知事实矛盾（不可行，分支候选数记 0）。",
			node, setText(opt.Fail.Candidates))
	} else {
		opt.Explanation = fmt.Sprintf("测试 %s：通过后候选集合 %s（%d 个），失败后候选集合 %s（%d 个）。",
			node, setText(opt.Pass.Candidates), opt.Pass.Count, setText(opt.Fail.Candidates), opt.Fail.Count)
	}
	return opt
}

// SimulateResult applies one hypothetical outcome to the facts and reports the
// resulting candidate set. A result that contradicts the observed facts is
// infeasible and is reported with a candidate count of zero.
func SimulateResult(g *Graph, facts *Facts, node string, result Verdict) Branch {
	if facts == nil {
		facts = &Facts{Verdicts: map[string]Verdict{}, Skipped: map[string]bool{}}
	}
	goodC, badC := closures(g, facts)
	return simulate(g, facts, node, result, candidatesOf(g, facts, goodC, badC))
}

func simulate(g *Graph, facts *Facts, node string, result Verdict, current []string) Branch {
	b := Branch{Result: result.String()}
	next := facts.Clone()
	next.Verdicts[node] = result
	goodC, badC := closures(g, next)
	if nodes := sortedIntersection(goodC, badC); len(nodes) > 0 {
		b.Feasible = false
		b.Count = 0
		b.Candidates = []string{}
		b.Conflict = buildConflict(g, next, nodes)
		b.Note = "该结果与已知事实矛盾，分支不可行，候选数视为 0"
		if result == Pass {
			b.Note = "通过该节点会使某个已知失败的后代与“后代全部失败”冲突，分支不可行，候选数视为 0"
		} else {
			b.Note = "失败该节点会使某个已知通过的后代与“一次引入”冲突，分支不可行，候选数视为 0"
		}
		b.Removed = append([]string(nil), current...)
		b.Added = []string{}
		return b
	}
	b.Feasible = true
	b.Candidates = candidatesOf(g, next, goodC, badC)
	b.Count = len(b.Candidates)
	b.Added, b.Removed = diff(current, b.Candidates)
	if result == Pass {
		b.Note = fmt.Sprintf("通过后候选集合为 %s（%d 个）", setText(b.Candidates), b.Count)
	} else {
		b.Note = fmt.Sprintf("失败后候选集合为 %s（%d 个）", setText(b.Candidates), b.Count)
	}
	if len(b.Added) > 0 {
		b.Note += "；新增 " + strings.Join(b.Added, "、")
	}
	if len(b.Removed) > 0 {
		b.Note += "；移除 " + strings.Join(b.Removed, "、")
	}
	return b
}

func candidatesOf(g *Graph, facts *Facts, goodC, badC map[string]bool) []string {
	scopeSet := map[string]bool{}
	for id, v := range facts.Verdicts {
		if v != Fail {
			continue
		}
		for _, anc := range g.AncestorClosure(id) {
			scopeSet[anc] = true
		}
	}
	out := []string{}
	for _, c := range sortedKeys(scopeSet) {
		if goodC[c] {
			continue
		}
		ok := true
		for _, p := range g.Parents[c] {
			if badC[p] {
				ok = false
				break
			}
		}
		if ok {
			out = append(out, c)
		}
	}
	return out
}

func closures(g *Graph, facts *Facts) (goodC, badC map[string]bool) {
	goodC = map[string]bool{}
	badC = map[string]bool{}
	for id, v := range facts.Verdicts {
		switch v {
		case Pass:
			for _, n := range g.AncestorClosure(id) {
				goodC[n] = true
			}
		case Fail:
			for _, n := range g.DescendantClosure(id) {
				badC[n] = true
			}
		}
	}
	return goodC, badC
}

// buildConflict picks the lexicographically first doubly-marked node and
// renders a contradiction path: known-failed ancestor -> witness -> known-passing descendant.
func buildConflict(g *Graph, facts *Facts, nodes []string) *Conflict {
	c := &Conflict{Nodes: append([]string(nil), nodes...)}
	for _, x := range nodes {
		var badSource, goodSource string
		badNodes := sortedByVerdict(g, facts, Fail)
		for _, b := range badNodes {
			if b == x || g.IsAncestor(b, x) {
				badSource = b
				break
			}
		}
		goodNodes := sortedByVerdict(g, facts, Pass)
		for _, p := range goodNodes {
			if p == x || g.IsAncestor(x, p) {
				goodSource = p
				break
			}
		}
		if badSource == "" || goodSource == "" {
			badSource, goodSource = x, x
		}
		path := []string{}
		if badSource != x {
			path = append(path, g.Path(badSource, x)...)
		} else {
			path = append(path, x)
		}
		if goodSource != x {
			leg := g.Path(x, goodSource)
			if len(leg) > 0 {
				path = append(path, leg[1:]...)
			}
		}
		c.Path = path
		if badSource == x && goodSource == x {
			c.Note = fmt.Sprintf("节点 %s 同时被标记为通过和失败。", x)
		} else {
			c.Note = fmt.Sprintf("已标记失败的 %s 要求其后代均为失败，但路径 %s 上的 %s 已标记为通过。",
				badSource, strings.Join(c.Path, "→"), goodSource)
		}
		return c
	}
	c.Path = []string{}
	return c
}

func sortedByVerdict(g *Graph, facts *Facts, want Verdict) []string {
	var out []string
	for _, id := range g.Nodes {
		if facts.Verdicts[id] == want {
			out = append(out, id)
		}
	}
	return out
}

func sortedIntersection(a, b map[string]bool) []string {
	out := []string{}
	for k := range a {
		if b[k] {
			out = append(out, k)
		}
	}
	sort.Strings(out)
	return out
}

func sortedKeys(m map[string]bool) []string {
	out := make([]string, 0, len(m))
	for k := range m {
		out = append(out, k)
	}
	sort.Strings(out)
	return out
}

func diff(before, after []string) (added, removed []string) {
	bset := map[string]bool{}
	for _, x := range before {
		bset[x] = true
	}
	aset := map[string]bool{}
	for _, x := range after {
		aset[x] = true
	}
	added = []string{}
	removed = []string{}
	for _, x := range after {
		if !bset[x] {
			added = append(added, x)
		}
	}
	for _, x := range before {
		if !aset[x] {
			removed = append(removed, x)
		}
	}
	return added, removed
}

func sameSet(a, b []string) bool {
	if len(a) != len(b) {
		return false
	}
	aset := map[string]bool{}
	for _, x := range a {
		aset[x] = true
	}
	for _, x := range b {
		if !aset[x] {
			return false
		}
	}
	return true
}

func setText(items []string) string {
	if len(items) == 0 {
		return "{}"
	}
	return "{" + strings.Join(items, "、") + "}"
}
