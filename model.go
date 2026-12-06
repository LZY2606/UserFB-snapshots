package main

import "encoding/json"

// 层级布尔模块编辑应用的核心数据模型。
//
// 身份约定（见 materials/requirements.md）：
//   - 端口 ID 在模块内唯一且跨版本稳定，显示名(name)不参与连接身份；
//   - 实例(Instance)显式绑定某个模块的某个已提交版本(moduleId@versionId)；
//   - 草稿(Draft)是可编辑工作区，永远不是实例绑定目标；
//   - 连线只在“驱动端(src)”与“消费端(sink)”之间建立，每个输入引脚恰有一条线。

const (
	DirIn  = "in"
	DirOut = "out"

	PinSrc  = "src"  // 驱动端：模块输入端口、门输出、实例输出端口
	PinSink = "sink" // 消费端：模块输出端口、门输入、实例输入端口

	KindAND = "AND"
	KindOR  = "OR"
	KindNOT = "NOT"
	KindXOR = "XOR"

	DraftID = "draft"

	// RootInputLimit 根模块输入端口位数上限。
	RootInputLimit = 12
	// MaxCompareInputs 比较枚举的安全上限（根模块受 RootInputLimit 约束）。
	MaxCompareInputs = 20
)

// Project 是整个工程文档：根模块 ID + 全部模块（含各自版本）。
type Project struct {
	RootModuleID string             `json:"rootModuleId"`
	Modules      map[string]*Module `json:"modules"`
}

// Module 是一个有稳定 ID 的模块定义，包含可编辑草稿与不可变的已提交版本序列。
type Module struct {
	ID       string    `json:"id"`
	Name     string    `json:"name"`
	Draft    Version   `json:"draft"`
	Versions []Version `json:"versions"`
	// Seq 是已提交版本计数器，用于生成下一个 vN。
	Seq int `json:"seq"`
}

// Version 是模块某一版本的完整电路图快照。Draft 复用同一结构，ID 为 "draft"。
type Version struct {
	ID        string     `json:"id"`
	Label     string     `json:"label,omitempty"`
	Note      string     `json:"note,omitempty"`
	Ports     []Port     `json:"ports"`
	Gates     []Gate     `json:"gates"`
	Instances []Instance `json:"instances"`
	Wires     []Wire     `json:"wires"`
}

// Port 是模块端口；ID 稳定，Name 是可改的显示名，Dir 为 in/out。
type Port struct {
	ID   string `json:"id"`
	Name string `json:"name"`
	Dir  string `json:"dir"`
}

// Gate 是基本门，Kind 仅允许 AND/OR/NOT/XOR；X/Y 仅用于画布排列，不参与语义。
type Gate struct {
	ID   string  `json:"id"`
	Kind string  `json:"kind"`
	X    float64 `json:"x"`
	Y    float64 `json:"y"`
}

// Instance 是对某个模块具体版本的实例化。
type Instance struct {
	ID        string  `json:"id"`
	Label     string  `json:"label,omitempty"`
	ModuleID  string  `json:"moduleId"`
	VersionID string  `json:"versionId"`
	X         float64 `json:"x"`
	Y         float64 `json:"y"`
}

// PinRef 定位版本内的一个引脚：Node 是端口/门/实例 ID，Pin 是引脚 ID。
//   - 模块端口节点：Pin 为 "out"(输入端口) 或 "in"(输出端口)；
//   - 门：AND/OR/XOR 为 in1/in2/out，NOT 为 in/out；
//   - 实例：Pin 为被实例化模块的端口 ID。
type PinRef struct {
	Node string `json:"node"`
	Pin  string `json:"pin"`
}

// Wire 是一条从驱动引脚到消费引脚的连线。
type Wire struct {
	ID   string  `json:"id"`
	From PinRef  `json:"from"`
	To   PinRef  `json:"to"`
}

// Issue 是校验/换版/比较中产生的结构化问题。
type Issue struct {
	Code     string            `json:"code"`
	Message  string            `json:"message"`
	Node     string            `json:"node,omitempty"`
	Pin      string            `json:"pin,omitempty"`
	WireID   string            `json:"wireId,omitempty"`
	Path     []string          `json:"path,omitempty"`
	Details  map[string]string `json:"details,omitempty"`
	Severity string            `json:"severity"`
}

func issuef(code, msg string) Issue {
	return Issue{Code: code, Message: msg, Severity: "error"}
}

// gateInputPins 返回各基本门的输入引脚（顺序即规范顺序，与画布排列无关）。
func gateInputPins(kind string) []string {
	switch kind {
	case KindNOT:
		return []string{"in"}
	case KindAND, KindOR, KindXOR:
		return []string{"in1", "in2"}
	default:
		return nil
	}
}

func validGateKind(kind string) bool {
	switch kind {
	case KindAND, KindOR, KindNOT, KindXOR:
		return true
	}
	return false
}

func applyGate(kind string, in map[string]int) int {
	switch kind {
	case KindNOT:
		if in["in"] == 1 {
			return 0
		}
		return 1
	case KindAND:
		if in["in1"] == 1 && in["in2"] == 1 {
			return 1
		}
		return 0
	case KindOR:
		if in["in1"] == 1 || in["in2"] == 1 {
			return 1
		}
		return 0
	case KindXOR:
		return in["in1"] ^ in["in2"]
	}
	return 0
}

// pinKey 生成引脚在版本内的唯一键。
func pinKey(r PinRef) string { return r.Node + "/" + r.Pin }

func sinkKey(r PinRef) string { return pinKey(r) }

// FindVersion 在模块中按 ID 查找版本；"draft" 返回草稿。
func (m *Module) FindVersion(id string) *Version {
	if m == nil {
		return nil
	}
	if id == DraftID {
		return &m.Draft
	}
	for i := range m.Versions {
		if m.Versions[i].ID == id {
			return &m.Versions[i]
		}
	}
	return nil
}

// CloneProject 通过 JSON 往返做深拷贝，保证事务失败时输入文档不被修改。
func CloneProject(p *Project) *Project {
	if p == nil {
		return nil
	}
	b, err := json.Marshal(p)
	if err != nil {
		panic(err)
	}
	q := &Project{}
	if err := json.Unmarshal(b, q); err != nil {
		panic(err)
	}
	return q
}
