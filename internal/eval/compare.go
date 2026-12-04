package eval

import (
	"sort"

	"boolmod/internal/model"
)

// BitValue pairs a stable port ID with its bit in an enumeration vector.
type BitValue struct {
	PortID string `json:"portId"`
	Name   string `json:"name"`
	Bit    byte   `json:"bit"`
}

// TraceNode is one expandable node of a per-side divergence tree. Path holds
// instance node IDs from the root; Pin is the local pin key; Label is a
// human-readable description. Values come solely from the wire-level
// evaluation, so editor node positions can never influence the tree.
type TraceNode struct {
	Path     []string     `json:"path"`
	Pin      string       `json:"pin"`
	Label    string       `json:"label"`
	Gate     model.Gate   `json:"gate,omitempty"`
	Value    bool         `json:"value"`
	Kind     string       `json:"kind"` // "port" | "gate" | "instance" | "input"
	Children []*TraceNode `json:"children,omitempty"`
}

// CompareReport is the full result of comparing two root versions.
type CompareReport struct {
	Compatible      bool            `json:"compatible"`
	Reason          string          `json:"reason,omitempty"`
	Equivalent      bool            `json:"equivalent"`
	Checked         int             `json:"checked"`
	InputOrder      []BitValue      `json:"inputOrder,omitempty"`
	Counterexample  []BitValue      `json:"counterexample,omitempty"`
	FirstDiffOutput string          `json:"firstDiffOutput,omitempty"`
	OldOutputs      map[string]bool `json:"oldOutputs,omitempty"`
	NewOutputs      map[string]bool `json:"newOutputs,omitempty"`
	OldTrace        *TraceNode      `json:"oldTrace,omitempty"`
	NewTrace        *TraceNode      `json:"newTrace,omitempty"`
}

// Compare exhaustively enumerates the shared input space of two compiled root
// circuits. Inputs are ordered by stable port ID and vectors are visited in
// lexicographic order (0 < 1), so the first mismatch found is the
// lexicographically smallest counterexample. Outputs are likewise ordered by
// ID when choosing the first differing output.
func Compare(oldC, newC *Compiled, oldV, newV model.Version) CompareReport {
	oldIn := idSet(oldC.inputIDs)
	newIn := idSet(newC.inputIDs)
	oldOut := idSet(oldC.outputIDs)
	newOut := idSet(newC.outputIDs)
	if !sameSet(oldIn, newIn) || !sameSet(oldOut, newOut) {
		return CompareReport{
			Compatible: false,
			Reason:     "接口不兼容：两个根版本的输入/输出端口 ID 集合不完全相同",
			Equivalent: false,
		}
	}
	inIDs := append([]string(nil), oldC.inputIDs...)
	sort.Strings(inIDs)
	outIDs := append([]string(nil), oldC.outputIDs...)
	sort.Strings(outIDs)
	names := map[string]string{}
	for _, p := range append(append([]model.Port{}, oldV.Ports...), newV.Ports...) {
		names[p.ID] = p.Name
	}

	rep := CompareReport{Compatible: true, InputOrder: make([]BitValue, 0, len(inIDs))}
	for _, id := range inIDs {
		rep.InputOrder = append(rep.InputOrder, BitValue{PortID: id, Name: names[id]})
	}

	total := 1
	n := len(inIDs)
	for i := 0; i < n; i++ {
		total *= 2
		if total > 1<<MaxEnumBits {
			rep.Compatible = false
			rep.Reason = "输入位超过枚举上限"
			return rep
		}
	}

	// k walks 0..2^n-1; input i takes bit (k >> (n-1-i)) & 1, which makes
	// increasing k enumerate bit vectors in lexicographic order.
	for k := 0; k < total; k++ {
		in := make(map[string]bool, n)
		vec := make([]BitValue, n)
		for i, id := range inIDs {
			b := byte((k >> (n - 1 - i)) & 1)
			in[id] = b == 1
			vec[i] = BitValue{PortID: id, Name: names[id], Bit: b}
		}
		oldRes, oldFrames, err := oldC.Eval(in)
		if err != nil {
			return CompareReport{Compatible: false, Reason: "旧版求值失败: " + err.Error()}
		}
		newRes, newFrames, err := newC.Eval(in)
		if err != nil {
			return CompareReport{Compatible: false, Reason: "新版求值失败: " + err.Error()}
		}
		rep.Checked = k + 1
		for _, o := range outIDs {
			if oldRes[o] != newRes[o] {
				rep.Equivalent = false
				rep.Counterexample = vec
				rep.FirstDiffOutput = o
				rep.OldOutputs = oldRes
				rep.NewOutputs = newRes
				rep.OldTrace = BuildTrace(oldC, oldFrames, o)
				rep.NewTrace = BuildTrace(newC, newFrames, o)
				return rep
			}
		}
	}
	rep.Equivalent = true
	return rep
}

// MaxEnumBits mirrors validate.MaxRootInputs and caps exhaustive enumeration.
const MaxEnumBits = 12

func idSet(ids []string) map[string]bool {
	m := map[string]bool{}
	for _, id := range ids {
		m[id] = true
	}
	return m
}

func sameSet(a, b map[string]bool) bool {
	if len(a) != len(b) {
		return false
	}
	for k := range a {
		if !b[k] {
			return false
		}
	}
	return true
}
