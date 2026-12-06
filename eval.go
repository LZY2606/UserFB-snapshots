package main

import (
	"fmt"
	"sort"
	"strings"
)

// Cone 是某个输出信号的组合数据锥轨迹，同时用于仿真展示与差异定位。
// 坐标与节点排列无关：节点身份只用稳定 ID 与层级实例路径。
type Cone struct {
	NodeKind string            `json:"nodeKind"` // output-port|input-port|gate|instance
	NodeID   string            `json:"nodeId"`
	Label    string            `json:"label,omitempty"`
	PortID   string            `json:"portId,omitempty"`
	GateKind string            `json:"gateKind,omitempty"`
	Binding  string            `json:"binding,omitempty"` // moduleId@versionId（实例）
	Value    int               `json:"value"`
	Pins     map[string]int    `json:"pins,omitempty"`    // 消费引脚值
	Drivers  map[string]*Cone  `json:"drivers,omitempty"` // 消费引脚 -> 驱动信号锥
	Inner    *Cone             `json:"inner,omitempty"`   // 实例输出：被实例化版本内该输出的锥
}

// EvalOut 是一个版本在给定输入下的求值结果。
type EvalOut struct {
	Outputs map[string]int  `json:"outputs"`
	Cones   map[string]*Cone `json:"cones"`
}

type evaluator struct {
	p     *Project
	stack []string // 当前展开路径上的 version key，用于防御性环保护
}

// Evaluate 对一个版本做无环组合求值（调用前应已通过 ValidateClosure）。
func Evaluate(p *Project, modID, verID string, inputs map[string]int) (*EvalOut, error) {
	mod := p.Modules[modID]
	if mod == nil {
		return nil, fmt.Errorf("模块 %q 不存在", modID)
	}
	v := mod.FindVersion(verID)
	if v == nil {
		return nil, fmt.Errorf("模块 %s 没有版本 %s", modID, verID)
	}
	e := &evaluator{p: p}
	return e.evalVersion(modID, verID, v, inputs)
}

func (e *evaluator) evalVersion(modID, verID string, v *Version, inputs map[string]int) (*EvalOut, error) {
	key := VersionRef{ModuleID: modID, Version: verID}.key()
	for _, k := range e.stack {
		if k == key {
			return nil, fmt.Errorf("检测到层级展开环: %s", strings.Join(append(append([]string{}, e.stack...), key), " -> "))
		}
	}
	e.stack = append(e.stack, key)
	defer func() { e.stack = e.stack[:len(e.stack)-1] }()

	driver := map[string]PinRef{}
	for _, w := range v.Wires {
		driver[sinkKey(w.To)] = w.From
	}
	memoVal := map[string]int{}
	memoCone := map[string]*Cone{}

	var evalSrc func(ref PinRef) (int, *Cone, error)
	evalSrc = func(ref PinRef) (int, *Cone, error) {
		k := pinKey(ref)
		if val, ok := memoVal[k]; ok {
			return val, memoCone[k], nil
		}
		desc, ie := resolvePin(e.p, v, ref)
		if ie != nil {
			return 0, nil, fmt.Errorf("%s", ie.Message)
		}
		if desc.Role != PinSrc {
			return 0, nil, fmt.Errorf("引脚 %s 不是驱动端", k)
		}
		var val int
		var cone *Cone

		switch desc.NodeKind {
		case "port":
			val = inputs[desc.Port.ID] // 未提供的根输入按 0（比较时全部显式枚举）
			cone = &Cone{
				NodeKind: "input-port", NodeID: desc.Port.ID,
				Label: portLabel(desc.Port), PortID: desc.Port.ID, Value: val,
			}
		case "gate":
			g := desc.Gate
			pinVals := map[string]int{}
			driverCones := map[string]*Cone{}
			for _, pin := range gateInputPins(g.Kind) {
				from, ok := driver[pinKey(PinRef{Node: g.ID, Pin: pin})]
				if !ok {
					return 0, nil, fmt.Errorf("门 %s 的输入 %s 悬空", g.ID, pin)
				}
				pv, pc, err := evalSrc(from)
				if err != nil {
					return 0, nil, err
				}
				pinVals[pin] = pv
				driverCones[pin] = pc
			}
			val = applyGate(g.Kind, pinVals)
			cone = &Cone{
				NodeKind: "gate", NodeID: g.ID, Label: g.Kind+" "+g.ID,
				GateKind: g.Kind, Value: val, Pins: pinVals, Drivers: driverCones,
			}
		case "instance":
			inst := findInstance(v, desc.Ref.Node)
			if inst == nil || desc.BoundVer == nil || desc.BoundMod == nil {
				return 0, nil, fmt.Errorf("实例 %s 绑定无法解析", desc.Ref.Node)
			}
			subIn := map[string]int{}
			subDrivers := map[string]*Cone{}
			for _, pt := range desc.BoundVer.Ports {
				if pt.Dir != DirIn {
					continue
				}
				from, ok := driver[pinKey(PinRef{Node: inst.ID, Pin: pt.ID})]
				if !ok {
					return 0, nil, fmt.Errorf("实例 %s 的输入端口 %s 悬空", inst.ID, pt.ID)
				}
				pv, pc, err := evalSrc(from)
				if err != nil {
					return 0, nil, err
				}
				subIn[pt.ID] = pv
				subDrivers[pt.ID] = pc
			}
			sub, err := e.evalVersion(desc.BoundMod.ID, inst.VersionID, desc.BoundVer, subIn)
			if err != nil {
				return 0, nil, err
			}
			outPortID := desc.Ref.Pin
			val = sub.Outputs[outPortID]
			cone = &Cone{
				NodeKind: "instance", NodeID: inst.ID, Label: instLabel(inst),
				Binding:  VersionRef{ModuleID: desc.BoundMod.ID, Version: inst.VersionID}.key(),
				Value:    val, Pins: subIn, Drivers: subDrivers, Inner: sub.Cones[outPortID],
			}
		default:
			return 0, nil, fmt.Errorf("未知节点类型 %s", desc.NodeKind)
		}
		memoVal[k] = val
		memoCone[k] = cone
		return val, cone, nil
	}

	out := &EvalOut{Outputs: map[string]int{}, Cones: map[string]*Cone{}}
	for _, pt := range v.Ports {
		if pt.Dir != DirOut {
			continue
		}
		from, ok := driver[pinKey(PinRef{Node: pt.ID, Pin: "in"})]
		if !ok {
			return nil, fmt.Errorf("输出端口 %s 未驱动", pt.ID)
		}
		val, c, err := evalSrc(from)
		if err != nil {
			return nil, err
		}
		out.Outputs[pt.ID] = val
		out.Cones[pt.ID] = &Cone{
			NodeKind: "output-port", NodeID: pt.ID, Label: portLabel(&pt),
			PortID: pt.ID, Value: val, Drivers: map[string]*Cone{"in": c},
		}
	}
	return out, nil
}

func findInstance(v *Version, id string) *Instance {
	for i := range v.Instances {
		if v.Instances[i].ID == id {
			return &v.Instances[i]
		}
	}
	return nil
}

// PathStep 是两侧版本共用的层级坐标（按稳定 ID 对齐）。
type PathStep struct {
	Kind      string `json:"kind"` // output-port|instance|gate|input-port
	NodeID    string `json:"nodeId"`
	Label     string `json:"label,omitempty"`
	PortID    string `json:"portId,omitempty"`
	BindingA  string `json:"bindingA,omitempty"`
	BindingB  string `json:"bindingB,omitempty"`
	GateKindA string `json:"gateKindA,omitempty"`
	GateKindB string `json:"gateKindB,omitempty"`
}

// DivergentNode 是沿路径找到的第一个取值不同的节点。
type DivergentNode struct {
	Step        PathStep         `json:"step"`
	ValueA      int              `json:"valueA"`
	ValueB      int              `json:"valueB"`
	PinValuesA  map[string]int   `json:"pinValuesA,omitempty"`
	PinValuesB  map[string]int   `json:"pinValuesB,omitempty"`
	Message     string           `json:"message"`
}

// DiffPath 是“第一个不同输出 -> … -> 首个分歧节点”的展开路径。
type DiffPath struct {
	Steps     []PathStep    `json:"steps"`
	Divergent DivergentNode `json:"divergent"`
}

// LocateDivergence 在两个同坐标锥树中做确定性并行遍历，定位首个分歧节点。
// 遍历顺序固定：输出包装 -> 门引脚规范序/实例输入端口 ID 序 -> 实例内部锥；
// 不依赖任何画布排列或 map 遍历顺序。
func LocateDivergence(a, b *Cone) *DiffPath {
	return walkPair(a, b)
}

func coordOf(a, b *Cone) PathStep {
	st := PathStep{Kind: a.NodeKind, NodeID: a.NodeID, Label: a.Label, PortID: a.PortID}
	if a.NodeKind == "instance" {
		st.BindingA = a.Binding
		st.BindingB = b.Binding
	}
	if a.NodeKind == "gate" {
		st.GateKindA = a.GateKind
		st.GateKindB = b.GateKind
	}
	return st
}

func walkPair(a, b *Cone) *DiffPath {
	if a == nil || b == nil {
		return nil
	}
	type child struct {
		key string
		ca  *Cone
		cb  *Cone
	}
	var children []child

	switch a.NodeKind {
	case "output-port":
		if b.NodeKind == "output-port" {
			children = append(children, child{"in", a.Drivers["in"], b.Drivers["in"]})
		}
	case "gate":
		if b.NodeKind == "gate" {
			for _, pin := range gatePairPinOrder(a.GateKind, b.GateKind, a.Pins, b.Pins) {
				children = append(children, child{pin, a.Drivers[pin], b.Drivers[pin]})
			}
		}
	case "instance":
		if b.NodeKind == "instance" {
			pins := sortedPinKeys(a.Pins)
			for _, pin := range pins {
				children = append(children, child{pin, a.Drivers[pin], b.Drivers[pin]})
			}
			children = append(children, child{"__inner__", a.Inner, b.Inner})
		}
	}

	for _, ch := range children {
		if ch.ca == nil || ch.cb == nil {
			continue
		}
		if sub := walkPair(ch.ca, ch.cb); sub != nil {
			st := coordOf(a, b)
			sub.Steps = append([]PathStep{st}, sub.Steps...)
			return sub
		}
	}

	if a.Value != b.Value {
		st := coordOf(a, b)
		msg := fmt.Sprintf("节点 %s 的输出在两侧不同：旧版=%d，新版=%d", st.NodeID, a.Value, b.Value)
		if a.NodeKind == "gate" && a.GateKind != b.GateKind {
			msg = fmt.Sprintf("门 %s 类型不同：旧版 %s 输出 %d，新版 %s 输出 %d",
				st.NodeID, a.GateKind, a.Value, b.GateKind, b.Value)
		} else if a.NodeKind == "instance" && a.Binding != b.Binding {
			msg = fmt.Sprintf("实例 %s 绑定版本不同：旧版 %s 输出 %d，新版 %s 输出 %d",
				st.NodeID, a.Binding, a.Value, b.Binding, b.Value)
		}
		return &DiffPath{
			Steps: []PathStep{st},
			Divergent: DivergentNode{
				Step: st, ValueA: a.Value, ValueB: b.Value,
				PinValuesA: a.Pins, PinValuesB: b.Pins, Message: msg,
			},
		}
	}
	return nil
}

func gatePairPinOrder(ka, kb string, pa, pb map[string]int) []string {
	order := []string{"in1", "in2", "in"}
	seen := map[string]bool{}
	var out []string
	for _, p := range order {
		if _, ok := pa[p]; ok {
			seen[p] = true
			out = append(out, p)
		}
		if _, ok := pb[p]; ok && !seen[p] {
			seen[p] = true
			out = append(out, p)
		}
	}
	_ = ka
	_ = kb
	return out
}

func sortedPinKeys(m map[string]int) []string {
	ks := make([]string, 0, len(m))
	for k := range m {
		ks = append(ks, k)
	}
	sort.Strings(ks)
	return ks
}

// Counterexample 是字典序最小反例。
type Counterexample struct {
	Vector     string         `json:"vector"` // 按 InputOrder 排列的 0/1 位串
	Bits       []int          `json:"bits"`
	Assignment map[string]int `json:"assignment"`
	Index      int            `json:"index"` // 对应的二进制掩码（首位为最高位）
}

// FirstDifference 描述首个不同输出及其路径与双侧轨迹。
type FirstDifference struct {
	OutputID   string    `json:"outputId"`
	OutputName string    `json:"outputName"`
	ValueA     int       `json:"valueA"`
	ValueB     int       `json:"valueB"`
	Path       *DiffPath `json:"path"`
	TraceA     *Cone     `json:"traceA"`
	TraceB     *Cone     `json:"traceB"`
}

// CompareResult 是两个同模块版本的比较结论。
type CompareResult struct {
	Equivalent     bool              `json:"equivalent"`
	Checked        int               `json:"checked"` // 到出结论为止枚举的输入组数
	Total          int               `json:"total"`   // 共同输入端口对应的全部组合数 2^n
	InputOrder     []string          `json:"inputOrder"`
	InputNames     map[string]string `json:"inputNames"`
	OutputOrder    []string          `json:"outputOrder"`
	OutputNames    map[string]string `json:"outputNames"`
	Counterexample *Counterexample   `json:"counterexample,omitempty"`
	FirstDiff      *FirstDifference  `json:"firstDifference,omitempty"`
}

// CompareVersions 按相同端口 ID 对齐两个版本，枚举全部输入，返回等价结论或字典序最小反例。
func CompareVersions(p *Project, moduleID, aID, bID string) (*CompareResult, []Issue) {
	mod := p.Modules[moduleID]
	if mod == nil {
		return nil, []Issue{issuef("unknown_module", fmt.Sprintf("模块 %q 不存在", moduleID))}
	}
	va := mod.FindVersion(aID)
	vb := mod.FindVersion(bID)
	if va == nil {
		return nil, []Issue{issuef("version_not_found", fmt.Sprintf("模块 %s 没有版本 %s", moduleID, aID))}
	}
	if vb == nil {
		return nil, []Issue{issuef("version_not_found", fmt.Sprintf("模块 %s 没有版本 %s", moduleID, bID))}
	}

	inA := sortedPortIDs(va.Ports, DirIn)
	inB := sortedPortIDs(vb.Ports, DirIn)
	outA := sortedPortIDs(va.Ports, DirOut)
	outB := sortedPortIDs(vb.Ports, DirOut)
	if !sameStrings(inA, inB) || !sameStrings(outA, outB) {
		is := issuef("interface_mismatch",
			"两个根版本的输入/输出端口 ID 集合必须完全相同（按稳定 ID 对齐，名称不参与）")
		is.Details = map[string]string{
			"inputsOnlyInA":  strings.Join(missingIDs(inA, inB), ","),
			"inputsOnlyInB":  strings.Join(missingIDs(inB, inA), ","),
			"outputsOnlyInA": strings.Join(missingIDs(outA, outB), ","),
			"outputsOnlyInB": strings.Join(missingIDs(outB, outA), ","),
		}
		return nil, []Issue{is}
	}
	n := len(inA)
	if n > MaxCompareInputs {
		return nil, []Issue{issuef("too_many_inputs",
			fmt.Sprintf("输入端口 %d 超过枚举上限 %d", n, MaxCompareInputs))}
	}

	// 展开实例前先检查版本依赖图与全部连线/悬空/环。
	if issues := ValidateClosure(p, moduleID, aID, nil); len(issues) > 0 {
		return nil, issues
	}
	if issues := ValidateClosure(p, moduleID, bID, nil); len(issues) > 0 {
		return nil, issues
	}

	res := &CompareResult{
		InputOrder:  inA,
		InputNames:  portNameMap(va.Ports),
		OutputOrder: outA,
		OutputNames: portNameMap(va.Ports),
		Total:       1 << n,
	}

	for mask := 0; mask < 1<<n; mask++ {
		assign := map[string]int{}
		bits := make([]int, n)
		for i, id := range inA {
			// 第一个端口 ID 是位向量最高位：mask 升序即位向量字典序（0<1）。
			bit := (mask >> (n - 1 - i)) & 1
			assign[id] = bit
			bits[i] = bit
		}
		ea, errA := Evaluate(p, moduleID, aID, assign)
		if errA != nil {
			return nil, []Issue{issuef("eval_error", "版本 "+aID+" 求值失败: "+errA.Error())}
		}
		eb, errB := Evaluate(p, moduleID, bID, assign)
		if errB != nil {
			return nil, []Issue{issuef("eval_error", "版本 "+bID+" 求值失败: "+errB.Error())}
		}
		for _, oid := range outA { // 输出同样按 ID 排序，首个差异输出与节点排列无关
			if ea.Outputs[oid] == eb.Outputs[oid] {
				continue
			}
			ce := &Counterexample{
				Vector:     bitsToString(bits),
				Bits:       bits,
				Assignment: assign,
				Index:      mask,
			}
			fd := &FirstDifference{
				OutputID:   oid,
				OutputName: res.OutputNames[oid],
				ValueA:     ea.Outputs[oid],
				ValueB:     eb.Outputs[oid],
				TraceA:     ea.Cones[oid],
				TraceB:     eb.Cones[oid],
				Path:       LocateDivergence(ea.Cones[oid], eb.Cones[oid]),
			}
			res.Equivalent = false
			res.Checked = mask + 1
			res.Counterexample = ce
			res.FirstDiff = fd
			return res, nil
		}
	}
	res.Equivalent = true
	res.Checked = 1 << n
	return res, nil
}

func bitsToString(bits []int) string {
	var b strings.Builder
	for _, x := range bits {
		if x == 1 {
			b.WriteByte('1')
		} else {
			b.WriteByte('0')
		}
	}
	return b.String()
}

func sameStrings(a, b []string) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

func missingIDs(from, against []string) []string {
	have := map[string]bool{}
	for _, x := range against {
		have[x] = true
	}
	var out []string
	for _, x := range from {
		if !have[x] {
			out = append(out, x)
		}
	}
	return out
}
