package regressloc

import (
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"time"
)

// EventKind labels one entry in the append-only investigation history.
type EventKind string

const (
	EventTest      EventKind = "test"
	EventRelease   EventKind = "release"
	EventSkip      EventKind = "skip"
	EventUnskip    EventKind = "unskip"
	EventCancel    EventKind = "cancel"
	EventGraphEdit EventKind = "graph-edit"
	EventSave      EventKind = "save"
)

// Event is an append-only record. Old observations never disappear; a graph
// edit moves the then-current facts into history as a snapshot. The Decision
// field preserves the two-outcome reasoning that led to a recorded test.
type Event struct {
	At              string              `json:"at"`
	Kind            EventKind           `json:"kind"`
	Node            string              `json:"node,omitempty"`
	Verdict         string              `json:"verdict,omitempty"`
	PreviousVerdict string              `json:"previousVerdict,omitempty"`
	Note            string              `json:"note,omitempty"`
	Facts           *Facts              `json:"facts,omitempty"`
	Graph           map[string][]string `json:"graph,omitempty"`
	GraphVer        int                 `json:"graphVersion,omitempty"`
	Decision        *Option             `json:"decision,omitempty"`
	Before          []string            `json:"beforeCandidates,omitempty"`
	After           []string            `json:"afterCandidates,omitempty"`
}

// Session holds the live investigation. It is safe to serialize as JSON.
// Oracle, when supplied at load time, is a manually releasable result map:
// the analyst may "release" one tested node at a time instead of guessing.
// It is advisory only — nothing is recorded until a release is applied.
type Session struct {
	ID           string              `json:"id"`
	Graph        map[string][]string `json:"graph"`
	Facts        *Facts              `json:"facts"`
	History      []Event             `json:"history"`
	GraphVersion int                 `json:"graphVersion"`
	CreatedAt    string              `json:"createdAt"`
	UpdatedAt    string              `json:"updatedAt"`
	Oracle       map[string]Verdict  `json:"oracle,omitempty"`
	Released     map[string]bool     `json:"released,omitempty"`
}

// Snapshot is the session plus its computed analysis.
type Snapshot struct {
	Session    *Session         `json:"session"`
	Analysis   Analysis         `json:"analysis"`
	Releasable []ReleasableNode `json:"releasable"`
}

// ReleasableNode describes one manually-releasable result that has not been
// released yet. The value is shown so the analyst can release it on purpose.
type ReleasableNode struct {
	Node    string `json:"node"`
	Verdict string `json:"verdict"`
}

const (
	// MaxInvestigationNodes is the documented ceiling for one unfinished
	// investigation. The analysis stays polynomial well beyond it; the ceiling
	// keeps the UI and the audit trail readable.
	MaxInvestigationNodes = 30
)

func checkNodeLimit(g *Graph) error {
	if len(g.Nodes) > MaxInvestigationNodes {
		return fmt.Errorf("未完成调查最多 %d 个节点，当前 %d 个；请拆分调查", MaxInvestigationNodes, len(g.Nodes))
	}
	return nil
}

// NewSession validates the input graph and facts and records the origin.
func NewSession(parents map[string][]string, good, bad, skipped []string) (*Session, error) {
	return NewSessionWithOracle(parents, good, bad, skipped, nil)
}

// NewSessionWithOracle additionally accepts a manually-releasable result map.
// Oracle values are validated against the graph but are NOT recorded as facts
// until the caller releases them one at a time.
func NewSessionWithOracle(parents map[string][]string, good, bad, skipped []string, oracle map[string]Verdict) (*Session, error) {
	g, err := NewGraph(parents)
	if err != nil {
		return nil, err
	}
	if err := checkNodeLimit(g); err != nil {
		return nil, err
	}
	for id, v := range oracle {
		if !g.Has(id) {
			return nil, fmt.Errorf("可释放结果引用节点 %q 不在图中", id)
		}
		if v != Pass && v != Fail {
			return nil, fmt.Errorf("可释放结果 %q 必须是 pass 或 fail", id)
		}
	}
	f, err := NewFacts(g, good, bad, skipped)
	if err != nil {
		return nil, err
	}
	now := time.Now().UTC().Format(time.RFC3339Nano)
	graphCopy := copyGraph(g.Parents)
	oracleCopy := map[string]Verdict{}
	for id, v := range oracle {
		oracleCopy[id] = v
	}
	return &Session{
		ID:           fmt.Sprintf("inv-%d", time.Now().UnixNano()),
		Graph:        graphCopy,
		Facts:        f,
		History:      []Event{},
		GraphVersion: 1,
		CreatedAt:    now,
		UpdatedAt:    now,
		Oracle:       oracleCopy,
		Released:     map[string]bool{},
	}, nil
}

// Apply records a user action and updates live facts. Cancel deliberately
// records nothing about the node's verdict: cancelling is not a skip.
func (s *Session) Apply(kind EventKind, node string, verdict Verdict, note string) error {
	g, err := NewGraph(s.Graph)
	if err != nil {
		return err
	}
	switch kind {
	case EventTest:
		if !g.Has(node) {
			return fmt.Errorf("节点 %q 不在图中", node)
		}
		if verdict != Pass && verdict != Fail {
			return fmt.Errorf("测试记录必须是通过或失败")
		}
		if s.Facts.Skipped[node] {
			return fmt.Errorf("节点 %q 已跳过；取消跳过后才能记录测试结果", node)
		}
		return s.recordResult(g, node, verdict, note, EventTest)
	case EventRelease:
		if !g.Has(node) {
			return fmt.Errorf("节点 %q 不在图中", node)
		}
		want, ok := s.Oracle[node]
		if !ok {
			return fmt.Errorf("节点 %q 没有可释放的测试结果", node)
		}
		if s.Facts.Verdicts[node] != Unknown {
			return fmt.Errorf("节点 %q 已有测试结果，不能重复释放", node)
		}
		if s.Facts.Skipped[node] {
			return fmt.Errorf("节点 %q 已跳过；取消跳过后才能释放结果", node)
		}
		s.Released[node] = true
		return s.recordResult(g, node, want, "手动释放可释放的测试结果", EventRelease)
	case EventSkip:
		if !g.Has(node) {
			return fmt.Errorf("节点 %q 不在图中", node)
		}
		if s.Facts.Verdicts[node] != Unknown {
			return fmt.Errorf("节点 %q 已有测试结果，不能跳过已测试节点", node)
		}
		before := Analyze(g, s.Facts).Candidates
		s.Facts.Skipped[node] = true
		after := Analyze(g, s.Facts).Candidates
		s.History = append(s.History, Event{
			At: now(), Kind: EventSkip, Node: node, Note: "保持未知",
			Before: before, After: after,
		})
	case EventUnskip:
		if !s.Facts.Skipped[node] {
			return fmt.Errorf("节点 %q 未被跳过", node)
		}
		before := Analyze(g, s.Facts).Candidates
		delete(s.Facts.Skipped, node)
		after := Analyze(g, s.Facts).Candidates
		s.History = append(s.History, Event{
			At: now(), Kind: EventUnskip, Node: node, Note: "取消跳过（重新可测）",
			Before: before, After: after,
		})
	case EventCancel:
		if !g.Has(node) {
			return fmt.Errorf("节点 %q 不在图中", node)
		}
		// A cancelled test releases no result: it stays unknown and is not a skip.
		cands := Analyze(g, s.Facts).Candidates
		s.History = append(s.History, Event{
			At: now(), Kind: EventCancel, Node: node, Note: note,
			Before: cands, After: cands,
		})
	default:
		return fmt.Errorf("未知操作 %q", kind)
	}
	s.UpdatedAt = now()
	return nil
}

// recordResult applies a known verdict to the live facts and archives the
// two-outcome reasoning that was available just before the result landed.
func (s *Session) recordResult(g *Graph, node string, verdict Verdict, note string, kind EventKind) error {
	before := Analyze(g, s.Facts)
	next := s.Facts.Clone()
	previous := ""
	if old := next.Verdicts[node]; old != Unknown {
		previous = old.String()
	}
	next.Verdicts[node] = verdict
	after := Analyze(g, next)
	var decision *Option
	for _, opt := range before.Options {
		if opt.Node == node {
			o := opt
			decision = &o
			break
		}
	}
	s.Facts = next
	s.History = append(s.History, Event{
		At: now(), Kind: kind, Node: node, Verdict: verdict.String(),
		PreviousVerdict: previous, Note: note,
		Decision: decision, Before: before.Candidates, After: after.Candidates,
	})
	s.UpdatedAt = now()
	return nil
}

// EditGraph replaces the DAG. Old tests only go into history: live facts are
// cleared so that later results apply to the new graph. The graph version
// increments and the history keeps both the old facts and the new graph.
// The manually-releasable oracle is kept for nodes that still exist and whose
// released results are then re-archived with the old version.
func (s *Session) EditGraph(parents map[string][]string, note string) (*Snapshot, error) {
	g, err := NewGraph(parents)
	if err != nil {
		return nil, err
	}
	if err := checkNodeLimit(g); err != nil {
		return nil, err
	}
	version := s.GraphVersion
	s.History = append(s.History, Event{
		At: now(), Kind: EventGraphEdit, Note: note, Facts: s.Facts.Clone(), GraphVer: version,
	})
	// Record the version that is actually in force after the edit.
	version++
	s.History = append(s.History, Event{
		At: now(), Kind: EventGraphEdit, Note: "新的图版本", Graph: copyGraph(g.Parents), GraphVer: version,
	})
	s.Graph = copyGraph(g.Parents)
	s.Facts = &Facts{Verdicts: map[string]Verdict{}, Skipped: map[string]bool{}}
	if s.Oracle != nil {
		kept := map[string]Verdict{}
		for id, v := range s.Oracle {
			if g.Has(id) {
				kept[id] = v
			}
		}
		s.Oracle = kept
	}
	s.Released = map[string]bool{}
	s.GraphVersion = version
	s.UpdatedAt = now()
	return s.Snapshot(), nil
}

// Analyze computes the current answer.
func (s *Session) Analyze() (Analysis, error) {
	g, err := NewGraph(s.Graph)
	if err != nil {
		return Analysis{}, err
	}
	return Analyze(g, s.Facts), nil
}

// Snapshot bundles state and analysis.
func (s *Session) Snapshot() *Snapshot {
	a, err := s.Analyze()
	if err != nil {
		a = Analysis{Message: err.Error()}
	}
	return &Snapshot{Session: s, Analysis: a, Releasable: s.Releasable()}
}

// Releasable lists the oracle entries not yet released, sorted by node ID.
func (s *Session) Releasable() []ReleasableNode {
	out := []ReleasableNode{}
	for id, v := range s.Oracle {
		if s.Released[id] || s.Facts.Verdicts[id] != Unknown {
			continue
		}
		out = append(out, ReleasableNode{Node: id, Verdict: v.String()})
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Node < out[j].Node })
	return out
}

// RecordSave appends a save marker to history.
func (s *Session) RecordSave(note string) {
	s.History = append(s.History, Event{At: now(), Kind: EventSave, Note: note})
	s.UpdatedAt = now()
}

// Save writes the session to path atomically.
func (s *Session) Save(path string) error {
	if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
		return err
	}
	data, err := json.MarshalIndent(s, "", "  ")
	if err != nil {
		return err
	}
	tmp := path + ".tmp"
	if err := os.WriteFile(tmp, data, 0o644); err != nil {
		return err
	}
	return os.Rename(tmp, path)
}

// LoadSession reads a session from path.
func LoadSession(path string) (*Session, error) {
	data, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	var s Session
	if err := json.Unmarshal(data, &s); err != nil {
		return nil, err
	}
	if s.Facts == nil {
		s.Facts = &Facts{Verdicts: map[string]Verdict{}, Skipped: map[string]bool{}}
	}
	if s.Released == nil {
		s.Released = map[string]bool{}
	}
	// Re-validate restored facts against the restored graph.
	g, err := NewGraph(s.Graph)
	if err != nil {
		return nil, err
	}
	if err := checkNodeLimit(g); err != nil {
		return nil, err
	}
	var good, bad, skipped []string
	for id, v := range s.Facts.Verdicts {
		switch v {
		case Pass:
			good = append(good, id)
		case Fail:
			bad = append(bad, id)
		default:
			return nil, fmt.Errorf("保存数据中节点 %q 的结果无效", id)
		}
	}
	for id := range s.Facts.Skipped {
		skipped = append(skipped, id)
	}
	checked, err := NewFacts(g, good, bad, skipped)
	if err != nil {
		return nil, err
	}
	// Restored oracle entries must reference live nodes.
	for id, v := range s.Oracle {
		if !g.Has(id) || (v != Pass && v != Fail) {
			delete(s.Oracle, id)
		}
	}
	s.Facts = checked
	if s.History == nil {
		s.History = []Event{}
	}
	return &s, nil
}

// ArchiveEntries returns all graph versions found in history, newest first.
func (s *Session) ArchiveEntries() []map[string]any {
	out := []map[string]any{}
	for i := len(s.History) - 1; i >= 0; i-- {
		e := s.History[i]
		if e.Graph == nil {
			continue
		}
		out = append(out, map[string]any{
			"at":           e.At,
			"graphVersion": e.GraphVer,
			"graph":        e.Graph,
			"note":         e.Note,
		})
	}
	return out
}

func copyGraph(in map[string][]string) map[string][]string {
	out := make(map[string][]string, len(in))
	for k, v := range in {
		out[k] = append([]string{}, v...)
		sort.Strings(out[k])
	}
	return out
}

func now() string { return time.Now().UTC().Format(time.RFC3339Nano) }
